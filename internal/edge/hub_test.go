// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"
	"errors"
	"fmt"
	"io"
	"slices"
	"sync"
	"testing"
	"time"

	"srsx/internal/env/envfakes"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
)

const edgeTestTimeout = 3 * time.Second

type fakeEdgeUpstream struct {
	messages chan *Message
	failures chan error
	closed   chan struct{}
	once     sync.Once
}

func newFakeEdgeUpstream() *fakeEdgeUpstream {
	return &fakeEdgeUpstream{
		messages: make(chan *Message, 16),
		failures: make(chan error, 1),
		closed:   make(chan struct{}),
	}
}

func (v *fakeEdgeUpstream) Read(ctx context.Context) (*Message, error) {
	select {
	case m := <-v.messages:
		return m, nil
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

func (v *fakeEdgeUpstream) isClosed() bool {
	select {
	case <-v.closed:
		return true
	default:
		return false
	}
}

type fakeEdgeDial struct {
	req      *PlayRequest
	origin   *lb.OriginServer
	upstream *fakeEdgeUpstream
}

// Each dial gets a new fake upstream and is reported on dials, so a test waits
// for the hub to start its pull. A dial fails with the next of errs, then with
// err.
type fakeEdgeDialer struct {
	dials chan *fakeEdgeDial
	lock  sync.Mutex
	errs  []error
	err   error
}

func newFakeEdgeDialer() *fakeEdgeDialer {
	return &fakeEdgeDialer{dials: make(chan *fakeEdgeDial, 16)}
}

func (v *fakeEdgeDialer) dial(ctx context.Context, req *PlayRequest, origin *lb.OriginServer) (upstream, error) {
	v.lock.Lock()
	err := v.err
	if len(v.errs) > 0 {
		err, v.errs = v.errs[0], v.errs[1:]
	}
	v.lock.Unlock()

	d := &fakeEdgeDial{req: req, origin: origin}
	if err == nil {
		d.upstream = newFakeEdgeUpstream()
	}
	// A hub that retries without a test reading its dials stops at Close.
	select {
	case v.dials <- d:
	case <-ctx.Done():
		return nil, ctx.Err()
	}
	if err != nil {
		return nil, err
	}
	return d.upstream, nil
}

// Reads every later dial until the test ends, so a hub that retries never
// waits for the test.
func (v *fakeEdgeDialer) drain(t *testing.T) {
	done := make(chan struct{})
	t.Cleanup(func() { close(done) })
	go func() {
		for {
			select {
			case <-v.dials:
			case <-done:
				return
			}
		}
	}()
}

// Reads the dials until none comes for 100 ms.
func (v *fakeEdgeDialer) settle(t *testing.T) {
	t.Helper()
	deadline := time.After(edgeTestTimeout)
	for {
		select {
		case <-v.dials:
		case <-time.After(100 * time.Millisecond):
			return
		case <-deadline:
			t.Fatal("the hub keeps dialing")
		}
	}
}

func (v *fakeEdgeDialer) setErr(err error) {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.err = err
}

func (v *fakeEdgeDialer) setErrs(errs ...error) {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.errs = errs
}

func edgeTestUnreachable(reason string) error {
	return fmt.Errorf("%w: %v", lb.ErrOriginUnreachable, reason)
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
	pending []*fakeEdgeTimer
}

type fakeEdgeTimer struct {
	d       time.Duration
	f       func()
	stopped bool
}

func (v *fakeEdgeTimers) afterFunc(d time.Duration, f func()) func() bool {
	v.lock.Lock()
	defer v.lock.Unlock()
	timer := &fakeEdgeTimer{d: d, f: f}
	v.pending = append(v.pending, timer)
	return func() bool {
		v.lock.Lock()
		defer v.lock.Unlock()
		stopped := !timer.stopped
		timer.stopped = true
		return stopped
	}
}

func (v *fakeEdgeTimers) count() int {
	v.lock.Lock()
	defer v.lock.Unlock()
	return len(v.pending)
}

// Fires every timer, even a stopped one: time.AfterFunc can fire after Stop
// returns false, so the hub must ignore a stale timer.
func (v *fakeEdgeTimers) fireAll() {
	v.lock.Lock()
	pending := v.pending
	v.pending = nil
	v.lock.Unlock()
	for _, timer := range pending {
		timer.f()
	}
}

var (
	edgeTestOriginA = &lb.OriginServer{IP: "10.0.0.1", ServerID: "a", RTMP: []string{"1935"}}
	edgeTestOriginB = &lb.OriginServer{IP: "10.0.0.2", ServerID: "b", RTMP: []string{"1935"}}
)

type edgeHubsFixture struct {
	hubs   *Hubs
	lb     *lbfakes.FakeOriginLoadBalancer
	dialer *fakeEdgeDialer
	timers *fakeEdgeTimers
}

// The LB picks origin A and re-picks B. Every attempt retries at once, and an
// upstream that delivered a message counts as played.
func newEdgeHubsFixture(t *testing.T, opts ...Option) *edgeHubsFixture {
	t.Helper()
	f := &edgeHubsFixture{lb: &lbfakes.FakeOriginLoadBalancer{}, dialer: newFakeEdgeDialer(), timers: &fakeEdgeTimers{}}
	f.lb.PickReturns(edgeTestOriginA, nil)
	f.lb.RepickReturns(edgeTestOriginB, nil)
	f.hubs = NewHubs(context.Background(), f.lb, append([]Option{func(v *Hubs) {
		v.dial = f.dialer.dial
		v.afterFunc = f.timers.afterFunc
		v.retryInterval = time.Millisecond
		v.replaceInterval = time.Millisecond
		v.minPlay = 0
	}}, opts...)...)
	t.Cleanup(func() { f.hubs.Close() })
	return f
}

func (v *edgeHubsFixture) join(t *testing.T, tcUrl, streamName string) *Viewer {
	t.Helper()
	viewer, err := v.hubs.Join(context.Background(), &PlayRequest{TcUrl: tcUrl, StreamName: streamName})
	if err != nil {
		t.Fatalf("join %v/%v: %+v", tcUrl, streamName, err)
	}
	return viewer
}

func edgeTestRead(t *testing.T, viewer *Viewer) *Message {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), edgeTestTimeout)
	defer cancel()
	m, err := viewer.Read(ctx)
	if err != nil {
		t.Fatalf("read: %+v", err)
	}
	return m
}

