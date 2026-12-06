// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"os"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"srsx/internal/edge"
	"srsx/internal/env/envfakes"
	"srsx/internal/hooks"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/rtmp"
)

const edgeTestTimeout = 3 * time.Second

func edgeTestMetadata(t *testing.T, ts uint64, title string) *edge.Message {
	t.Helper()
	name, err := rtmp.NewAmf0String("onMetaData").MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	data := rtmp.NewAmf0EcmaArray()
	data.Set("title", rtmp.NewAmf0String(title))
	values, err := data.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	return &edge.Message{Type: rtmp.MessageTypeAMF0Data, Timestamp: ts, Payload: append(name, values...)}
}

func edgeTestVideo(ts uint64, payload ...byte) *edge.Message {
	return &edge.Message{Type: rtmp.MessageTypeVideo, Timestamp: ts, Payload: payload}
}

func edgeTestAudio(ts uint64, payload ...byte) *edge.Message {
	return &edge.Message{Type: rtmp.MessageTypeAudio, Timestamp: ts, Payload: payload}
}

// FLV video tag bytes: frame type and codec ID, then the AVC packet type.
func edgeTestAvcSequenceHeader(ts uint64) *edge.Message {
	return edgeTestVideo(ts, 0x17, 0x00, 0, 0, 0, 0x01, 0x64)
}
func edgeTestAvcInter(ts uint64) *edge.Message { return edgeTestVideo(ts, 0x27, 0x01, 0, 0, 0, 0x41) }

// FLV audio tag bytes: sound format 10 (AAC), then the AAC packet type.
func edgeTestAacSequenceHeader(ts uint64) *edge.Message {
	return edgeTestAudio(ts, 0xaf, 0x00, 0x12, 0x10)
}
func edgeTestAacRaw(ts uint64) *edge.Message { return edgeTestAudio(ts, 0xaf, 0x01, 0x21) }

// The RTMP play of an origin that a test feeds with messages and failures.
type fakeEdgeUpstream struct {
	messages chan *edge.Message
	failures chan error
	closed   chan struct{}
	once     sync.Once
}

func newFakeEdgeUpstream() *fakeEdgeUpstream {
	return &fakeEdgeUpstream{
		messages: make(chan *edge.Message, 16),
		failures: make(chan error, 1),
		closed:   make(chan struct{}),
	}
}

func (v *fakeEdgeUpstream) ReadMessage(ctx context.Context) (rtmp.Message, error) {
	select {
	case m := <-v.messages:
		return rtmp.NewMediaMessage(0, m.Type, m.Timestamp, m.Payload), nil
	case err := <-v.failures:
		return nil, err
	case <-v.closed:
		return nil, io.EOF
	}
}

func (v *fakeEdgeUpstream) Close() error {
	v.once.Do(func() { close(v.closed) })
	return nil
}

type fakeEdgeDial struct {
	req      *edge.PlayRequest
	origin   *lb.OriginServer
	upstream *fakeEdgeUpstream
}

// The RTMP dial of the hubs. Each dial gets a new fake upstream and is reported
// on dials, so a test waits for the hub to start its pull.
type fakeEdgeDialer struct {
	dials chan *fakeEdgeDial
}

func newFakeEdgeDialer() *fakeEdgeDialer {
	return &fakeEdgeDialer{dials: make(chan *fakeEdgeDial, 16)}
}

func (v *fakeEdgeDialer) dial(ctx context.Context, origin *lb.OriginServer, req *edge.PlayRequest) (edge.RTMPPlay, error) {
	d := &fakeEdgeDial{req: req, origin: origin, upstream: newFakeEdgeUpstream()}
	select {
	case v.dials <- d:
	case <-ctx.Done():
		return nil, ctx.Err()
	}
	return d.upstream, nil
}

func (v *fakeEdgeDialer) next(t *testing.T) *fakeEdgeDial {
	t.Helper()
	select {
	case d := <-v.dials:
		return d
	case <-time.After(edgeTestTimeout):
		t.Fatal("no upstream dial")
		return nil
	}
}

