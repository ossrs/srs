// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/rtmp"
)

type edgeTestBody struct {
	*bytes.Reader
	closed bool
}

func (v *edgeTestBody) Close() error {
	v.closed = true
	return nil
}

func edgeTestFLVBody(header []byte, tags ...*Message) *edgeTestBody {
	b := append([]byte{}, header...)
	for _, m := range tags {
		b = append(b, FLVTag(m)...)
	}
	return &edgeTestBody{Reader: bytes.NewReader(b)}
}

func edgeTestReadUpstream(t *testing.T, up upstream, want ...*Message) {
	t.Helper()
	for i, w := range want {
		m, err := up.Read(context.Background())
		if err != nil {
			t.Fatalf("read %v: %+v", i, err)
		}
		if m.Type != w.Type || m.Timestamp != w.Timestamp || !bytes.Equal(m.Payload, w.Payload) {
			t.Fatalf("message %v got %+v, want %+v", i, m, w)
		}
	}
}

// What the C++ origin sends for HTTP-FLV: the header, then the metadata, the
// sequence headers and the GOP as tags.
func TestEdgeFLVUpstream_ReadsTags(t *testing.T) {
	tags := []*Message{
		edgeTestMetadata(t, 0, "live"),
		edgeTestAudio(0, 0xaf, 0x00, 0x12, 0x10),
		edgeTestVideo(0, 0x17, 0x00, 0x00, 0x00, 0x00),
		edgeTestVideo(40, 0x17, 0x01, 0x00, 0x00, 0x00, 0x65),
		edgeTestAudio(23, 0xaf, 0x01, 0x21),
		// Past 24 bits, the timestamp needs the extension byte.
		edgeTestVideo(0x01020304, 0x27, 0x01, 0x00, 0x00, 0x00, 0x41),
	}
	body := edgeTestFLVBody(FLVHeader(true, true), tags...)
	up, err := newFLVUpstream(body)
	if err != nil {
		t.Fatalf("header: %+v", err)
	}

	edgeTestReadUpstream(t, up, tags...)
	if _, err := up.Read(context.Background()); err == nil {
		t.Fatal("read past the end succeeded")
	}

	up.Close()
	if !body.closed {
		t.Fatal("close left the origin response open")
	}
}

// The spec allows other tag types, such as encrypted media; the hub caches
// and serves only audio, video and script data.
func TestEdgeFLVUpstream_SkipsOtherTagTypes(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	body := edgeTestFLVBody(FLVHeader(true, true),
		&Message{Type: rtmp.MessageType(15), Timestamp: 10, Payload: []byte{1, 2, 3}}, video)
	up, err := newFLVUpstream(body)
	if err != nil {
		t.Fatalf("header: %+v", err)
	}
	edgeTestReadUpstream(t, up, video)
}

// The data offset of the header is its size, 9 in version 1, but a writer
// may send a longer header.
func TestEdgeFLVUpstream_LongerHeaderSkipped(t *testing.T) {
	header := []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 12, 0xaa, 0xbb, 0xcc, 0, 0, 0, 0}
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	up, err := newFLVUpstream(edgeTestFLVBody(header, video))
	if err != nil {
		t.Fatalf("header: %+v", err)
	}
	edgeTestReadUpstream(t, up, video)
}

func TestEdgeFLVUpstream_BadHeaderRefused(t *testing.T) {
	for _, c := range []struct {
		name   string
		header []byte
	}{
		{"not FLV, such as an HTML error page", []byte("<html><body>error</body></html>")},
		{"data offset below 9", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 8, 0, 0, 0, 0}},
		{"truncated header", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0}},
		{"no PreviousTagSize0", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 9}},
		{"empty body", nil},
	} {
		if _, err := newFLVUpstream(edgeTestFLVBody(c.header)); err == nil {
			t.Errorf("%v: header accepted", c.name)
		}
	}
}