func edgeTestReadError(t *testing.T, viewer *Viewer) error {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), edgeTestTimeout)
	defer cancel()
	for {
		m, err := viewer.Read(ctx)
		if err != nil {
			if errors.Is(err, context.DeadlineExceeded) {
				t.Fatal("viewer not closed")
			}
			return err
		}
		_ = m
	}
}

func edgeTestWaitClosed(t *testing.T, up *fakeEdgeUpstream) {
	t.Helper()
	select {
	case <-up.closed:
	case <-time.After(edgeTestTimeout):
		t.Fatal("upstream not closed")
	}
}

func (v *edgeHubsFixture) hubCount() int {
	v.hubs.lock.Lock()
	defer v.hubs.lock.Unlock()
	return len(v.hubs.hubs)
}

func TestEdgeHubs_TwoViewersShareOneUpstream(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream?token=a")
	b := f.join(t, "rtmp://127.0.0.1/live", "livestream?token=b")

	d := f.dialer.next(t)
	f.dialer.none(t)
	if d.req.TcUrl != "rtmp://127.0.0.1/live" || d.req.StreamName != "livestream?token=a" {
		t.Fatalf("upstream stream %+v, want the first viewer's", d.req)
	}
	if got := f.hubCount(); got != 1 {
		t.Fatalf("hubs %v, want 1", got)
	}

	m := edgeTestVideo(40, 0x27, 0x01)
	d.upstream.messages <- m
	for _, viewer := range []*Viewer{a, b} {
		if got := edgeTestRead(t, viewer); got != m {
			t.Fatalf("viewer got %+v, want %+v", got, m)
		}
	}
}