func (v *fakeEdgeDialer) none(t *testing.T) {
	t.Helper()
	select {
	case d := <-v.dials:
		t.Fatalf("unexpected upstream dial for %+v", d.req)
	case <-time.After(50 * time.Millisecond):
	}
}

// The linger timers fire only when a test calls fire, so the tests do not wait
// for the real linger.
type fakeEdgeTimers struct {
	lock    sync.Mutex
	pending []func()
}

func (v *fakeEdgeTimers) afterFunc(d time.Duration, f func()) func() bool {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.pending = append(v.pending, f)
	return func() bool { return true }
}

func (v *fakeEdgeTimers) count() int {
	v.lock.Lock()
	defer v.lock.Unlock()
	return len(v.pending)
}

func (v *fakeEdgeTimers) fireAll() {
	v.lock.Lock()
	pending := v.pending
	v.pending = nil
	v.lock.Unlock()
	for _, f := range pending {
		f()
	}
}

var (
	edgeTestOriginA = &lb.OriginServer{IP: "10.0.0.1", ServerID: "a", RTMP: []string{"1935"}}
	edgeTestOriginB = &lb.OriginServer{IP: "10.0.0.2", ServerID: "b", RTMP: []string{"1935"}}
)

type edgeHubsFixture struct {
	hubs   *edge.Hubs
	lb     *lbfakes.FakeOriginLoadBalancer
	dialer *fakeEdgeDialer
	timers *fakeEdgeTimers
}

// The LB picks origin A and re-picks B.
func newEdgeHubsFixture(t *testing.T, opts ...edge.Option) *edgeHubsFixture {
	t.Helper()
	f := &edgeHubsFixture{lb: &lbfakes.FakeOriginLoadBalancer{}, dialer: newFakeEdgeDialer(), timers: &fakeEdgeTimers{}}
	f.lb.PickReturns(edgeTestOriginA, nil)
	f.lb.RepickReturns(edgeTestOriginB, nil)
	f.hubs = edge.NewHubs(context.Background(), f.lb, append([]edge.Option{
		edge.WithRTMPDial(f.dialer.dial), edge.WithAfterFunc(f.timers.afterFunc),
	}, opts...)...)
	t.Cleanup(func() { f.hubs.Close() })
	return f
}

func (v *edgeHubsFixture) join(t *testing.T, tcUrl, streamName string) *edge.Viewer {
	t.Helper()
	viewer, err := v.hubs.Join(context.Background(), &edge.PlayRequest{TcUrl: tcUrl, StreamName: streamName})
	if err != nil {
		t.Fatalf("join %v/%v: %+v", tcUrl, streamName, err)
	}
	return viewer
}

func (v *edgeHubsFixture) hubCount() int {
	hubs, _ := v.hubs.Count()
	return hubs
}

func edgeTestWaitClosed(t *testing.T, up *fakeEdgeUpstream) {
	t.Helper()
	select {
	case <-up.closed:
	case <-time.After(edgeTestTimeout):
		t.Fatal("upstream not closed")
	}
}

type edgeRTMPFixture struct {
	*edgeHubsFixture
	// No hook URLs by default; a test sets its own before its clients connect.
	hooks        *hooks.Hooks
	writeTimeout time.Duration
	backendCalls atomic.Int32
}

func newEdgeRTMPFixture(t *testing.T, opts ...edge.Option) *edgeRTMPFixture {
	t.Helper()
	return &edgeRTMPFixture{edgeHubsFixture: newEdgeHubsFixture(t, opts...), hooks: hooks.New("", "", "", ""), writeTimeout: edgeViewerWriteTimeout}
}

func (v *edgeRTMPFixture) newConnection() *rtmpConnection {
	return newRTMPConnection(func(c *rtmpConnection) {
		c.edgeHubs = v.hubs
		c.hooks = v.hooks
		c.edgeWriteTimeout = v.writeTimeout
		c.newBackend = func(clientType RTMPClientType) *rtmpClientToBackend {
			v.backendCalls.Add(1)
			terminate := &lbfakes.FakeOriginLoadBalancer{}
			terminate.PickReturns(nil, errors.New("no backend in edge tests"))
			return newRTMPClientToBackend(func(b *rtmpClientToBackend) {
				b.typ = clientType
				b.loadBalancer = terminate
			})
		}
	})
}