// An origin that dies in the middle of a tag.
func TestEdgeFLVUpstream_TruncatedTagIsError(t *testing.T) {
	audio := edgeTestAudio(23, 0xaf, 0x01, 0x21)
	video := FLVTag(edgeTestVideo(40, 0x17, 0x01, 0x00, 0x00, 0x00, 0x65))

	for _, c := range []struct {
		name string
		cut  int
	}{
		{"in the tag header", 5},
		{"in the tag data", 13},
		{"in the PreviousTagSize", len(video) - 2},
	} {
		b := append(FLVHeader(true, true), FLVTag(audio)...)
		b = append(b, video[:c.cut]...)
		up, err := newFLVUpstream(&edgeTestBody{Reader: bytes.NewReader(b)})
		if err != nil {
			t.Fatalf("%v: header: %+v", c.name, err)
		}
		edgeTestReadUpstream(t, up, audio)
		if _, err := up.Read(context.Background()); err == nil {
			t.Fatalf("%v: truncated tag read", c.name)
		} else if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("%v: %+v, want unexpected EOF", c.name, err)
		}
	}
}

// A fake origin HTTP server that serves one FLV stream and records the request.
type edgeTestFLVOrigin struct {
	server *httptest.Server
	status int

	lock     sync.Mutex
	requests []*http.Request
}

func newEdgeTestFLVOrigin(t *testing.T, tls bool, tags ...*Message) *edgeTestFLVOrigin {
	t.Helper()
	v := &edgeTestFLVOrigin{status: http.StatusOK}
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		v.lock.Lock()
		v.requests = append(v.requests, r.Clone(context.Background()))
		status := v.status
		v.lock.Unlock()

		if status != http.StatusOK {
			http.Error(w, "not found", status)
			return
		}
		w.Header().Set("Content-Type", "video/x-flv")
		w.Write(FLVHeader(true, true))
		for _, m := range tags {
			w.Write(FLVTag(m))
		}
		w.(http.Flusher).Flush()
		<-r.Context().Done()
	})
	if tls {
		v.server = httptest.NewTLSServer(handler)
	} else {
		v.server = httptest.NewServer(handler)
	}
	t.Cleanup(v.server.Close)
	return v
}

func (v *edgeTestFLVOrigin) port(t *testing.T) string {
	t.Helper()
	u, err := url.Parse(v.server.URL)
	if err != nil {
		t.Fatal(err)
	}
	return u.Port()
}

func (v *edgeTestFLVOrigin) reset() {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.requests = nil
}

func (v *edgeTestFLVOrigin) request(t *testing.T) *http.Request {
	t.Helper()
	v.lock.Lock()
	defer v.lock.Unlock()
	if len(v.requests) != 1 {
		t.Fatalf("origin got %v requests, want 1", len(v.requests))
	}
	return v.requests[0]
}

func edgeTestFLVLB(server *lb.OriginServer) *lbfakes.FakeOriginLoadBalancer {
	loadBalancer := &lbfakes.FakeOriginLoadBalancer{}
	loadBalancer.PickReturns(server, nil)
	return loadBalancer
}

// A closed port, so a test that dials it by mistake fails at once.
func edgeTestClosedPort(t *testing.T) string {
	t.Helper()
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	_, port, _ := net.SplitHostPort(l.Addr().String())
	l.Close()
	return port
}

func TestEdgeFLVUpstream_DialPlaysOriginFLV(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, false, video)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}

	req := &PlayRequest{TcUrl: "rtmp://example.com/live", StreamName: "livestream?token=abc"}
	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, req, "http")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}
	defer up.Close()
	edgeTestReadUpstream(t, up, video)

	r := origin.request(t)
	if r.Method != http.MethodGet || r.URL.Path != "/live/livestream.flv" || r.URL.RawQuery != "token=abc" {
		t.Fatalf("origin got %v %v, want GET /live/livestream.flv?token=abc", r.Method, r.URL)
	}
	// The origin picks the vhost by Host, as RTMP picks it by tcUrl.
	if r.Host != "example.com" {
		t.Fatalf("origin got Host %q, want the vhost example.com", r.Host)
	}
}