func TestEdgeHubs_DifferentStreamsHaveOwnUpstreams(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "a")
	d0 := f.dialer.next(t)
	b := f.join(t, "rtmp://127.0.0.1/live", "b")
	d1 := f.dialer.next(t)
	if d0.req.StreamName != "a" || d1.req.StreamName != "b" {
		t.Fatalf("upstreams %+v and %+v, want a and b", d0.req, d1.req)
	}

	ma, mb := edgeTestVideo(1, 0x27, 0x01), edgeTestVideo(2, 0x27, 0x01)
	d0.upstream.messages <- ma
	d1.upstream.messages <- mb
	if got := edgeTestRead(t, a); got != ma {
		t.Fatalf("viewer a got %+v, want %+v", got, ma)
	}
	if got := edgeTestRead(t, b); got != mb {
		t.Fatalf("viewer b got %+v, want %+v", got, mb)
	}
}

func TestEdgeHubs_LateViewerGetsCacheThenLive(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	header := edgeTestVideo(0, 0x17, 0x00)
	keyframe := edgeTestVideo(0, 0x17, 0x01)
	inter := edgeTestVideo(40, 0x27, 0x01)
	for _, m := range []*Message{header, keyframe, inter} {
		d.upstream.messages <- m
		edgeTestRead(t, a)
	}

	late := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.none(t)
	live := edgeTestVideo(80, 0x27, 0x01)
	d.upstream.messages <- live
	for i, want := range []*Message{header, keyframe, inter, live} {
		if got := edgeTestRead(t, late); got != want {
			t.Fatalf("late viewer message %v got %+v, want %+v", i, got, want)
		}
	}
	if got := edgeTestRead(t, a); got != live {
		t.Fatalf("first viewer got %+v, want %+v", got, live)
	}
}

func TestEdgeHubs_GopCacheOffSendsHeadersOnly(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.config.GopCache = false })
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	header := edgeTestVideo(0, 0x17, 0x00)
	for _, m := range []*Message{header, edgeTestVideo(0, 0x17, 0x01)} {
		d.upstream.messages <- m
		edgeTestRead(t, a)
	}

	late := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	live := edgeTestVideo(40, 0x27, 0x01)
	d.upstream.messages <- live
	for i, want := range []*Message{header, live} {
		if got := edgeTestRead(t, late); got != want {
			t.Fatalf("late viewer message %v got %+v, want %+v", i, got, want)
		}
	}
}

func TestEdgeHubs_LastViewerLeavesClosesUpstreamAfterLinger(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	b := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	a.Leave()
	a.Leave()
	if got := f.timers.count(); got != 0 {
		t.Fatalf("linger timers %v with a viewer left, want 0", got)
	}

	b.Leave()
	if got := f.timers.count(); got != 1 {
		t.Fatalf("linger timers %v, want 1", got)
	}
	if d := f.timers.pending[0].d; d != 10*time.Second {
		t.Fatalf("linger %v, want 10s", d)
	}
	if d.upstream.isClosed() || f.hubCount() != 1 {
		t.Fatal("upstream closed before the linger ends")
	}

	f.timers.fireAll()
	edgeTestWaitClosed(t, d.upstream)
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after the linger, want 0", got)
	}

	f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.next(t)
}

func TestEdgeHubs_LingerOfTheConfig(t *testing.T) {
	f := newEdgeHubsFixture(t, WithConfig(Config{GopCache: true, Protocol: "rtmp", Linger: 3 * time.Second}))
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.next(t)

	a.Leave()
	if got := f.timers.count(); got != 1 {
		t.Fatalf("linger timers %v, want 1", got)
	}
	if d := f.timers.pending[0].d; d != 3*time.Second {
		t.Fatalf("linger %v, want 3s", d)
	}
}

func TestEdgeHubs_ViewerDuringLingerReusesUpstream(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	header := edgeTestVideo(0, 0x17, 0x00)
	d.upstream.messages <- header
	edgeTestRead(t, a)
	a.Leave()

	b := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.timers.fireAll()
	f.dialer.none(t)
	if d.upstream.isClosed() || f.hubCount() != 1 {
		t.Fatal("a stale linger closed the hub of a new viewer")
	}

	live := edgeTestVideo(40, 0x27, 0x01)
	d.upstream.messages <- live
	for i, want := range []*Message{header, live} {
		if got := edgeTestRead(t, b); got != want {
			t.Fatalf("message %v got %+v, want %+v", i, got, want)
		}
	}

	b.Leave()
	f.timers.fireAll()
	edgeTestWaitClosed(t, d.upstream)
}