// A real RTMP player, the proxy's own backend client, on one end of a pipe and
// the proxy connection on the other. Writes to a pipe block until the other end
// reads, so a player that is not started reads nothing, as a stalled client.
type edgeTestPlayer struct {
	conn      net.Conn
	client    *rtmpClientToBackend
	served    chan error
	messages  chan rtmp.Message
	chunkSize atomic.Uint32
}

func (v *edgeRTMPFixture) play(t *testing.T, typ RTMPClientType, tcUrl, streamName string) *edgeTestPlayer {
	t.Helper()
	server, conn := net.Pipe()
	p := &edgeTestPlayer{conn: conn, served: make(chan error, 1), messages: make(chan rtmp.Message, 64)}
	t.Cleanup(func() { conn.Close() })

	rc := v.newConnection()
	go func() { p.served <- rc.serve(context.Background(), server) }()

	origin := &lbfakes.FakeOriginLoadBalancer{}
	origin.PickReturns(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}, nil)
	p.client = newRTMPClientToBackend(func(c *rtmpClientToBackend) {
		c.typ = typ
		c.loadBalancer = origin
		c.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
			return conn, nil
		}
	})

	conn.SetDeadline(time.Now().Add(edgeTestTimeout))
	if err := p.client.Connect(context.Background(), tcUrl, streamName); err != nil {
		t.Fatalf("player connect %v/%v: %+v", tcUrl, streamName, err)
	}
	conn.SetDeadline(time.Time{})
	return p
}

func (v *edgeTestPlayer) start() *edgeTestPlayer {
	go func() {
		for {
			m, err := v.client.client.ReadMessage(context.Background())
			if err != nil {
				return
			}
			switch m.MessageType() {
			case rtmp.MessageTypeAudio, rtmp.MessageTypeVideo, rtmp.MessageTypeAMF0Data:
				v.messages <- m
			case rtmp.MessageTypeSetChunkSize:
				if pkt, err := v.client.client.DecodeMessage(m); err == nil {
					v.chunkSize.Store(pkt.(*rtmp.SetChunkSize).ChunkSize)
				}
			}
		}
	}()
	return v
}

func (v *edgeTestPlayer) read(t *testing.T) rtmp.Message {
	t.Helper()
	select {
	case m := <-v.messages:
		return m
	case <-time.After(edgeTestTimeout):
		t.Fatal("player got no message")
		return nil
	}
}

func (v *edgeTestPlayer) wait(t *testing.T) error {
	t.Helper()
	select {
	case err := <-v.served:
		return err
	case <-time.After(edgeTestTimeout):
		t.Fatal("proxy connection did not end")
		return nil
	}
}

func edgeTestSameMessage(t *testing.T, got rtmp.Message, want *edge.Message) {
	t.Helper()
	if got.MessageType() != want.Type || got.Timestamp() != want.Timestamp || !bytes.Equal(got.Payload(), want.Payload) {
		t.Fatalf("player got type=%v ts=%v %vB, want type=%v ts=%v %vB",
			got.MessageType(), got.Timestamp(), len(got.Payload()), want.Type, want.Timestamp, len(want.Payload))
	}
	// The proxy answers createStream with stream ID 1.
	if got.StreamID() != 1 {
		t.Fatalf("player got stream ID %v, want 1", got.StreamID())
	}
}

