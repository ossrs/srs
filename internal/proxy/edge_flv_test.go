// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"srsx/internal/edge"
	"srsx/internal/env/envfakes"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/rtmp"
)

func TestEdgeFLV_StreamOfHTTPRequest(t *testing.T) {
	for _, c := range []struct {
		host, target      string
		tcUrl, streamName string
	}{
		{"127.0.0.1:8080", "/live/livestream.flv", "rtmp://127.0.0.1/live", "livestream"},
		{"127.0.0.1:8080", "/live/livestream.flv?token=a", "rtmp://127.0.0.1/live", "livestream?token=a"},
		{"example.com", "/live/livestream.flv", "rtmp://example.com/live", "livestream"},
		{"example.com:8080", "/a/b/livestream.flv", "rtmp://example.com/a/b", "livestream"},
		{"[::1]:8080", "/live/livestream.flv", "rtmp://[::1]/live", "livestream"},
	} {
		r := httptest.NewRequest(http.MethodGet, "http://"+c.host+c.target, nil)
		req, err := edgePlayRequestOfHTTP(r)
		if err != nil {
			t.Fatalf("%v%v: %+v", c.host, c.target, err)
		}
		if req.TcUrl != c.tcUrl || req.StreamName != c.streamName || req.Protocol != "flv" {
			t.Fatalf("%v%v: request %+v, want tcUrl=%v stream=%v protocol=flv", c.host, c.target, req, c.tcUrl, c.streamName)
		}
	}

	// RTMP needs an app.
	r := httptest.NewRequest(http.MethodGet, "http://127.0.0.1:8080/livestream.flv", nil)
	if req, err := edgePlayRequestOfHTTP(r); err == nil {
		t.Fatalf("no app: request %+v, want an error", req)
	}
}

// An RTMP player of the hub and HTTP-FLV viewers on a real HTTP server, whose
// handler reports the query of each request it ends.
type edgeFLVFixture struct {
	*edgeRTMPFixture
	server *httptest.Server
	ended  chan string
}

func newEdgeFLVFixture(t *testing.T, writeTimeout time.Duration, opts ...edge.Option) *edgeFLVFixture {
	t.Helper()
	f := &edgeFLVFixture{edgeRTMPFixture: newEdgeRTMPFixture(t, opts...), ended: make(chan string, 16)}
	srv := NewHTTPStreamProxyServer(&envfakes.FakeProxyEnvironment{}, &lbfakes.FakeOriginLoadBalancer{}, time.Second, func(s *httpStreamProxyServer) {
		s.edgeHubs = f.hubs
		s.edgeWriteTimeout = writeTimeout
	}).(*httpStreamProxyServer)
	f.server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		srv.serveEdgeFLV(context.Background(), w, r)
		f.ended <- r.URL.RawQuery
	}))
	t.Cleanup(f.server.Close)
	return f
}

func (v *edgeFLVFixture) waitEnded(t *testing.T, query string) {
	t.Helper()
	deadline := time.After(edgeTestTimeout)
	for {
		select {
		case got := <-v.ended:
			if got == query {
				return
			}
		case <-deadline:
			t.Fatalf("HTTP-FLV viewer %q did not end", query)
		}
	}
}

func (v *edgeFLVFixture) viewerCount(t *testing.T) int {
	t.Helper()
	_, viewers := v.hubs.Count()
	return viewers
}

// An HTTP-FLV client that parses the body into tags.
type edgeTestFLVViewer struct {
	resp   *http.Response
	header []byte
	tags   chan *edge.Message
	done   chan error
}