func TestEdgeHubs_StaleLingerKeepsTheHubOfANewLinger(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	a.Leave()
	stale := f.timers.pending[0]

	b := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	b.Leave()
	if got := f.timers.count(); got != 2 {
		t.Fatalf("linger timers %v, want 2", got)
	}

	stale.f()
	if d.upstream.isClosed() || f.hubCount() != 1 {
		t.Fatal("a stale linger closed the hub before its new linger ended")
	}

	f.timers.fireAll()
	edgeTestWaitClosed(t, d.upstream)
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after the new linger, want 0", got)
	}
}

// A retry timeout of 0 gives up at the first failure.
func TestEdgeHubs_UpstreamErrorPastRetryTimeoutClosesViewers(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.retryTimeout = 0 })
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	b := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	d.upstream.failures <- errors.New("origin gone")
	for _, viewer := range []*Viewer{a, b} {
		edgeTestReadError(t, viewer)
	}
	edgeTestWaitClosed(t, d.upstream)
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after an upstream error, want 0", got)
	}

	a.Leave()
	if got := f.timers.count(); got != 0 {
		t.Fatalf("linger timers %v for a closed hub, want 0", got)
	}

	f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.next(t)
}

// No origin can be reached, so the hub tries in turn until the retry timeout
// and then closes its viewers.
func TestEdgeHubs_DialErrorsPastRetryTimeoutCloseViewers(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.retryTimeout = 100 * time.Millisecond })
	f.dialer.setErr(edgeTestUnreachable("origin down"))
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	if d := f.dialer.next(t); d.origin != edgeTestOriginA {
		t.Fatalf("first dial to %v, want origin A", d.origin)
	}
	if d := f.dialer.next(t); d.origin != edgeTestOriginB {
		t.Fatalf("second dial to %v, want the re-picked origin B", d.origin)
	}

	f.dialer.drain(t)
	edgeTestReadError(t, a)
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after the retry timeout, want 0", got)
	}
}

// The upstream played and broke, such as at an origin restart: the hub dials
// again after the replace interval, not at once and not after the retry
// interval.
func TestEdgeHubs_PlayedUpstreamIsReplacedAfterTheReplaceInterval(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) {
		v.retryInterval = time.Hour
		v.replaceInterval = 100 * time.Millisecond
	})
	viewer := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	d.upstream.messages <- edgeTestVideo(0, 0x17, 0x01)
	edgeTestRead(t, viewer)

	broken := time.Now()
	d.upstream.failures <- errors.New("origin gone")
	f.dialer.next(t)
	if waited := time.Since(broken); waited < 100*time.Millisecond {
		t.Fatalf("dialed again %v after the upstream that played broke, want after the replace interval 100ms", waited)
	}
}

// An origin that drops each play right after its first message, such as one
// that restarts in a loop, is dialed again only after the retry interval.
func TestEdgeHubs_UpstreamBrokenBeforeMinPlayWaitsTheRetryInterval(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) {
		v.retryInterval = 100 * time.Millisecond
		v.minPlay = time.Hour
	})
	viewer := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	d.upstream.messages <- edgeTestVideo(0, 0x17, 0x01)
	edgeTestRead(t, viewer)

	broken := time.Now()
	d.upstream.failures <- errors.New("origin gone")
	f.dialer.next(t)
	if waited := time.Since(broken); waited < 100*time.Millisecond {
		t.Fatalf("dialed again %v after an upstream that broke before the min play, want after the retry interval 100ms", waited)
	}
}

// Every play of the origin breaks right after its first message: the viewers
// are closed after the retry timeout, as with an origin that is down.
func TestEdgeHubs_UpstreamsBrokenBeforeMinPlayPastRetryTimeoutCloseViewers(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) {
		v.retryTimeout = 100 * time.Millisecond
		v.minPlay = time.Hour
	})
	viewer := f.join(t, "rtmp://127.0.0.1/live", "livestream")

	done := make(chan struct{})
	defer close(done)
	go func() {
		for {
			select {
			case d := <-f.dialer.dials:
				d.upstream.messages <- edgeTestVideo(0, 0x17, 0x01)
				for len(d.upstream.messages) > 0 {
					time.Sleep(time.Millisecond)
				}
				d.upstream.failures <- errors.New("origin gone")
			case <-done:
				return
			}
		}
	}()

	edgeTestReadError(t, viewer)
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after the retry timeout, want 0", got)
	}
}