func TestEdgeRTMPViewer_PlayersShareOneUpstream(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream?token=a").start()
	d := f.dialer.next(t)
	if d.req.TcUrl != "rtmp://127.0.0.1/live" || d.req.StreamName != "livestream?token=a" || d.req.Protocol != "rtmp" {
		t.Fatalf("upstream stream %+v, want the first player's, protocol rtmp", d.req)
	}

	metadata := edgeTestMetadata(t, 0, "live")
	header := edgeTestAvcSequenceHeader(0)
	keyframe := edgeTestVideo(0, append([]byte{0x17, 0x01, 0, 0, 0}, bytes.Repeat([]byte{0x65}, 1000)...)...)
	for _, m := range []*edge.Message{metadata, header, keyframe} {
		d.upstream.messages <- m
		edgeTestSameMessage(t, a.read(t), m)
	}
	if a.chunkSize.Load() != edgeViewerChunkSize {
		t.Fatalf("player chunk size %v, want %v", a.chunkSize.Load(), edgeViewerChunkSize)
	}

	b := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream?token=b").start()
	f.dialer.none(t)
	for _, m := range []*edge.Message{metadata, header, keyframe} {
		edgeTestSameMessage(t, b.read(t), m)
	}
	audio := edgeTestAacRaw(23)
	d.upstream.messages <- audio
	edgeTestSameMessage(t, a.read(t), audio)
	edgeTestSameMessage(t, b.read(t), audio)

	if got := f.backendCalls.Load(); got != 0 {
		t.Fatalf("edge players opened %v backends, want 0", got)
	}
}

func TestEdgeRTMPViewer_PlayerLeavesHub(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	m := edgeTestAvcSequenceHeader(0)
	d.upstream.messages <- m
	edgeTestSameMessage(t, a.read(t), m)

	a.conn.Close()
	if err := a.wait(t); err != nil {
		t.Fatalf("player close ended the connection with %+v, want nil", err)
	}
	if got := f.timers.count(); got != 1 {
		t.Fatalf("linger timers %v, want 1 after the last player left", got)
	}
	f.timers.fireAll()
	edgeTestWaitClosed(t, d.upstream)
}

// The edge hub re-picks only an origin it cannot reach, as the publisher does.
func TestEdgeRTMPOrigin_DownOriginIsUnreachable(t *testing.T) {
	ip, port := reservedClosedPort(t)
	origin := &lb.OriginServer{IP: ip, RTMP: []string{port}}

	_, err := dialEdgeRTMPOrigin(context.Background(), origin, &edge.PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
	if !errors.Is(err, lb.ErrOriginUnreachable) {
		t.Fatalf("dial of a down origin %+v, want lb.ErrOriginUnreachable", err)
	}
}

// An origin that answers connect, createStream and play, then closes.
func newEdgeTestRTMPOrigin(t *testing.T) *lb.OriginServer {
	t.Helper()
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })

	serve := func(c net.Conn) error {
		defer c.Close()
		ctx := context.Background()

		hs := rtmp.NewHandshake()
		if _, err := hs.ReadC0S0(c); err != nil {
			return err
		}
		if _, err := hs.ReadC1S1(c); err != nil {
			return err
		}
		if err := hs.WriteC0S0(c); err != nil {
			return err
		}
		if err := hs.WriteC1S1(c); err != nil {
			return err
		}
		if err := hs.WriteC2S2(c, hs.C1S1()); err != nil {
			return err
		}
		if _, err := hs.ReadC2S2(c); err != nil {
			return err
		}

		p := rtmp.NewProtocol(c)
		var connect *rtmp.ConnectAppPacket
		if _, err := rtmp.ExpectPacket(ctx, p, &connect); err != nil {
			return err
		}
		if err := p.WritePacket(ctx, rtmp.NewConnectAppResPacket(connect.TransactionID), 0); err != nil {
			return err
		}

		var createStream *rtmp.CallPacket
		if _, err := rtmp.ExpectPacket(ctx, p, &createStream); err != nil {
			return err
		}
		res := rtmp.NewCreateStreamResPacket(createStream.TransactionID)
		res.SetStreamID(1)
		if err := p.WritePacket(ctx, res, 0); err != nil {
			return err
		}

		var play *rtmp.PlayPacket
		if _, err := rtmp.ExpectPacket(ctx, p, &play); err != nil {
			return err
		}
		return p.WritePacket(ctx, newPlayStartPacket(), 1)
	}

	go func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			go serve(c)
		}
	}()

	_, port, _ := net.SplitHostPort(l.Addr().String())
	return &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{port}}
}