// An RTMP viewer that starts the hub names the vhost and its token in the
// tcUrl, which the RTMP upstream sends to the origin as they are. SRS takes the
// vhost of an HTTP request from its query before the Host.
func TestEdgeFLVUpstream_DialKeepsTcUrlQuery(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}

	req := &PlayRequest{TcUrl: "rtmp://127.0.0.1/live?vhost=a.com&token=abc", StreamName: "livestream?type=b"}
	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, req, "http")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}
	up.Close()

	r := origin.request(t)
	if r.URL.Path != "/live/livestream.flv" || r.URL.RawQuery != "vhost=a.com&token=abc&type=b" {
		t.Fatalf("origin got %v, want /live/livestream.flv?vhost=a.com&token=abc&type=b", r.URL)
	}
}

// An IP or a name without a dot is the default vhost, so the Host stays the
// origin's address.
func TestEdgeFLVUpstream_DialDefaultVhostKeepsOriginHost(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}

	for _, tcUrl := range []string{"rtmp://127.0.0.1:1935/live", "rtmp://localhost/live", "rtmp://__defaultVhost__/live"} {
		origin.reset()
		up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &PlayRequest{TcUrl: tcUrl, StreamName: "livestream"}, "http")
		if err != nil {
			t.Fatalf("%v: dial: %+v", tcUrl, err)
		}
		up.Close()

		if r := origin.request(t); r.Host != "127.0.0.1:"+origin.port(t) || r.URL.Path != "/live/livestream.flv" || r.URL.RawQuery != "" {
			t.Fatalf("%v: origin got Host %q and %v, want 127.0.0.1:%v and /live/livestream.flv", tcUrl, r.Host, r.URL, origin.port(t))
		}
	}
}

// An origin serves HTTPS-FLV on its own port, with a certificate the proxy
// cannot verify, such as the self-signed one SRS ships.
func TestEdgeFLVUpstream_DialFLVSUsesHTTPSPort(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, true, video)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"},
		HTTP: []string{edgeTestClosedPort(t)}, HTTPS: []string{origin.port(t)}}

	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}, "https")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}
	defer up.Close()
	edgeTestReadUpstream(t, up, video)

	if r := origin.request(t); r.TLS == nil || r.URL.Path != "/live/livestream.flv" {
		t.Fatalf("origin got %v, TLS %v, want /live/livestream.flv over TLS", r.URL, r.TLS != nil)
	}
}

// Only an origin the dial cannot reach is unreachable: one that answers may
// still hold the stream.
func TestEdgeFLVUpstream_DialRefused(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	origin.status = http.StatusNotFound
	req := &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}

	for _, c := range []struct {
		name        string
		scheme      string
		server      *lb.OriginServer
		unreachable bool
	}{
		{"stream not published, 404", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}, false},
		{"no HTTP server", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}, false},
		{"no HTTPS server", "https", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}, false},
		{"origin down", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{edgeTestClosedPort(t)}}, true},
	} {
		up, err := dialFLVUpstream(context.Background(), newFLVClient(), c.server, req, c.scheme)
		if err == nil {
			up.Close()
			t.Errorf("%v: dial succeeded", c.name)
		} else if got := errors.Is(err, lb.ErrOriginUnreachable); got != c.unreachable {
			t.Errorf("%v: unreachable %v, want %v, err %+v", c.name, got, c.unreachable, err)
		}
	}
}

// The hub closes the upstream to stop a Read blocked on an origin that sends
// nothing.
func TestEdgeFLVUpstream_CloseStopsBlockedRead(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}
	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}, "http")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}

	done := make(chan error, 1)
	go func() {
		_, err := up.Read(context.Background())
		done <- err
	}()
	up.Close()
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("read after close succeeded")
		}
	case <-time.After(edgeTestTimeout):
		t.Fatal("close left the read blocked")
	}
}