// The origin serving the hub goes down: its upstream breaks and its dial
// fails, so the hub re-picks the stream, excluding that origin, and plays the
// new one to the same viewers, which get its sequence header and media. A late
// viewer gets only the new origin's cache.
func TestEdgeHubs_OriginDownRepicksAndKeepsViewers(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	b := f.join(t, "rtmp://127.0.0.1/live", "livestream?token=b")
	d0 := f.dialer.next(t)
	if d0.origin != edgeTestOriginA {
		t.Fatalf("first dial to %v, want the picked origin A", d0.origin)
	}
	if _, streamURL := f.lb.PickArgsForCall(0); streamURL != "__defaultVhost__/live/livestream" {
		t.Fatalf("picked the origin of %q, want __defaultVhost__/live/livestream", streamURL)
	}

	oldHeader, oldKeyframe := edgeTestVideo(0, 0x17, 0x00, 0x01), edgeTestVideo(0, 0x17, 0x01)
	for _, m := range []*Message{oldHeader, oldKeyframe} {
		d0.upstream.messages <- m
		for _, viewer := range []*Viewer{a, b} {
			if got := edgeTestRead(t, viewer); got != m {
				t.Fatalf("viewer got %+v, want %+v", got, m)
			}
		}
	}

	f.dialer.setErrs(edgeTestUnreachable("origin A down"))
	d0.upstream.failures <- errors.New("origin A gone")
	if d := f.dialer.next(t); d.origin != edgeTestOriginA {
		t.Fatalf("dial after the failure to %v, want the stream's pick, origin A", d.origin)
	}
	d1 := f.dialer.next(t)
	if d1.origin != edgeTestOriginB {
		t.Fatalf("dial after the failure to %v, want the re-picked origin B", d1.origin)
	}
	if d1.req.TcUrl != d0.req.TcUrl || d1.req.StreamName != d0.req.StreamName {
		t.Fatalf("re-pull of %+v, want the stream of the first pull %+v", d1.req, d0.req)
	}
	if got := f.lb.RepickCallCount(); got != 1 {
		t.Fatalf("re-picked %v times, want 1", got)
	}
	if _, streamURL, failed := f.lb.RepickArgsForCall(0); streamURL != "__defaultVhost__/live/livestream" || len(failed) != 1 || failed[0] != edgeTestOriginA {
		t.Fatalf("re-picked %q excluding %v, want __defaultVhost__/live/livestream excluding origin A", streamURL, failed)
	}
	edgeTestWaitClosed(t, d0.upstream)
	if got := f.hubCount(); got != 1 {
		t.Fatalf("hubs %v after the failover, want 1", got)
	}

	newHeader, newKeyframe := edgeTestVideo(0, 0x17, 0x00, 0x02), edgeTestVideo(0, 0x17, 0x01)
	d1.upstream.messages <- newHeader
	for _, viewer := range []*Viewer{a, b} {
		if got := edgeTestRead(t, viewer); got != newHeader {
			t.Fatalf("viewer got %+v after the failover, want the new sequence header %+v", got, newHeader)
		}
	}

	late := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.none(t)
	d1.upstream.messages <- newKeyframe
	for i, want := range []*Message{newHeader, newKeyframe} {
		if got := edgeTestRead(t, late); got != want {
			t.Fatalf("late viewer message %v got %+v, want %+v of the new origin", i, got, want)
		}
	}
	for _, viewer := range []*Viewer{a, b} {
		if got := edgeTestRead(t, viewer); got != newKeyframe {
			t.Fatalf("viewer got %+v, want %+v", got, newKeyframe)
		}
	}
}

// The first origin cannot be reached: the hub re-picks before any viewer gets
// a message, and the viewer plays the second origin.
func TestEdgeHubs_DialErrorRepicks(t *testing.T) {
	f := newEdgeHubsFixture(t)
	f.dialer.errs = []error{edgeTestUnreachable("origin A down")}
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	if d := f.dialer.next(t); d.origin != edgeTestOriginA {
		t.Fatalf("first dial to %v, want origin A", d.origin)
	}
	d := f.dialer.next(t)
	if d.origin != edgeTestOriginB {
		t.Fatalf("second dial to %v, want the re-picked origin B", d.origin)
	}

	m := edgeTestVideo(0, 0x17, 0x01)
	d.upstream.messages <- m
	if got := edgeTestRead(t, a); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}
}