// The hub's context, counting the callbacks registered on it and not stopped.
// context.AfterFunc uses the AfterFunc method of a context that has one.
type edgeTestHubContext struct {
	context.Context
	done chan struct{}

	lock    sync.Mutex
	pending int
}

func newEdgeTestHubContext() *edgeTestHubContext {
	return &edgeTestHubContext{Context: context.Background(), done: make(chan struct{})}
}

func (v *edgeTestHubContext) Done() <-chan struct{} {
	return v.done
}

func (v *edgeTestHubContext) AfterFunc(f func()) func() bool {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.pending++

	var once sync.Once
	return func() bool {
		stopped := false
		once.Do(func() {
			v.lock.Lock()
			defer v.lock.Unlock()
			v.pending--
			stopped = true
		})
		return stopped
	}
}

func (v *edgeTestHubContext) pendingCallbacks() int {
	v.lock.Lock()
	defer v.lock.Unlock()
	return v.pending
}

// The hub lives as long as it has viewers and dials its origin again each time
// the pull breaks, so a closed pull must leave nothing on the hub's context.
func TestEdgeRTMPOrigin_ClosedPullsLeaveNothingOnTheHubContext(t *testing.T) {
	origin := newEdgeTestRTMPOrigin(t)
	hubCtx := newEdgeTestHubContext()

	const pulls = 100
	for i := 0; i < pulls; i++ {
		play, err := dialEdgeRTMPOrigin(hubCtx, origin, &edge.PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
		if err != nil {
			t.Fatalf("pull %v: %+v", i, err)
		}
		play.Close()
	}

	if n := hubCtx.pendingCallbacks(); n != 0 {
		t.Fatalf("after %v closed pulls the hub context holds %v callbacks, want 0", pulls, n)
	}
}

// The origin breaks and the stream moves to another origin: the player keeps
// its connection and gets the new origin's media on the same stream ID.
func TestEdgeRTMPViewer_FailoverKeepsPlayer(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d0 := f.dialer.next(t)
	m := edgeTestAvcSequenceHeader(0)
	d0.upstream.messages <- m
	edgeTestSameMessage(t, a.read(t), m)

	f.lb.PickReturnsOnCall(1, edgeTestOriginB, nil)
	d0.upstream.failures <- io.ErrUnexpectedEOF
	d1 := f.dialer.next(t)
	if d1.origin != edgeTestOriginB {
		t.Fatalf("dial after the failure to %v, want the stream's new pick, origin B", d1.origin)
	}
	for _, m := range []*edge.Message{edgeTestAvcSequenceHeader(0), edgeTestAvcInter(40)} {
		d1.upstream.messages <- m
		got := a.read(t)
		edgeTestSameMessage(t, got, m)
		if got.StreamID() != 1 {
			t.Fatalf("message stream ID %v after the failover, want 1", got.StreamID())
		}
	}
	select {
	case err := <-a.served:
		t.Fatalf("connection ended with %+v during the failover", err)
	default:
	}
}

func TestEdgeRTMPViewer_UpstreamErrorPastRetryTimeoutClosesPlayer(t *testing.T) {
	f := newEdgeRTMPFixture(t, edge.WithRetry(time.Millisecond, 0))
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)

	d.upstream.failures <- io.ErrUnexpectedEOF
	if err := a.wait(t); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("connection ended with %+v, want the upstream error", err)
	}
	a.conn.SetWriteDeadline(time.Now().Add(edgeTestTimeout))
	if _, err := a.conn.Write([]byte{0}); !errors.Is(err, io.ErrClosedPipe) {
		t.Fatalf("player write %+v, want the proxy to close the connection", err)
	}
}