func (v *edgeFLVFixture) get(t *testing.T, target string) *edgeTestFLVViewer {
	t.Helper()
	resp, err := http.Get(v.server.URL + target)
	if err != nil {
		t.Fatalf("get %v: %+v", target, err)
	}
	t.Cleanup(func() { resp.Body.Close() })

	p := &edgeTestFLVViewer{resp: resp, tags: make(chan *edge.Message, 64), done: make(chan error, 1)}
	if resp.StatusCode != http.StatusOK || resp.Header.Get("Content-Type") != "video/x-flv" {
		t.Fatalf("get %v: status %v, content type %q", target, resp.Status, resp.Header.Get("Content-Type"))
	}

	p.header = make([]byte, 13)
	headerRead := make(chan error, 1)
	go func() {
		_, err := io.ReadFull(resp.Body, p.header)
		headerRead <- err
	}()
	select {
	case err := <-headerRead:
		if err != nil {
			t.Fatalf("read FLV header: %+v", err)
		}
	case <-time.After(edgeTestTimeout):
		t.Fatal("no FLV header")
	}

	go func() {
		p.done <- edgeTestReadFLVTags(resp.Body, p.tags)
	}()
	return p
}

func edgeTestReadFLVTags(r io.Reader, tags chan *edge.Message) error {
	for {
		b := make([]byte, 11)
		if _, err := io.ReadFull(r, b); err != nil {
			return err
		}
		size := int(b[1])<<16 | int(b[2])<<8 | int(b[3])
		ts := uint64(b[7])<<24 | uint64(b[4])<<16 | uint64(b[5])<<8 | uint64(b[6])
		payload := make([]byte, size+4)
		if _, err := io.ReadFull(r, payload); err != nil {
			return err
		}
		if got := binary.BigEndian.Uint32(payload[size:]); got != uint32(11+size) {
			return fmt.Errorf("previous tag size %v, want %v", got, 11+size)
		}
		tags <- &edge.Message{Type: rtmp.MessageType(b[0]), Timestamp: ts, Payload: payload[:size]}
	}
}

func (v *edgeTestFLVViewer) read(t *testing.T) *edge.Message {
	t.Helper()
	select {
	case m := <-v.tags:
		return m
	case err := <-v.done:
		t.Fatalf("FLV viewer ended with %+v", err)
		return nil
	case <-time.After(edgeTestTimeout):
		t.Fatal("FLV viewer got no tag")
		return nil
	}
}

func (v *edgeTestFLVViewer) wait(t *testing.T) error {
	t.Helper()
	select {
	case err := <-v.done:
		return err
	case <-time.After(edgeTestTimeout):
		t.Fatal("FLV response did not end")
		return nil
	}
}

func edgeTestSameTag(t *testing.T, got, want *edge.Message) {
	t.Helper()
	if got.Type != want.Type || got.Timestamp != want.Timestamp || !bytes.Equal(got.Payload, want.Payload) {
		t.Fatalf("FLV tag type=%v ts=%v %vB, want type=%v ts=%v %vB",
			got.Type, got.Timestamp, len(got.Payload), want.Type, want.Timestamp, len(want.Payload))
	}
}

func TestEdgeFLVViewer_SharesHubWithRTMPPlayer(t *testing.T) {
	f := newEdgeFLVFixture(t, edgeViewerWriteTimeout)
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)

	cached := []*edge.Message{
		edgeTestMetadata(t, 0, "live"), edgeTestAacSequenceHeader(0), edgeTestAvcSequenceHeader(0),
		edgeTestVideo(0, append([]byte{0x17, 0x01, 0, 0, 0}, bytes.Repeat([]byte{0x65}, 1000)...)...),
	}
	for _, m := range cached {
		d.upstream.messages <- m
		edgeTestSameMessage(t, a.read(t), m)
	}

	flv := f.get(t, "/live/livestream.flv?token=b")
	f.dialer.none(t)
	if want := edge.FLVHeader(true, true); !bytes.Equal(flv.header, want) {
		t.Fatalf("FLV header %x, want %x", flv.header, want)
	}
	for _, m := range cached {
		edgeTestSameTag(t, flv.read(t), m)
	}

	audio := edgeTestAacRaw(23)
	d.upstream.messages <- audio
	edgeTestSameMessage(t, a.read(t), audio)
	edgeTestSameTag(t, flv.read(t), audio)

	if got := f.backendCalls.Load(); got != 0 {
		t.Fatalf("edge viewers opened %v backends, want 0", got)
	}
}