// Two origins are down within their TTL: the hub re-picks without every origin
// that failed, not only the last, so it never dials a failed one again while a
// third origin is left. Once an origin delivered, a later failure starts over.
func TestEdgeHubs_RepickExcludesEveryFailedOrigin(t *testing.T) {
	f := newEdgeHubsFixture(t)
	originC := &lb.OriginServer{IP: "10.0.0.3", ServerID: "c", RTMP: []string{"1935"}}
	f.lb.RepickStub = func(ctx context.Context, streamURL string, failed []*lb.OriginServer) (*lb.OriginServer, error) {
		for _, origin := range []*lb.OriginServer{edgeTestOriginA, edgeTestOriginB, originC} {
			if !slices.Contains(failed, origin) {
				return origin, nil
			}
		}
		return nil, errors.New("no server available")
	}
	f.dialer.errs = []error{edgeTestUnreachable("origin A down"), edgeTestUnreachable("origin B down")}
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")

	var d *fakeEdgeDial
	for i, want := range []*lb.OriginServer{edgeTestOriginA, edgeTestOriginB, originC} {
		if d = f.dialer.next(t); d.origin != want {
			t.Fatalf("dial %v to %v, want %v", i, d.origin, want)
		}
	}
	if _, _, failed := f.lb.RepickArgsForCall(1); !slices.Equal(failed, []*lb.OriginServer{edgeTestOriginA, edgeTestOriginB}) {
		t.Fatalf("second re-pick without %v, want origins A and B", failed)
	}

	m := edgeTestVideo(0, 0x17, 0x01)
	d.upstream.messages <- m
	if got := edgeTestRead(t, a); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}
	f.dialer.setErrs(edgeTestUnreachable("origin A down"))
	d.upstream.failures <- errors.New("origin C gone")
	if d := f.dialer.next(t); d.origin != edgeTestOriginA {
		t.Fatalf("dial after origin C failed to %v, want the stream's pick, origin A", d.origin)
	}
	f.dialer.next(t)
	if _, _, failed := f.lb.RepickArgsForCall(2); !slices.Equal(failed, []*lb.OriginServer{edgeTestOriginA}) {
		t.Fatalf("re-pick after origin C delivered without %v, want origin A only", failed)
	}
}

// With no other origin, such as the single default backend, the hub picks the
// stream again, which may give the failed origin back once it restarts.
func TestEdgeHubs_NoOtherOriginPicksAgain(t *testing.T) {
	f := newEdgeHubsFixture(t)
	f.lb.RepickReturns(nil, errors.New("no server available except a"))
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d0 := f.dialer.next(t)

	f.dialer.setErrs(edgeTestUnreachable("origin A restarts"))
	d0.upstream.failures <- errors.New("origin A gone")
	f.dialer.next(t)
	d1 := f.dialer.next(t)
	if d1.origin != edgeTestOriginA {
		t.Fatalf("dial after the failure to %v, want origin A picked again", d1.origin)
	}
	if got := f.lb.PickCallCount(); got != 3 {
		t.Fatalf("picked %v times, want 3", got)
	}

	m := edgeTestVideo(0, 0x17, 0x01)
	d1.upstream.messages <- m
	if got := edgeTestRead(t, a); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}
}