// Dials the origin's RTMP port, which these tests keep closed, as the proxy's
// RTMP dial does first, and counts the dials.
func edgeTestRTMPDial(dials *atomic.Int32) Option {
	return WithRTMPDial(func(ctx context.Context, origin *lb.OriginServer, req *PlayRequest) (RTMPPlay, error) {
		dials.Add(1)
		var d net.Dialer
		c, err := d.DialContext(ctx, "tcp", net.JoinHostPort(origin.IP, origin.RTMP[0]))
		if err != nil {
			return nil, err
		}
		c.Close()
		return nil, errors.New("RTMP port of the test origin is open")
	})
}

func TestEdgeHubs_ProtocolPicksUpstream(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	plain := newEdgeTestFLVOrigin(t, false, video)
	secure := newEdgeTestFLVOrigin(t, true, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)},
		HTTP: []string{plain.port(t)}, HTTPS: []string{secure.port(t)}})

	for _, c := range []struct {
		protocol string
		origin   *edgeTestFLVOrigin
	}{{"flv", plain}, {"flvs", secure}} {
		hubs := NewHubs(context.Background(), loadBalancer, func(v *Hubs) { v.config.Protocol = c.protocol })
		viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
		if err != nil {
			t.Fatalf("%v: join %+v", c.protocol, err)
		}
		if m := edgeTestRead(t, viewer); !bytes.Equal(m.Payload, video.Payload) {
			t.Fatalf("%v: got %+v, want %+v", c.protocol, m, video)
		}
		c.origin.request(t)
		viewer.Leave()
		hubs.Close()
	}

	// The RTMP port is closed, so an RTMP pull fails and, with no retry, closes
	// the viewer.
	var rtmpDials atomic.Int32
	hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) { v.config.Protocol, v.retryTimeout = "rtmp", 0 })
	defer hubs.Close()
	viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
	if err != nil {
		t.Fatalf("rtmp: join %+v", err)
	}
	edgeTestReadError(t, viewer)
	if got := rtmpDials.Load(); got != 1 {
		t.Fatalf("rtmp: %v RTMP dials, want 1", got)
	}
}

// With follow client on, the viewer that starts a hub picks its upstream: an
// HTTP-FLV viewer pulls HTTP-FLV, even when the configured protocol is flvs, and
// an RTMP viewer pulls RTMP. A viewer with no protocol keeps the configured one.
func TestEdgeHubs_FollowClientPicksViewerProtocol(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	plain := newEdgeTestFLVOrigin(t, false, video)
	secure := newEdgeTestFLVOrigin(t, true, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)},
		HTTP: []string{plain.port(t)}, HTTPS: []string{secure.port(t)}})

	for _, c := range []struct {
		name           string
		protocol       string
		followClient   bool
		clientProtocol string
		// Nil when the upstream is RTMP, whose port is closed.
		origin *edgeTestFLVOrigin
	}{
		{"rtmp follows an flv viewer", "rtmp", true, "flv", plain},
		{"flvs follows an flv viewer", "flvs", true, "flv", plain},
		{"flv follows an rtmp viewer", "flv", true, "rtmp", nil},
		{"flvs kept for no client protocol", "flvs", true, "", secure},
		{"flv kept for an rtmp viewer when off", "flv", false, "rtmp", plain},
		{"rtmp kept for an flv viewer when off", "rtmp", false, "flv", nil},
	} {
		plain.reset()
		secure.reset()
		// With no retry, an RTMP pull of the closed port closes the viewer.
		var rtmpDials atomic.Int32
		hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) {
			v.config.Protocol, v.config.FollowClient, v.retryTimeout = c.protocol, c.followClient, 0
		})
		viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", Protocol: c.clientProtocol})
		if err != nil {
			t.Fatalf("%v: join %+v", c.name, err)
		}

		if c.origin == nil {
			edgeTestReadError(t, viewer)
			for _, o := range []*edgeTestFLVOrigin{plain, secure} {
				o.lock.Lock()
				n := len(o.requests)
				o.lock.Unlock()
				if n != 0 {
					t.Fatalf("%v: an FLV origin got %v requests, want an RTMP pull", c.name, n)
				}
			}
			if got := rtmpDials.Load(); got != 1 {
				t.Fatalf("%v: %v RTMP dials, want 1", c.name, got)
			}
		} else {
			if got := rtmpDials.Load(); got != 0 {
				t.Fatalf("%v: %v RTMP dials, want an FLV pull", c.name, got)
			}
			if m := edgeTestRead(t, viewer); !bytes.Equal(m.Payload, video.Payload) {
				t.Fatalf("%v: got %+v, want %+v", c.name, m, video)
			}
			c.origin.request(t)
		}
		viewer.Leave()
		hubs.Close()
	}
}