func TestEdgeFLVViewer_FirstViewerStartsHub(t *testing.T) {
	f := newEdgeFLVFixture(t, edgeViewerWriteTimeout)
	flv := f.get(t, "/live/livestream.flv?token=a")
	d := f.dialer.next(t)
	if d.req.TcUrl != "rtmp://127.0.0.1/live" || d.req.StreamName != "livestream?token=a" || d.req.Protocol != "flv" {
		t.Fatalf("upstream stream %+v, want the FLV viewer's, protocol flv", d.req)
	}
	if want := edge.FLVHeader(true, true); !bytes.Equal(flv.header, want) {
		t.Fatalf("FLV header %x before any media, want %x", flv.header, want)
	}

	// An RTMP player of the same stream joins the FLV viewer's hub.
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1:1935/live", "livestream").start()
	f.dialer.none(t)
	m := edgeTestAvcSequenceHeader(40)
	d.upstream.messages <- m
	edgeTestSameTag(t, flv.read(t), m)
	edgeTestSameMessage(t, a.read(t), m)
}

func TestEdgeFLVViewer_HeaderFlagsFromCache(t *testing.T) {
	f := newEdgeFLVFixture(t, edgeViewerWriteTimeout)
	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	m := edgeTestAacSequenceHeader(0)
	d.upstream.messages <- m
	edgeTestSameMessage(t, a.read(t), m)

	flv := f.get(t, "/live/livestream.flv")
	if want := edge.FLVHeader(true, false); !bytes.Equal(flv.header, want) {
		t.Fatalf("FLV header %x for an audio-only cache, want %x", flv.header, want)
	}
	edgeTestSameTag(t, flv.read(t), m)
}

func TestEdgeFLVViewer_LeaveStartsLinger(t *testing.T) {
	f := newEdgeFLVFixture(t, edgeViewerWriteTimeout)
	flv := f.get(t, "/live/livestream.flv?leave")
	d := f.dialer.next(t)
	m := edgeTestAvcSequenceHeader(0)
	d.upstream.messages <- m
	edgeTestSameTag(t, flv.read(t), m)

	flv.resp.Body.Close()
	f.waitEnded(t, "leave")
	if got := f.timers.count(); got != 1 {
		t.Fatalf("linger timers %v, want 1 after the last viewer left", got)
	}
	f.timers.fireAll()
	edgeTestWaitClosed(t, d.upstream)
}

func TestEdgeFLVViewer_UpstreamErrorPastRetryTimeoutEndsResponse(t *testing.T) {
	f := newEdgeFLVFixture(t, edgeViewerWriteTimeout, edge.WithRetry(time.Millisecond, 0))
	flv := f.get(t, "/live/livestream.flv?fail")
	d := f.dialer.next(t)

	d.upstream.failures <- io.ErrUnexpectedEOF
	f.waitEnded(t, "fail")
	if err := flv.wait(t); err == nil {
		t.Fatal("FLV body ended with nil, want EOF or an error")
	}
}

// A raw HTTP client that sends the request and never reads the response.
func (v *edgeFLVFixture) stall(t *testing.T, target string) {
	t.Helper()
	conn, err := net.Dial("tcp", v.server.Listener.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { conn.Close() })
	fmt.Fprintf(conn, "GET %v HTTP/1.1\r\nHost: %v\r\n\r\n", target, v.server.Listener.Addr())
	// Read the status line only, so the handler has joined the hub.
	conn.SetReadDeadline(time.Now().Add(edgeTestTimeout))
	if line, err := bufio.NewReader(conn).ReadString('\n'); err != nil || !strings.Contains(line, "200") {
		t.Fatalf("stalled client status %q, %+v", line, err)
	}
}

// Sends 32 MB to a fast RTMP player, more than the socket buffers of the
// stalled viewer hold, then waits for the stalled viewer to leave the hub.
func (v *edgeFLVFixture) floodUntilOneViewer(t *testing.T, fast *edgeTestPlayer, up *fakeEdgeUpstream) {
	t.Helper()
	payload := append([]byte{0x27, 0x01, 0, 0, 0}, bytes.Repeat([]byte{0x41}, 256*1024)...)
	for i := 0; i < 128; i++ {
		m := edgeTestVideo(uint64(40*i), payload...)
		up.messages <- m
		edgeTestSameMessage(t, fast.read(t), m)
	}

	for deadline := time.Now().Add(edgeTestTimeout); time.Now().Before(deadline); time.Sleep(10 * time.Millisecond) {
		if v.viewerCount(t) == 1 {
			return
		}
	}
	t.Fatalf("stalled viewer still on the hub, viewers=%v", v.viewerCount(t))
}