// The upstream of an origin that is still up breaks, such as on a reset, while
// the stream's publisher stays on that origin: the hub plays the stream's pick
// again, and the pick stays for the publisher and every other viewer.
func TestEdgeHubs_UpstreamErrorKeepsTheStreamsPick(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	memLB := lb.NewMemoryLoadBalancer(&envfakes.FakeProxyEnvironment{})
	if err := memLB.Initialize(ctx); err != nil {
		t.Fatalf("initialize: %+v", err)
	}

	streamURL := "__defaultVhost__/live/livestream"
	originA := &lb.OriginServer{IP: "10.0.0.1", ServerID: "a", RTMP: []string{"1935"}, UpdatedAt: time.Now()}
	originB := &lb.OriginServer{IP: "10.0.0.2", ServerID: "b", RTMP: []string{"1935"}, UpdatedAt: time.Now()}
	if err := memLB.Update(ctx, originA); err != nil {
		t.Fatal(err)
	}
	if publisher, err := memLB.Pick(ctx, streamURL); err != nil || publisher.ID() != originA.ID() {
		t.Fatalf("publisher picked %v %+v, want origin A", publisher, err)
	}
	if err := memLB.Update(ctx, originB); err != nil {
		t.Fatal(err)
	}

	dialer := newFakeEdgeDialer()
	hubs := NewHubs(ctx, memLB, func(v *Hubs) {
		v.dial = dialer.dial
		v.afterFunc = (&fakeEdgeTimers{}).afterFunc
		v.retryInterval = time.Millisecond
	})
	defer hubs.Close()

	viewer, err := hubs.Join(ctx, &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
	if err != nil {
		t.Fatal(err)
	}
	d0 := dialer.next(t)
	m := edgeTestVideo(0, 0x17, 0x01)
	d0.upstream.messages <- m
	if got := edgeTestRead(t, viewer); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}

	d0.upstream.failures <- errors.New("read: connection reset by peer")
	d1 := dialer.next(t)
	if d1.origin.ID() != originA.ID() {
		t.Fatalf("dial after the reset to %v, want origin A of the publisher", d1.origin.ID())
	}
	if picked, err := memLB.Pick(ctx, streamURL); err != nil || picked.ID() != originA.ID() {
		t.Fatalf("the stream's pick %v %+v after the reset, want origin A of the publisher", picked, err)
	}

	m = edgeTestVideo(40, 0x27, 0x01)
	d1.upstream.messages <- m
	if got := edgeTestRead(t, viewer); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}
}

// A new upstream starts its own timeline, such as an FLV pull again from zero
// after the origin's publisher came back, or another origin after a failover.
// The viewers the hub keeps, and a viewer that joins later, play on from the
// last timestamp, never back.
func TestEdgeHubs_NewUpstreamKeepsTheViewersTimeline(t *testing.T) {
	f := newEdgeHubsFixture(t)
	viewer := f.join(t, "rtmp://127.0.0.1/live", "livestream")

	// Each upstream starts on a keyframe.
	var timeline []uint64
	play := func(up *fakeEdgeUpstream, timestamps ...uint64) {
		t.Helper()
		for i, ts := range timestamps {
			if i == 0 {
				up.messages <- edgeTestVideo(ts, 0x17, 0x01)
			} else {
				up.messages <- edgeTestVideo(ts, 0x27, 0x01)
			}
			timeline = append(timeline, edgeTestRead(t, viewer).Timestamp)
		}
	}

	d0 := f.dialer.next(t)
	play(d0.upstream, 0, 9960, 10000)

	d0.upstream.failures <- io.EOF
	d1 := f.dialer.next(t)
	play(d1.upstream, 0, 0, 40)

	f.dialer.setErrs(edgeTestUnreachable("origin A down"))
	d1.upstream.failures <- errors.New("origin A gone")
	f.dialer.next(t)
	d2 := f.dialer.next(t)
	play(d2.upstream, 5000, 5040)

	if want := []uint64{0, 9960, 10000, 10000, 10000, 10040, 10040, 10080}; !slices.Equal(timeline, want) {
		t.Fatalf("viewer timeline %v, want %v", timeline, want)
	}

	late := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	for i, want := range []uint64{10040, 10080} {
		if got := edgeTestRead(t, late).Timestamp; got != want {
			t.Fatalf("late viewer message %v at %v, want %v", i, got, want)
		}
	}
}

// An origin that answers and refuses the pull, such as one whose hook refuses
// the token, keeps the stream's pick: the stream's publisher may be on it.
func TestEdgeHubs_RefusingOriginKeepsPick(t *testing.T) {
	f := newEdgeHubsFixture(t)
	f.dialer.errs = []error{errors.New("origin A refuses the play")}
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")

	var d *fakeEdgeDial
	for i := 0; i < 2; i++ {
		if d = f.dialer.next(t); d.origin != edgeTestOriginA {
			t.Fatalf("dial %v to %v, want the stream's pick, origin A", i, d.origin)
		}
	}
	if got := f.lb.RepickCallCount(); got != 0 {
		t.Fatalf("re-picked %v times, want 0", got)
	}

	m := edgeTestVideo(0, 0x17, 0x01)
	d.upstream.messages <- m
	if got := edgeTestRead(t, a); got != m {
		t.Fatalf("viewer got %+v, want %+v", got, m)
	}
}