// Only the viewer that starts a hub picks its upstream: a later viewer of
// another protocol joins the running pull.
func TestEdgeHubs_FollowClientKeepsTheFirstViewersUpstream(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, false, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)}, HTTP: []string{origin.port(t)}})
	var rtmpDials atomic.Int32
	hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) { v.config.Protocol, v.config.FollowClient = "rtmp", true })
	defer hubs.Close()

	a, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", Protocol: "flv"})
	if err != nil {
		t.Fatalf("flv viewer: join %+v", err)
	}
	defer a.Leave()
	if m := edgeTestRead(t, a); !bytes.Equal(m.Payload, video.Payload) {
		t.Fatalf("flv viewer: got %+v, want %+v", m, video)
	}

	b, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", Protocol: "rtmp"})
	if err != nil {
		t.Fatalf("rtmp viewer: join %+v", err)
	}
	defer b.Leave()
	if m := edgeTestRead(t, b); !bytes.Equal(m.Payload, video.Payload) {
		t.Fatalf("rtmp viewer: got %+v from the cache, want %+v", m, video)
	}
	origin.request(t)
	if got := loadBalancer.PickCallCount(); got != 1 {
		t.Fatalf("picked an origin %v times, want 1", got)
	}
	if got := rtmpDials.Load(); got != 0 {
		t.Fatalf("%v RTMP dials, want the FLV pull of the first viewer only", got)
	}
}