func TestEdgeFLVViewer_BlockedWriteClosesOnlyTheSlowViewer(t *testing.T) {
	f := newEdgeFLVFixture(t, 100*time.Millisecond)
	fast := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	f.stall(t, "/live/livestream.flv?slow")

	f.floodUntilOneViewer(t, fast, d.upstream)
	f.waitEnded(t, "slow")

	m := edgeTestAvcInter(400)
	d.upstream.messages <- m
	edgeTestSameMessage(t, fast.read(t), m)
}

// The write timeout is longer than the test, so only the hub closing the
// viewer can end its blocked write.
func TestEdgeFLVViewer_OverflowEndsTheBlockedWrite(t *testing.T) {
	f := newEdgeFLVFixture(t, time.Minute, edge.WithQueueSize(4))
	fast := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	d := f.dialer.next(t)
	f.stall(t, "/live/livestream.flv?slow")

	f.floodUntilOneViewer(t, fast, d.upstream)
	f.waitEnded(t, "slow")
}

func TestHTTPStreamProxyServer_EdgeServesFLVOnly(t *testing.T) {
	hubs := newEdgeRTMPFixture(t)
	rtmpServer := &rtmpProxyServer{edgeHubs: hubs.hubs}

	var flvTsConns atomic.Int32
	newFlvTsConn := func(s *httpStreamProxyServer) {
		s.newFlvTsConn = func(ctx context.Context) *httpFlvTsConnection {
			flvTsConns.Add(1)
			pick := &lbfakes.FakeOriginLoadBalancer{}
			pick.PickReturns(nil, errors.New("no backend in edge tests"))
			return newHTTPFlvTsConnection(func(c *httpFlvTsConnection) {
				c.ctx = ctx
				c.loadBalancer = pick
			})
		}
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	mux, _, srv := captureMuxFromRun(t, &envfakes.FakeProxyEnvironment{}, &lbfakes.FakeOriginLoadBalancer{}, ctx,
		WithEdgeHubsOf(rtmpServer), newFlvTsConn)
	if srv.edgeHubs != hubs.hubs {
		t.Fatalf("HTTP stream server hubs %p, want the RTMP server's %p", srv.edgeHubs, hubs.hubs)
	}
	server := httptest.NewServer(mux)
	defer server.Close()

	// HTTP-TS stays on the pass-through.
	resp, err := http.Get(server.URL + "/live/livestream.ts")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if got := flvTsConns.Load(); got != 1 || resp.StatusCode != http.StatusInternalServerError {
		t.Fatalf("ts: %v pass-through connections, status %v, want 1 and the pick error", got, resp.Status)
	}
	hubs.dialer.none(t)

	resp, err = http.Get(server.URL + "/live/livestream.flv")
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	hubs.dialer.next(t)
	if got := flvTsConns.Load(); got != 1 || resp.Header.Get("Content-Type") != "video/x-flv" {
		t.Fatalf("flv: %v pass-through connections, content type %q, want 1 and video/x-flv", got, resp.Header.Get("Content-Type"))
	}

	// With the edge off, the RTMP server has no hubs and FLV stays on the pass-through.
	mux, _, srv = captureMuxFromRun(t, &envfakes.FakeProxyEnvironment{}, &lbfakes.FakeOriginLoadBalancer{}, ctx,
		WithEdgeHubsOf(&rtmpProxyServer{}), newFlvTsConn)
	if srv.edgeHubs != nil {
		t.Fatalf("edge off: HTTP stream server hubs %p, want nil", srv.edgeHubs)
	}
	off := httptest.NewServer(mux)
	defer off.Close()
	resp, err = http.Get(off.URL + "/live/livestream.flv")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if got := flvTsConns.Load(); got != 2 {
		t.Fatalf("edge off flv: %v pass-through connections, want 2", got)
	}
	hubs.dialer.none(t)
}