// A hub that cannot reach any origin still stops after its last viewer leaves
// and the linger ends, instead of retrying forever.
func TestEdgeHubs_LastViewerLeavingStopsRetries(t *testing.T) {
	f := newEdgeHubsFixture(t)
	f.dialer.setErr(errors.New("origin down"))
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	f.dialer.next(t)

	a.Leave()
	f.timers.fireAll()
	if got := f.hubCount(); got != 0 {
		t.Fatalf("hubs %v after the linger, want 0", got)
	}
	f.dialer.settle(t)
	f.dialer.none(t)
}

func TestEdgeHubs_OverflowClosesOnlyTheSlowViewer(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.queueSize = 2 })
	fast := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	slow := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d := f.dialer.next(t)

	var sent []*Message
	for i := 0; i < 3; i++ {
		m := edgeTestVideo(uint64(i*40), 0x27, 0x01)
		sent = append(sent, m)
		d.upstream.messages <- m
		if got := edgeTestRead(t, fast); got != m {
			t.Fatalf("fast viewer message %v got %+v, want %+v", i, got, m)
		}
	}

	if err := edgeTestReadError(t, slow); !errors.Is(err, ErrViewerOverflow) {
		t.Fatalf("slow viewer err %+v, want %v", err, ErrViewerOverflow)
	}
	if d.upstream.isClosed() || f.hubCount() != 1 {
		t.Fatal("the hub stopped for a slow viewer")
	}

	m := edgeTestVideo(120, 0x27, 0x01)
	d.upstream.messages <- m
	if got := edgeTestRead(t, fast); got != m {
		t.Fatalf("fast viewer got %+v, want %+v", got, m)
	}
}

func TestEdgeHubs_CloseStopsEveryHub(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "a")
	d0 := f.dialer.next(t)
	b := f.join(t, "rtmp://127.0.0.1/live", "b")
	d1 := f.dialer.next(t)
	b.Leave()

	f.hubs.Close()
	edgeTestWaitClosed(t, d0.upstream)
	edgeTestWaitClosed(t, d1.upstream)
	edgeTestReadError(t, a)

	if _, err := f.hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "a"}); err == nil {
		t.Fatal("join after close succeeded")
	}
}

func TestEdgeHubs_BadStreamURLRefused(t *testing.T) {
	f := newEdgeHubsFixture(t)
	if _, err := f.hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://bad host\x7f/live", StreamName: "a"}); err == nil {
		t.Fatal("join of a bad tcUrl succeeded")
	}
	f.dialer.none(t)
}

// A hub closes before it leaves the map. A viewer that joins in between gets a
// new hub with its own upstream, which the old hub's late remove keeps.
func TestEdgeHubs_JoinReplacesClosedHub(t *testing.T) {
	f := newEdgeHubsFixture(t)
	f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d0 := f.dialer.next(t)

	f.hubs.lock.Lock()
	var old *hub
	for _, h := range f.hubs.hubs {
		old = h
	}
	f.hubs.lock.Unlock()

	old.lock.Lock()
	old.closeLocked()
	old.lock.Unlock()

	b := f.join(t, "rtmp://127.0.0.1/live", "livestream")
	d1 := f.dialer.next(t)
	if got := f.hubCount(); got != 1 {
		t.Fatalf("hubs %v, want 1", got)
	}

	old.hubs.remove(old)
	if got := f.hubCount(); got != 1 {
		t.Fatalf("hubs %v after the old hub's remove, want the new one", got)
	}

	m := edgeTestVideo(40, 0x27, 0x01)
	d1.upstream.messages <- m
	if got := edgeTestRead(t, b); got != m {
		t.Fatalf("new viewer got %+v, want %+v", got, m)
	}
	edgeTestWaitClosed(t, d0.upstream)
	if _, ok := old.join(&PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}); ok {
		t.Fatal("a closed hub took a viewer")
	}
}