func TestEdgeRTMPViewer_OverflowClosesOnlyTheSlowPlayer(t *testing.T) {
	f := newEdgeRTMPFixture(t, edge.WithQueueSize(4))
	fast := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	slow := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream")

	for i := 0; i < 8; i++ {
		m := edgeTestAvcInter(uint64(40 * i))
		d.upstream.messages <- m
		edgeTestSameMessage(t, fast.read(t), m)
	}
	if err := slow.wait(t); !errors.Is(err, edge.ErrViewerOverflow) {
		t.Fatalf("slow player ended with %+v, want overflow", err)
	}

	m := edgeTestAvcInter(400)
	d.upstream.messages <- m
	edgeTestSameMessage(t, fast.read(t), m)
}

func TestEdgeRTMPViewer_BlockedWriteClosesOnlyTheSlowPlayer(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	f.writeTimeout = 100 * time.Millisecond
	fast := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	slow := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream")

	m := edgeTestAvcSequenceHeader(0)
	d.upstream.messages <- m
	edgeTestSameMessage(t, fast.read(t), m)
	if err := slow.wait(t); !errors.Is(err, os.ErrDeadlineExceeded) {
		t.Fatalf("slow player ended with %+v, want the write timeout", err)
	}

	// The fast player waits longer than the write timeout between messages,
	// which is no reason to close it.
	time.Sleep(3 * f.writeTimeout)
	m = edgeTestAvcInter(40)
	d.upstream.messages <- m
	edgeTestSameMessage(t, fast.read(t), m)
}

// Passes without the edge viewer code too: a publisher keeps its pass-through to
// the origin with the edge on, which is the intended behavior.
func TestEdgeRTMPViewer_PublisherKeepsBackend(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	server, conn := net.Pipe()
	defer conn.Close()
	served := make(chan error, 1)
	go func() { served <- f.newConnection().serve(context.Background(), server) }()

	origin := &lbfakes.FakeOriginLoadBalancer{}
	origin.PickReturns(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}, nil)
	publisher := newRTMPClientToBackend(func(c *rtmpClientToBackend) {
		c.typ = RTMPClientTypePublisher
		c.loadBalancer = origin
		c.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
			return conn, nil
		}
	})
	conn.SetDeadline(time.Now().Add(edgeTestTimeout))
	go publisher.Connect(context.Background(), "rtmp://127.0.0.1/live", "livestream")

	select {
	case err := <-served:
		if err == nil {
			t.Fatal("publisher with no backend ended with nil")
		}
	case <-time.After(edgeTestTimeout):
		t.Fatal("publisher connection did not end")
	}
	if got := f.backendCalls.Load(); got != 1 {
		t.Fatalf("publisher opened %v backends, want 1", got)
	}
	f.dialer.none(t)
}

func TestRTMPProxyServer_EdgeHubsFollowEnv(t *testing.T) {
	for _, c := range []struct {
		edge, gopCache string
	}{{"on", "on"}, {"on", "off"}, {"off", "on"}} {
		environment := &envfakes.FakeProxyEnvironment{}
		environment.RtmpServerReturns("1935")
		environment.EdgeReturns(c.edge)
		environment.EdgeGopCacheReturns(c.gopCache)
		environment.EdgeLingerReturns("3s")
		listener := newFakeListener()
		srv := NewRTMPProxyServer(environment, &lbfakes.FakeOriginLoadBalancer{}, func(v *rtmpProxyServer) {
			v.listen = func(ctx context.Context, addr string) (net.Listener, error) { return listener, nil }
		}).(*rtmpProxyServer)
		if err := srv.Run(context.Background()); err != nil {
			t.Fatalf("edge=%v: run %+v", c.edge, err)
		}

		rc := srv.newConnection()
		if c.edge == "off" {
			if srv.edgeHubs != nil || rc.edgeHubs != nil {
				t.Fatalf("edge off made hubs %p, connection hubs %p", srv.edgeHubs, rc.edgeHubs)
			}
			srv.Close()
			continue
		}
		if srv.edgeHubs == nil || rc.edgeHubs != srv.edgeHubs {
			t.Fatalf("edge on: server hubs %p, connection hubs %p", srv.edgeHubs, rc.edgeHubs)
		}
		if srv.edgeHubs.Config().GopCache != (c.gopCache == "on") {
			t.Fatalf("gop cache %v for env %v", srv.edgeHubs.Config().GopCache, c.gopCache)
		}
		if srv.edgeHubs.Config().Linger != 3*time.Second {
			t.Fatalf("linger %v for env 3s", srv.edgeHubs.Config().Linger)
		}
		if rc.edgeWriteTimeout != edgeViewerWriteTimeout {
			t.Fatalf("write timeout %v, want %v", rc.edgeWriteTimeout, edgeViewerWriteTimeout)
		}

		srv.Close()
		if _, err := srv.edgeHubs.Join(context.Background(), &edge.PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}); !errors.Is(err, edge.ErrHubsClosed) {
			t.Fatalf("join after close: %+v, want hubs closed", err)
		}
	}
}