// The hubs share one HTTP client, so two streams pulled at the same time must
// each get their own origin connection and media, and one ending must leave
// the other playing.
func TestEdgeHubs_FLVStreamsPullOnTheirOwnConnections(t *testing.T) {
	for _, protocol := range []string{"flv", "flvs"} {
		a1, b1, b2 := edgeTestVideo(40, 0x17, 0x01, 0xa1), edgeTestVideo(40, 0x17, 0x01, 0xb1), edgeTestVideo(80, 0x27, 0x01, 0xb2)
		endA, moreB := make(chan struct{}), make(chan struct{})
		var lock sync.Mutex
		conns := map[string]string{}
		handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			lock.Lock()
			conns[r.URL.Path] = r.RemoteAddr
			lock.Unlock()

			w.Header().Set("Content-Type", "video/x-flv")
			w.Write(FLVHeader(true, true))
			switch r.URL.Path {
			case "/live/a.flv":
				w.Write(FLVTag(a1))
				w.(http.Flusher).Flush()
				select {
				case <-endA:
				case <-r.Context().Done():
				}
			case "/live/b.flv":
				w.Write(FLVTag(b1))
				w.(http.Flusher).Flush()
				select {
				case <-moreB:
					w.Write(FLVTag(b2))
					w.(http.Flusher).Flush()
				case <-r.Context().Done():
					return
				}
				<-r.Context().Done()
			}
		})
		var server *httptest.Server
		origin := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)}}
		if protocol == "flvs" {
			server = httptest.NewTLSServer(handler)
		} else {
			server = httptest.NewServer(handler)
		}
		u, _ := url.Parse(server.URL)
		origin.HTTP, origin.HTTPS = []string{u.Port()}, []string{u.Port()}

		t.Cleanup(server.Close)
		hubs := NewHubs(context.Background(), edgeTestFLVLB(origin), func(v *Hubs) { v.config.Protocol, v.retryTimeout = protocol, 0 })
		// Closing the hubs ends the pulls, which a failed test leaves open and
		// the server waits for.
		t.Cleanup(func() { hubs.Close() })
		a, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "a"})
		if err != nil {
			t.Fatalf("%v: join a %+v", protocol, err)
		}
		b, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "b"})
		if err != nil {
			t.Fatalf("%v: join b %+v", protocol, err)
		}
		if m := edgeTestRead(t, a); !bytes.Equal(m.Payload, a1.Payload) {
			t.Fatalf("%v: a got %x, want %x", protocol, m.Payload, a1.Payload)
		}
		if m := edgeTestRead(t, b); !bytes.Equal(m.Payload, b1.Payload) {
			t.Fatalf("%v: b got %x, want %x", protocol, m.Payload, b1.Payload)
		}

		lock.Lock()
		connA, connB := conns["/live/a.flv"], conns["/live/b.flv"]
		lock.Unlock()
		if connA == "" || connB == "" || connA == connB {
			t.Fatalf("%v: origin connections a=%q b=%q, want two", protocol, connA, connB)
		}

		close(endA)
		edgeTestReadError(t, a)
		close(moreB)
		if m := edgeTestRead(t, b); !bytes.Equal(m.Payload, b2.Payload) {
			t.Fatalf("%v: b after a ended got %x, want %x", protocol, m.Payload, b2.Payload)
		}

		b.Leave()
		hubs.Close()
		server.Close()
	}
}

// A fake origin that serves every stream, each with its own media: one video
// tag whose payload names the Host, path and query of the request. It records
// every request with the connection it came on and keeps the response open.
type edgeTestFLVMultiOrigin struct {
	server *httptest.Server

	lock  sync.Mutex
	pulls []edgeTestFLVPull
}

type edgeTestFLVPull struct {
	host, path, query, conn string
}

func newEdgeTestFLVMultiOrigin(t *testing.T, tls bool) *edgeTestFLVMultiOrigin {
	t.Helper()
	v := &edgeTestFLVMultiOrigin{}
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		v.lock.Lock()
		v.pulls = append(v.pulls, edgeTestFLVPull{r.Host, r.URL.Path, r.URL.RawQuery, r.RemoteAddr})
		v.lock.Unlock()

		w.Header().Set("Content-Type", "video/x-flv")
		w.Write(FLVHeader(true, true))
		w.Write(FLVTag(edgeTestFLVMedia(r.Host, r.URL.Path, r.URL.RawQuery)))
		w.(http.Flusher).Flush()
		<-r.Context().Done()
	})
	if tls {
		v.server = httptest.NewTLSServer(handler)
	} else {
		v.server = httptest.NewServer(handler)
	}
	t.Cleanup(v.server.Close)
	return v
}

func edgeTestFLVMedia(host, path, query string) *Message {
	return edgeTestVideo(40, append([]byte{0x17, 0x01}, host+path+"?"+query...)...)
}

func (v *edgeTestFLVMultiOrigin) address(t *testing.T) string {
	t.Helper()
	u, err := url.Parse(v.server.URL)
	if err != nil {
		t.Fatal(err)
	}
	return u.Host
}

// Viewers of many streams play at the same time through the hubs' one HTTP
// client. A hub is one stream: its vhost, from the tcUrl host or the vhost in
// the query, its app and its name, but not its token. Each hub pulls once, on
// its own origin connection, with the first viewer's Host and query, and every
// viewer gets the media of its hub.
func TestEdgeHubs_FLVManyStreamsAndOrigins(t *testing.T) {
	type join struct {
		tcUrl, streamName string
		// The index of the pull this viewer plays.
		pull int
	}
	type pull struct {
		origin int
		// The Host the origin sees; empty is the origin's own address, for the
		// default vhost.
		host, path, query string
	}

	manyJoins, manyPulls := []join{}, []pull{}
	for i := 0; i < 8; i++ {
		name := fmt.Sprintf("s%v", i)
		manyJoins = append(manyJoins,
			join{"rtmp://127.0.0.1/live", name + "?token=a", i},
			join{"rtmp://127.0.0.1/live", name + "?token=b", i})
		manyPulls = append(manyPulls, pull{i % 2, "", "/live/" + name + ".flv", "token=a"})
	}

	cases := []struct {
		name string
		// The stream URLs the LB sends to the second origin; the rest go to the
		// first.
		second []string
		joins  []join
		pulls  []pull
	}{
		{name: "two streams on one origin",
			joins: []join{{"rtmp://127.0.0.1/live", "a", 0}, {"rtmp://127.0.0.1/live", "b", 1}},
			pulls: []pull{{0, "", "/live/a.flv", ""}, {0, "", "/live/b.flv", ""}}},
		{name: "two streams on two origins", second: []string{"__defaultVhost__/live/b"},
			joins: []join{{"rtmp://127.0.0.1/live", "a", 0}, {"rtmp://127.0.0.1/live", "b", 1}},
			pulls: []pull{{0, "", "/live/a.flv", ""}, {1, "", "/live/b.flv", ""}}},
		{name: "one name in two apps",
			joins: []join{{"rtmp://127.0.0.1/live", "s", 0}, {"rtmp://127.0.0.1/game", "s", 1}},
			pulls: []pull{{0, "", "/live/s.flv", ""}, {0, "", "/game/s.flv", ""}}},
		{name: "one name on two vhosts by host",
			joins: []join{{"rtmp://a.example.com/live", "s", 0}, {"rtmp://b.example.com/live", "s", 1}},
			pulls: []pull{{0, "a.example.com", "/live/s.flv", ""}, {0, "b.example.com", "/live/s.flv", ""}}},
		{name: "one name on two vhosts by host on two origins", second: []string{"b.example.com/live/s"},
			joins: []join{{"rtmp://a.example.com/live", "s", 0}, {"rtmp://b.example.com/live", "s", 1}},
			pulls: []pull{{0, "a.example.com", "/live/s.flv", ""}, {1, "b.example.com", "/live/s.flv", ""}}},
		{name: "one name on two vhosts by query",
			joins: []join{{"rtmp://127.0.0.1/live", "s?vhost=a.example.com", 0}, {"rtmp://127.0.0.1/live", "s?vhost=b.example.com", 1}},
			pulls: []pull{{0, "127.0.0.1", "/live/s.flv", "vhost=a.example.com"}, {0, "127.0.0.1", "/live/s.flv", "vhost=b.example.com"}}},
		{name: "one stream by host and by vhost query",
			joins: []join{{"rtmp://a.example.com/live", "s?token=1", 0}, {"rtmp://127.0.0.1/live", "s?vhost=a.example.com&token=2", 0}},
			pulls: []pull{{0, "a.example.com", "/live/s.flv", "token=1"}}},
		{name: "one stream with two tokens",
			joins: []join{{"rtmp://127.0.0.1/live", "s?token=1", 0}, {"rtmp://127.0.0.1/live", "s?token=2", 0}},
			pulls: []pull{{0, "", "/live/s.flv", "token=1"}}},
		{name: "one name and token on two vhosts",
			joins: []join{{"rtmp://a.example.com/live", "s?token=1", 0}, {"rtmp://b.example.com/live", "s?token=1", 1}},
			pulls: []pull{{0, "a.example.com", "/live/s.flv", "token=1"}, {0, "b.example.com", "/live/s.flv", "token=1"}}},
		{name: "eight streams with two tokens each on two origins",
			second: []string{"__defaultVhost__/live/s1", "__defaultVhost__/live/s3", "__defaultVhost__/live/s5", "__defaultVhost__/live/s7"},
			joins:  manyJoins, pulls: manyPulls},
	}

	for _, protocol := range []string{"flv", "flvs"} {
		for _, c := range cases {
			name := fmt.Sprintf("%v %v", protocol, c.name)
			origins := []*edgeTestFLVMultiOrigin{newEdgeTestFLVMultiOrigin(t, protocol == "flvs"), newEdgeTestFLVMultiOrigin(t, protocol == "flvs")}
			servers := make([]*lb.OriginServer, len(origins))
			for i, o := range origins {
				_, port, _ := net.SplitHostPort(o.address(t))
				servers[i] = &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)}, HTTP: []string{port}, HTTPS: []string{port}}
			}
			loadBalancer := &lbfakes.FakeOriginLoadBalancer{}
			loadBalancer.PickStub = func(ctx context.Context, streamURL string) (*lb.OriginServer, error) {
				for _, s := range c.second {
					if s == streamURL {
						return servers[1], nil
					}
				}
				return servers[0], nil
			}

			hubs := NewHubs(context.Background(), loadBalancer, func(v *Hubs) { v.config.Protocol = protocol })
			t.Cleanup(func() { hubs.Close() })
			viewers := make([]*Viewer, len(c.joins))
			for i, j := range c.joins {
				viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: j.tcUrl, StreamName: j.streamName})
				if err != nil {
					t.Fatalf("%v: join %v/%v: %+v", name, j.tcUrl, j.streamName, err)
				}
				viewers[i] = viewer
			}

			for i, j := range c.joins {
				p := c.pulls[j.pull]
				host := p.host
				if host == "" {
					host = origins[p.origin].address(t)
				}
				want := edgeTestFLVMedia(host, p.path, p.query)
				if m := edgeTestRead(t, viewers[i]); !bytes.Equal(m.Payload, want.Payload) {
					t.Fatalf("%v: viewer of %v/%v got %q, want %q", name, j.tcUrl, j.streamName, m.Payload[2:], want.Payload[2:])
				}
			}

			if hubCount, viewerCount := hubs.Count(); hubCount != len(c.pulls) || viewerCount != len(c.joins) {
				t.Fatalf("%v: %v hubs and %v viewers, want %v and %v", name, hubCount, viewerCount, len(c.pulls), len(c.joins))
			}
			for i, o := range origins {
				var want []edgeTestFLVPull
				for _, p := range c.pulls {
					if p.origin == i {
						host := p.host
						if host == "" {
							host = o.address(t)
						}
						want = append(want, edgeTestFLVPull{host: host, path: p.path, query: p.query})
					}
				}

				o.lock.Lock()
				got := append([]edgeTestFLVPull(nil), o.pulls...)
				o.lock.Unlock()
				if len(got) != len(want) {
					t.Fatalf("%v: origin %v got %v pulls %+v, want %+v", name, i, len(got), got, want)
				}
				conns := map[string]bool{}
				for _, g := range got {
					conns[g.conn] = true
					found := false
					for _, w := range want {
						found = found || (g.host == w.host && g.path == w.path && g.query == w.query)
					}
					if !found {
						t.Fatalf("%v: origin %v got pull %+v, want one of %+v", name, i, g, want)
					}
				}
				if len(conns) != len(got) {
					t.Fatalf("%v: origin %v got %v pulls on %v connections, want one each", name, i, len(got), len(conns))
				}
			}

			for _, viewer := range viewers {
				viewer.Leave()
			}
			hubs.Close()
		}
	}
}