func TestRTMPProxyServer_EdgeHubsTakeFollowClientFromEnv(t *testing.T) {
	for _, followClient := range []string{"on", "off"} {
		environment := &envfakes.FakeProxyEnvironment{}
		environment.RtmpServerReturns("1935")
		environment.EdgeReturns("on")
		environment.EdgeLingerReturns("10s")
		environment.EdgeProtocolReturns("rtmp")
		environment.EdgeFollowClientReturns(followClient)
		listener := newFakeListener()
		srv := NewRTMPProxyServer(environment, &lbfakes.FakeOriginLoadBalancer{}, func(v *rtmpProxyServer) {
			v.listen = func(ctx context.Context, addr string) (net.Listener, error) { return listener, nil }
		}).(*rtmpProxyServer)
		if err := srv.Run(context.Background()); err != nil {
			t.Fatalf("%v: run %+v", followClient, err)
		}
		if srv.edgeHubs.Config().FollowClient != (followClient == "on") {
			t.Fatalf("hubs follow client %v for env %v", srv.edgeHubs.Config().FollowClient, followClient)
		}
		srv.Close()
	}
}

func TestRTMPProxyServer_EdgeHubsTakeProtocolFromEnv(t *testing.T) {
	for _, protocol := range []string{"rtmp", "flv", "flvs"} {
		environment := &envfakes.FakeProxyEnvironment{}
		environment.RtmpServerReturns("1935")
		environment.EdgeReturns("on")
		environment.EdgeLingerReturns("10s")
		environment.EdgeProtocolReturns(protocol)
		listener := newFakeListener()
		srv := NewRTMPProxyServer(environment, &lbfakes.FakeOriginLoadBalancer{}, func(v *rtmpProxyServer) {
			v.listen = func(ctx context.Context, addr string) (net.Listener, error) { return listener, nil }
		}).(*rtmpProxyServer)
		if err := srv.Run(context.Background()); err != nil {
			t.Fatalf("%v: run %+v", protocol, err)
		}
		if srv.edgeHubs.Config().Protocol != protocol {
			t.Fatalf("hubs protocol %q, want %q", srv.edgeHubs.Config().Protocol, protocol)
		}
		srv.Close()
	}
}

func TestRTMPProxyServer_EdgeHubsTakeVhostFromEnv(t *testing.T) {
	for _, vhost := range []string{"", "origin.example.com"} {
		environment := &envfakes.FakeProxyEnvironment{}
		environment.RtmpServerReturns("1935")
		environment.EdgeReturns("on")
		environment.EdgeLingerReturns("10s")
		environment.EdgeProtocolReturns("rtmp")
		environment.EdgeVhostReturns(vhost)
		listener := newFakeListener()
		srv := NewRTMPProxyServer(environment, &lbfakes.FakeOriginLoadBalancer{}, func(v *rtmpProxyServer) {
			v.listen = func(ctx context.Context, addr string) (net.Listener, error) { return listener, nil }
		}).(*rtmpProxyServer)
		if err := srv.Run(context.Background()); err != nil {
			t.Fatalf("%q: run %+v", vhost, err)
		}
		if srv.edgeHubs.Config().Vhost != vhost {
			t.Fatalf("hubs vhost %q, want %q", srv.edgeHubs.Config().Vhost, vhost)
		}
		srv.Close()
	}
}
