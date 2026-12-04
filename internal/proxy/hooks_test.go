// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"

	"srsx/internal/env/envfakes"
	"srsx/internal/hooks"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/logger"
	"srsx/internal/rtmp"
)

const hookTestTimeout = 3 * time.Second

// A hook server that answers the start hooks with its reply and records each
// hook, in order.
type proxyTestHooks struct {
	server *httptest.Server
	reply  string
	got    chan map[string]any
}

func newProxyTestHooks(t *testing.T, reply string) *proxyTestHooks {
	t.Helper()
	v := &proxyTestHooks{reply: reply, got: make(chan map[string]any, 64)}
	v.server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		var body map[string]any
		json.Unmarshal(b, &body)

		v.got <- body
		if body["action"] == "on_play" || body["action"] == "on_publish" {
			w.Write([]byte(v.reply))
			return
		}
		w.Write([]byte(`{"code":0}`))
	}))
	t.Cleanup(v.server.Close)
	return v
}

func (v *proxyTestHooks) hooks() *hooks.Hooks {
	return hooks.New(v.server.URL+"/publish", v.server.URL+"/unpublish", v.server.URL+"/play", v.server.URL+"/stop")
}

// Sets the hooks of a fake env.
func (v *proxyTestHooks) env(environment *envfakes.FakeProxyEnvironment) {
	environment.HooksOnPublishReturns(v.server.URL + "/publish")
	environment.HooksOnUnpublishReturns(v.server.URL + "/unpublish")
	environment.HooksOnPlayReturns(v.server.URL + "/play")
	environment.HooksOnStopReturns(v.server.URL + "/stop")
}

// Waits for the next hook, and checks its action and fields.
func (v *proxyTestHooks) next(t *testing.T, action string, fields map[string]any) {
	t.Helper()
	select {
	case body := <-v.got:
		if body["action"] != action {
			t.Fatalf("hook %v, want %v", body, action)
		}
		for key, value := range fields {
			if body[key] != value {
				t.Fatalf("hook %v %v = %v, want %v", action, key, body[key], value)
			}
		}
	case <-time.After(hookTestTimeout):
		t.Fatalf("no hook, want %v", action)
	}
}

func (v *proxyTestHooks) none(t *testing.T) {
	t.Helper()
	select {
	case body := <-v.got:
		t.Fatalf("unexpected hook %v", body)
	case <-time.After(50 * time.Millisecond):
	}
}

// Serves an RTMP client whose backend fails to connect, so serve ends right
// after the hooks without an origin.
func serveRTMPHooks(t *testing.T, h *proxyTestHooks, req rtmp.Packet) (*connFixture, error) {
	t.Helper()
	f := newConnFixture()
	f.rc.hooks = h.hooks()
	queueDecode(f.clientProto, connectReqPacket("rtmp://127.0.0.1/live"), req)
	return f, f.rc.serve(context.Background(), f.netConn)
}

// on_play refuses an RTMP viewer before it reaches the origin, and a refused
// viewer gets no on_stop.
func TestRTMPHooks_OnPlayRefusesViewer(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	f, err := serveRTMPHooks(t, h, playReqPacket("livestream?token=bad"))
	if err == nil || !strings.Contains(err.Error(), "refused by hook") {
		t.Fatalf("connection ended with %+v, want refused", err)
	}

	h.next(t, "on_play", map[string]any{"type": "rtmp-play", "stream": "livestream", "param": "?token=bad"})
	h.none(t)

	if got := f.backendCalls.Load(); got != 0 {
		t.Fatalf("a refused viewer opened %v backends, want 0", got)
	}
}

// on_publish refuses an RTMP publisher before it connects to the origin.
func TestRTMPHooks_OnPublishRefusesPublisher(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	f, err := serveRTMPHooks(t, h, publishReqPacket("livestream"))
	if err == nil || !strings.Contains(err.Error(), "refused by hook") {
		t.Fatalf("connection ended with %+v, want refused", err)
	}

	h.next(t, "on_publish", map[string]any{"type": "fmle-publish", "stream": "livestream"})
	h.none(t)

	if got := f.backendCalls.Load(); got != 0 {
		t.Fatalf("a refused publisher opened %v backends, want 0", got)
	}
}

// An RTMP viewer that on_play allows goes on to the origin; on_stop comes
// when its connection ends, here at once since the origin fails.
func TestRTMPHooks_OnPlayAllowsAndOnStop(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f, err := serveRTMPHooks(t, h, playReqPacket("livestream"))
	if err == nil || !strings.Contains(err.Error(), "connect backend") {
		t.Fatalf("connection ended with %+v, want the backend error", err)
	}

	if got := f.backendCalls.Load(); got != 1 {
		t.Fatalf("an allowed viewer opened %v backends, want 1", got)
	}

	h.next(t, "on_play", map[string]any{"type": "rtmp-play", "stream": "livestream"})
	h.next(t, "on_stop", map[string]any{"stream": "livestream"})
	h.none(t)
}

// An RTMP publisher that on_publish allows gets on_unpublish when it ends.
func TestRTMPHooks_OnPublishAllowsAndOnUnpublish(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	if _, err := serveRTMPHooks(t, h, publishReqPacket("livestream")); err == nil || !strings.Contains(err.Error(), "connect backend") {
		t.Fatalf("connection ended with %+v, want the backend error", err)
	}

	h.next(t, "on_publish", map[string]any{"type": "fmle-publish", "stream": "livestream"})
	h.next(t, "on_unpublish", map[string]any{"stream": "livestream"})
	h.none(t)
}

// Plays or publishes on the edge with a client the proxy refuses, so its
// connect may fail anywhere, and returns the proxy connection's error.
func (v *edgeRTMPFixture) connectRefused(t *testing.T, typ RTMPClientType, tcUrl, streamName string) error {
	t.Helper()
	server, conn := net.Pipe()
	defer conn.Close()

	served := make(chan error, 1)
	rc := v.newConnection()
	go func() { served <- rc.serve(context.Background(), server) }()

	origin := &lbfakes.FakeOriginLoadBalancer{}
	origin.PickReturns(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}, nil)
	client := newRTMPClientToBackend(func(c *rtmpClientToBackend) {
		c.typ = typ
		c.loadBalancer = origin
		c.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
			return conn, nil
		}
	})

	conn.SetDeadline(time.Now().Add(edgeTestTimeout))
	if err := client.Connect(context.Background(), tcUrl, streamName); err == nil {
		t.Fatalf("connect %v/%v passed, want the proxy to close it", tcUrl, streamName)
	}

	select {
	case err := <-served:
		if err == nil {
			t.Fatal("proxy connection ended with nil, want an error")
		}
		return err
	case <-time.After(edgeTestTimeout):
		t.Fatal("proxy connection did not end")
		return nil
	}
}

// on_play refuses an RTMP viewer before it joins the edge: the edge pulls
// nothing and sends no on_stop.
func TestRTMPHooks_EdgeOnPlayRefusesViewer(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	f := newEdgeRTMPFixture(t)
	f.hooks = h.hooks()

	if err := f.connectRefused(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream?token=bad"); !strings.Contains(err.Error(), "refused by hook") {
		t.Fatalf("connection ended with %+v, want refused", err)
	}

	h.next(t, "on_play", map[string]any{"type": "rtmp-play", "stream": "livestream", "param": "?token=bad"})
	h.none(t)
	f.dialer.none(t)
}

// on_publish refuses an RTMP publisher on the edge before it connects to the
// origin.
func TestRTMPHooks_EdgeOnPublishRefusesPublisher(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	f := newEdgeRTMPFixture(t)
	f.hooks = h.hooks()

	if err := f.connectRefused(t, RTMPClientTypePublisher, "rtmp://127.0.0.1/live", "livestream"); !strings.Contains(err.Error(), "refused by hook") {
		t.Fatalf("connection ended with %+v, want refused", err)
	}

	h.next(t, "on_publish", map[string]any{"type": "fmle-publish", "stream": "livestream"})
	h.none(t)

	if got := f.backendCalls.Load(); got != 0 {
		t.Fatalf("a refused publisher opened %v backends, want 0", got)
	}
}

// An RTMP viewer that on_play allows plays from the edge; on_stop comes when
// it leaves.
func TestRTMPHooks_EdgeOnPlayAllowsAndOnStop(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f := newEdgeRTMPFixture(t)
	f.hooks = h.hooks()

	a := f.play(t, RTMPClientTypeViewer, "rtmp://127.0.0.1/live", "livestream").start()
	h.next(t, "on_play", nil)

	d := f.dialer.next(t)
	m := edgeTestAvcSequenceHeader(0)
	d.upstream.messages <- m
	edgeTestSameMessage(t, a.read(t), m)
	h.none(t)

	a.conn.Close()
	if err := a.wait(t); err != nil {
		t.Fatalf("player close ended the connection with %+v, want nil", err)
	}
	h.next(t, "on_stop", map[string]any{"stream": "livestream"})
}

// The vhost SRS gives an HTTP player: the vhost of the query, else its domain,
// else the Host without its port.
var httpPlayerVhosts = []struct{ host, query, vhost string }{
	{"a.com:8080", "token=ok", "a.com"},
	{"a.com", "token=ok", "a.com"},
	{"a.com:8080", "token=ok&vhost=b.com", "b.com"},
	{"a.com:8080", "token=ok&domain=b.com", "b.com"},
	{"a.com:8080", "domain=c.com&vhost=b.com", "b.com"},
	{"a.com:8080", "token=ok&vhost=__defaultVhost__", "__defaultVhost__"},
}

// on_play of an HTTP-FLV or HTTP-TS viewer names the stream of the origin the
// proxy passes it to.
func TestHTTPHooks_FlvAndTsHooksNameTheStreamOfTheOrigin(t *testing.T) {
	for _, ext := range []string{"flv", "ts"} {
		for _, c := range httpPlayerVhosts {
			h := newProxyTestHooks(t, `{"code":0}`)
			mux, _, lbFake := newHooksMux(t, h)

			target := fmt.Sprintf("http://%v/live/s.%v?%v", c.host, ext, c.query)
			mux.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, target, nil))

			h.next(t, "on_play", map[string]any{"vhost": c.vhost, "app": "live", "stream": "s"})
			if lbFake.PickCallCount() != 1 {
				t.Fatalf("%v: picked %v origins, want 1", target, lbFake.PickCallCount())
			}
			if _, picked := lbFake.PickArgsForCall(0); picked != c.vhost+"/live/s" {
				t.Fatalf("%v: picked the origin of %v, want %v/live/s that on_play allowed", target, picked, c.vhost)
			}
		}
	}
}

// on_play and on_stop of an HTTP-FLV edge viewer name the stream the edge pulls
// for it.
func TestHTTPHooks_EdgeFlvHooksNameTheStreamItPlays(t *testing.T) {
	for _, c := range httpPlayerVhosts {
		h := newProxyTestHooks(t, `{"code":0}`)
		f := newEdgeRTMPFixture(t)
		mux, _, _ := newHooksMux(t, h, func(s *httpStreamProxyServer) {
			s.edgeHubs = f.hubs
		})

		target := fmt.Sprintf("http://%v/live/s.flv?%v", c.host, c.query)
		ctx, cancel := context.WithCancel(context.Background())
		done := make(chan struct{})
		go func() {
			defer close(done)
			mux.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, target, nil).WithContext(ctx))
		}()

		want := map[string]any{"vhost": c.vhost, "app": "live", "stream": "s"}
		h.next(t, "on_play", want)
		if pulled, err := f.dialer.next(t).req.Key(); err != nil || pulled != c.vhost+"/live/s" {
			t.Fatalf("%v: the edge pulled %v %v, want %v/live/s that on_play allowed", target, pulled, err, c.vhost)
		}

		cancel()
		<-done
		h.next(t, "on_stop", want)
	}
}

func newHooksMux(t *testing.T, h *proxyTestHooks, opts ...func(*httpStreamProxyServer)) (*http.ServeMux, *httpStreamProxyServer, *lbfakes.FakeOriginLoadBalancer) {
	t.Helper()
	environment := &envfakes.FakeProxyEnvironment{}
	environment.HttpServerReturns(":0")
	h.env(environment)

	lbFake := &lbfakes.FakeOriginLoadBalancer{}
	lbFake.PickReturns(nil, errors.New("no backend in hook tests"))
	withHLSStore(t, lbFake)

	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	mux, _, srv := captureMuxFromRun(t, environment, lbFake, ctx, opts...)
	return mux, srv, lbFake
}

// on_play refuses an HTTP-FLV or HTTP-TS viewer with 403, before it reaches
// the origin.
func TestHTTPHooks_OnPlayRefusesFlvAndTs(t *testing.T) {
	for ext, typ := range map[string]string{"flv": "flv-play", "ts": "ts-play"} {
		h := newProxyTestHooks(t, `{"code":403}`)
		mux, _, lbFake := newHooksMux(t, h)

		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/s."+ext+"?token=bad", nil))
		if rec.Code != http.StatusForbidden {
			t.Fatalf("%v: status %v, want 403", ext, rec.Code)
		}

		h.next(t, "on_play", map[string]any{"type": typ, "app": "live", "stream": "s", "param": "?token=bad"})
		h.none(t)

		if lbFake.PickCallCount() != 0 {
			t.Fatalf("%v: a refused viewer picked an origin", ext)
		}
	}
}

// An allowed HTTP-FLV viewer gets on_stop when its request ends, even when the
// origin fails it.
func TestHTTPHooks_OnPlayAllowsAndOnStop(t *testing.T) {
	h := newProxyTestHooks(t, "0")
	mux, _, lbFake := newHooksMux(t, h)

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/s.flv", nil))

	h.next(t, "on_play", map[string]any{"type": "flv-play"})
	h.next(t, "on_stop", map[string]any{"type": "flv-play", "stream": "s"})

	if lbFake.PickCallCount() != 1 {
		t.Fatalf("picked %v origins, want 1", lbFake.PickCallCount())
	}
}

// on_play refuses an HLS viewer with 403, and starts no session.
func TestHLSHooks_OnPlayRefuses(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	mux, srv, _ := newHooksMux(t, h)

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/s.m3u8?token=bad", nil))
	if rec.Code != http.StatusForbidden {
		t.Fatalf("status %v, want 403", rec.Code)
	}

	h.next(t, "on_play", map[string]any{"type": "hls-play", "stream": "s", "param": "?token=bad"})

	srv.hlsSessions.Range(func(spbhid string, _ *hlsSession) bool {
		t.Fatalf("a refused viewer started session %v", spbhid)
		return false
	})
}

// An HLS viewer gets on_play once for its session, however many playlists
// and segments it fetches, and on_stop when it stops fetching for the TTL.
func TestHLSHooks_OneSessionPerViewer(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	mux, srv, lbFake := newHooksMux(t, h)
	lbFake.PickReturns(newHLSTestOrigin(t, "s-0.ts", nil), nil)

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/s.m3u8?token=abc", nil))
	if rec.Code != http.StatusFound {
		t.Fatalf("status %v, want 302", rec.Code)
	}

	h.next(t, "on_play", map[string]any{"type": "hls-play", "param": "?token=abc"})

	// The player follows the redirect and fetches its segments.
	location := rec.Header().Get("Location")
	spbhid := mustQuery(t, location, "spbhid")
	for _, target := range []string{location, location, "/live/s-0.ts?spbhid=" + spbhid} {
		rec = httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com"+target, nil))
		if rec.Code != http.StatusOK {
			t.Fatalf("%v: status %v, want served by the session", target, rec.Code)
		}
	}
	h.none(t)

	// Before the TTL the session stays; past it, it ends with on_stop.
	srv.expireHLSSessions(time.Now())
	h.none(t)

	srv.expireHLSSessions(time.Now().Add(srv.hlsSessionTTL))
	h.next(t, "on_stop", map[string]any{"type": "hls-play", "stream": "s"})

	if _, ok := srv.hlsSessions.Load(spbhid); ok {
		t.Fatal("the session is left after its end")
	}

	// A refresh of the ended session starts a new one.
	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com"+location, nil))
	if rec.Code != http.StatusFound || mustQuery(t, rec.Header().Get("Location"), "spbhid") == spbhid {
		t.Fatalf("status %v, Location %v, want a new session", rec.Code, rec.Header().Get("Location"))
	}

	h.next(t, "on_play", nil)
}

// A viewer allowed to play live/public must not use its session's spbhid to
// fetch any other path, such as live/secret as HTTP-FLV or HTTP-TS, which
// on_play was never asked about.
func TestHLSHooks_SessionServesOnlyItsSegments(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	mux, _, lbFake := newHooksMux(t, h)
	fetched := make(chan string, 16)
	lbFake.PickReturns(newHLSTestOrigin(t, "public-0.ts", fetched), nil)

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/public.m3u8", nil))

	h.next(t, "on_play", map[string]any{"stream": "public"})

	location := rec.Header().Get("Location")
	spbhid := mustQuery(t, location, "spbhid")

	for _, c := range []struct {
		target string
		status int
	}{
		{"/live/secret.flv?spbhid=" + spbhid, http.StatusForbidden},
		{"/live/secret-0.ts?spbhid=" + spbhid, http.StatusForbidden},
		// A segment before the playlist that lists it.
		{"/live/public-0.ts?spbhid=" + spbhid, http.StatusForbidden},
		{location, http.StatusOK},
		{"/live/public-0.ts?spbhid=" + spbhid, http.StatusOK},
		{"/live/secret.flv?spbhid=" + spbhid, http.StatusForbidden},
		{"/live/secret-0.ts?spbhid=" + spbhid, http.StatusForbidden},
	} {
		rec = httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com"+c.target, nil))
		if rec.Code != c.status {
			t.Fatalf("%v: status %v body %q, want %v", c.target, rec.Code, rec.Body.String(), c.status)
		}
	}
	h.none(t)

	close(fetched)
	var paths []string
	for path := range fetched {
		paths = append(paths, path)
	}

	if got, want := strings.Join(paths, " "), "/live/public.m3u8 /live/public-0.ts"; got != want {
		t.Fatalf("origin served %v, want %v", got, want)
	}
}

func TestHTTPHooks_RefusesQueryOfAnotherStream(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	mux, _, lbFake := newHooksMux(t, h)
	fetched := make(chan string, 16)
	lbFake.PickReturns(newHLSTestOrigin(t, "secret-0.ts", fetched), nil)

	for _, target := range []string{
		"/live/secret.flv?app=live&stream=public",
		"/live/secret.ts?app=live&stream=public",
		"/live/secret.m3u8?app=live&stream=public",
		"/live/secret.flv?stream=public",
		"/live/secret.m3u8?app=other",
	} {
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com"+target, nil))
		if rec.Code != http.StatusBadRequest {
			t.Fatalf("%v: status %v body %q, want 400", target, rec.Code, rec.Body.String())
		}
		h.none(t)
	}

	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com/live/secret.m3u8?app=live&stream=secret", nil))
	if rec.Code != http.StatusFound {
		t.Fatalf("query of the same stream: status %v body %q, want 302", rec.Code, rec.Body.String())
	}

	h.next(t, "on_play", map[string]any{"stream": "secret"})

	close(fetched)
	for path := range fetched {
		t.Fatalf("origin served %v", path)
	}
}

// A browser player on another site follows the redirect only when it allows
// the player's origin.
func TestHLSHooks_RedirectAllowsCORS(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	mux, _, _ := newHooksMux(t, h)

	req := httptest.NewRequest(http.MethodGet, "http://example.com/live/livestream.m3u8", nil)
	req.Header.Set("Origin", "http://player.example.com")
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)

	if rec.Code != http.StatusFound {
		t.Fatalf("status %v body %q, want 302", rec.Code, rec.Body.String())
	}
	if got := rec.Header().Get("Access-Control-Allow-Origin"); got != "*" {
		t.Fatalf("Access-Control-Allow-Origin %q, want *", got)
	}

	h.next(t, "on_play", map[string]any{"stream": "livestream"})
}

// An origin whose playlists list one segment, and which serves any other path
// with the path as its body. It sends each path it serves to fetched.
func newHLSTestOrigin(t *testing.T, segment string, fetched chan<- string) *lb.OriginServer {
	t.Helper()
	origin := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if fetched != nil {
			fetched <- r.URL.Path
		}
		if strings.HasSuffix(r.URL.Path, ".m3u8") {
			io.WriteString(w, "#EXTM3U\n#EXTINF:2.000\n"+segment+"\n")
			return
		}
		io.WriteString(w, r.URL.Path)
	}))
	t.Cleanup(origin.Close)
	host, port := httptestHostPort(t, origin)
	return &lb.OriginServer{IP: host, HTTP: []string{port}}
}

func mustQuery(t *testing.T, target, key string) string {
	t.Helper()
	u, err := url.Parse(target)
	if err != nil || u.Query().Get(key) == "" {
		t.Fatalf("no %v in %v", key, target)
	}
	return u.Query().Get(key)
}

// on_publish refuses a WHIP publisher, and on_play a WHEP player, with 403,
// before it reaches the origin.
func TestWebRTCHooks_StartRefuses(t *testing.T) {
	for _, c := range []struct {
		api, action, typ string
	}{{"whip", "on_publish", "rtc-publish"}, {"whep", "on_play", "rtc-play"}} {
		h := newProxyTestHooks(t, `{"code":403}`)
		f := newWebRTCFixture()
		f.server.hooks = h.hooks()

		req := httptest.NewRequest(http.MethodPost, "http://example.com/rtc/v1/"+c.api+"/?app=live&stream=demo&token=bad", strings.NewReader(sampleSDPOffer))
		rec := httptest.NewRecorder()

		handle := f.server.HandleApiForWHIP
		if c.api == "whep" {
			handle = f.server.HandleApiForWHEP
		}
		if err := handle(context.Background(), rec, req); err != nil {
			t.Fatalf("%v: %+v", c.api, err)
		}
		if rec.Code != http.StatusForbidden {
			t.Fatalf("%v: status %v, want 403", c.api, rec.Code)
		}

		h.next(t, c.action, map[string]any{"type": c.typ, "app": "live", "stream": "demo"})
		h.none(t)

		if f.lb.PickCallCount() != 0 {
			t.Fatalf("%v: a refused client picked an origin", c.api)
		}
	}
}

// A WHIP session that on_publish allows gets on_unpublish once, when it closes.
func TestWebRTCHooks_OnUnpublishWhenSessionCloses(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f := newWebRTCFixture()
	f.server.hooks = h.hooks()

	backend := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte(sampleSDPAnswer("18000")))
	}))
	defer backend.Close()

	f.server.backendURL = func(b *lb.OriginServer, r *http.Request) (string, error) {
		return backend.URL + r.URL.Path, nil
	}
	f.lb.PickReturns(&lb.OriginServer{IP: "10.0.0.1", API: []string{"1985"}, RTC: []string{"18000"}}, nil)

	req := httptest.NewRequest(http.MethodPost, "http://example.com/rtc/v1/whip/?app=live&stream=demo", strings.NewReader(sampleSDPOffer))
	if err := f.server.HandleApiForWHIP(context.Background(), httptest.NewRecorder(), req); err != nil {
		t.Fatalf("WHIP: %+v", err)
	}

	h.next(t, "on_publish", map[string]any{"type": "rtc-publish"})
	h.none(t)

	_, stored := f.lb.CreateRTCArgsForCall(0)
	session, _ := f.server.usernames.Load(stored.Ufrag)
	f.server.closeConnection(context.Background(), session)
	f.server.closeConnection(context.Background(), session)

	h.next(t, "on_unpublish", map[string]any{"type": "rtc-publish", "stream": "demo"})
	h.none(t)
}

// A WHIP client that the origin fails gets its on_unpublish at once.
func TestWebRTCHooks_OriginFailureEndsTheHook(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f := newWebRTCFixture()
	f.server.hooks = h.hooks()
	f.lb.PickReturns(nil, errors.New("no backend"))

	req := httptest.NewRequest(http.MethodPost, "http://example.com/rtc/v1/whip/?app=live&stream=demo", strings.NewReader(sampleSDPOffer))
	if err := f.server.HandleApiForWHIP(context.Background(), httptest.NewRecorder(), req); err == nil {
		t.Fatal("WHIP passed, want the pick error")
	}

	h.next(t, "on_publish", nil)
	h.next(t, "on_unpublish", nil)
}

// The stream ID gives the SRT client: m=publish is a publisher, and the keys
// other than r, h and m are the param.
func TestSRTHooks_ClientOfStreamID(t *testing.T) {
	for sid, want := range map[string][4]string{
		"#!::r=live/livestream,m=publish,secret=abc":     {"srt-publish", "live", "livestream", "?secret=abc"},
		"#!::h=a.com,r=live/s1,m=request":                {"srt-play", "live", "s1", ""},
		"#!::r=live/s2":                                  {"srt-play", "live", "s2", ""},
		"#!::r=live/s3,m=publish,token=x,expire=1700000": {"srt-publish", "live", "s3", "?token=x&expire=1700000"},
	} {
		client, err := newSRTHookClient(context.Background(), "1.2.3.4:9000", sid)
		if err != nil {
			t.Fatalf("%v: %+v", sid, err)
		}

		if client.Type != want[0] || client.App != want[1] || client.Stream != want[2] || client.Param != want[3] || client.IP != "1.2.3.4" {
			t.Fatalf("%v: client %+v, want %v", sid, client, want)
		}
	}
}

// A hook refuses an SRT caller: the conclusion gets the rejection, which a
// retry gets again, and the proxy never reaches the origin.
func TestSRTHooks_RefusedCallerGetsRejection(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":403}`)
	f := newSRTConnFixture()
	f.conn.hooks = h.hooks()
	addr := &net.UDPAddr{IP: net.ParseIP("1.2.3.4"), Port: 9000}

	hs0 := newHandshake0(0x1111)
	if _, err := f.conn.HandlePacket(hs0, addr, marshalOrFatal(t, hs0)); err != nil {
		t.Fatalf("handshake 0: %+v", err)
	}
	drainListenerWrite(t, f.listener, addr)

	hs2 := newHandshake2(0x1111, 0x418d5e4e, "#!::r=live/livestream,m=publish")
	for i := 0; i < 2; i++ {
		if _, err := f.conn.HandlePacket(hs2, addr, marshalOrFatal(t, hs2)); err != nil {
			t.Fatalf("handshake 2: %+v", err)
		}

		reply := &SRTHandshakePacket{}
		if err := reply.UnmarshalBinary(drainListenerWrite(t, f.listener, addr)); err != nil {
			t.Fatalf("unmarshal: %+v", err)
		}
		if reply.HandshakeType != srtRejectForbidden || reply.SocketID != 0x1111 {
			t.Fatalf("reply type %v to socket 0x%x, want %v to 0x1111", reply.HandshakeType, reply.SocketID, srtRejectForbidden)
		}
	}

	h.next(t, "on_publish", map[string]any{"type": "srt-publish", "stream": "livestream"})
	h.none(t)

	if f.lb.PickCallCount() != 0 {
		t.Fatal("a refused caller picked an origin")
	}
}

// The client's shutdown closes its connection: the backend is closed, every
// socket ID of the connection is removed, and the end hook runs once.
func TestSRTHooks_ShutdownClosesTheConnection(t *testing.T) {
	f := newSRTServerFixture()
	f.server.listener = f.listener

	h := newProxyTestHooks(t, `{"code":0}`)
	publisher := allowedSRTPublisher(t, h)
	backend := newFakeBackendUDP()
	conn := NewSRTConnection(func(c *SRTConnection) {
		c.ctx = logger.WithContext(context.Background())
		c.backendUDP = backend
		c.socketID = 0x2222
		c.hooks, c.hookClient = h.hooks(), publisher
	})

	f.server.sockets.Store(0x1111, conn)
	f.server.sockets.Store(0x2222, conn)

	shutdown := make([]byte, 16)
	binary.BigEndian.PutUint16(shutdown, 0x8005)
	binary.BigEndian.PutUint32(shutdown[12:], 0x2222)
	for i := 0; i < 2; i++ {
		if err := f.server.handleClientUDP(context.Background(), &net.UDPAddr{}, shutdown); err != nil {
			t.Fatalf("handleClientUDP: %+v", err)
		}
	}

	if got := <-backend.writes; string(got) != string(shutdown) {
		t.Fatal("the backend did not get the shutdown")
	}
	if !backend.closed.Load() {
		t.Fatal("the backend is not closed")
	}

	h.next(t, "on_unpublish", nil)
	h.none(t)

	f.server.sockets.Range(func(socketID uint32, c *SRTConnection) bool {
		if c == conn {
			t.Fatalf("socket 0x%x of the closed connection left", socketID)
		}
		return true
	})
}

// A connection with no client packet for the TTL is closed, and a live one is
// kept.
func TestSRTHooks_IdleConnectionCloses(t *testing.T) {
	f := newSRTServerFixture()
	h := newProxyTestHooks(t, `{"code":0}`)
	publisher := allowedSRTPublisher(t, h)
	idle := NewSRTConnection(func(c *SRTConnection) {
		c.ctx = logger.WithContext(context.Background())
		c.hooks, c.hookClient = h.hooks(), publisher
	})

	f.server.sockets.Store(1, idle)

	f.server.closeIdleConnections(time.Now())
	h.none(t)

	f.server.closeIdleConnections(time.Now().Add(f.server.sessionTTL + time.Second))
	h.next(t, "on_unpublish", nil)
	h.none(t)

	if _, ok := f.server.sockets.Load(1); ok {
		t.Fatal("the idle connection is left")
	}
}

// The origin's shutdown, after the handshake, goes to the client and closes
// the connection, which runs the end hook.
func TestSRTHooks_OriginShutdownClosesTheConnection(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f := newSRTConnFixture()
	f.conn.hooks = h.hooks()
	f.lb.PickReturns(&lb.OriginServer{IP: "127.0.0.1", SRT: []string{"20080"}}, nil)
	client := &net.UDPAddr{IP: net.ParseIP("1.2.3.4"), Port: 9000}

	hs0 := newHandshake0(0x1111)
	if _, err := f.conn.HandlePacket(hs0, client, marshalOrFatal(t, hs0)); err != nil {
		t.Fatalf("handshake 0: %+v", err)
	}
	drainListenerWrite(t, f.listener, client)

	f.backend.reads <- marshalOrFatal(t, &SRTHandshakePacket{ControlFlag: 0x80, SynCookie: 0x1234, PeerIP: net.ParseIP("127.0.0.1")})
	f.backend.reads <- marshalOrFatal(t, &SRTHandshakePacket{ControlFlag: 0x80, SRTSocketID: 0x2222, SynCookie: 0x1234, PeerIP: net.ParseIP("127.0.0.1")})

	hs2 := newHandshake2(0x1111, 0x418d5e4e, "#!::r=live/livestream,m=request")
	if _, err := f.conn.HandlePacket(hs2, client, marshalOrFatal(t, hs2)); err != nil {
		t.Fatalf("handshake 2: %+v", err)
	}
	drainListenerWrite(t, f.listener, client)

	h.next(t, "on_play", map[string]any{"type": "srt-play"})

	shutdown := make([]byte, 16)
	binary.BigEndian.PutUint16(shutdown, 0x8005)
	f.backend.reads <- shutdown
	if got := drainListenerWrite(t, f.listener, client); string(got) != string(shutdown) {
		t.Fatal("the client did not get the shutdown")
	}

	h.next(t, "on_stop", map[string]any{"type": "srt-play", "stream": "livestream"})
	if !f.backend.closed.Load() {
		t.Fatal("the backend is open after the shutdown")
	}
}

// A publisher of live/livestream that on_publish allowed.
func allowedSRTPublisher(t *testing.T, h *proxyTestHooks) *hooks.Client {
	t.Helper()
	client, err := newSRTHookClient(context.Background(), "1.2.3.4:9000", "#!::r=live/livestream,m=publish")
	if err != nil {
		t.Fatalf("hook client: %+v", err)
	}

	if err := h.hooks().OnPublish(context.Background(), client); err != nil {
		t.Fatalf("on_publish: %+v", err)
	}
	h.next(t, "on_publish", nil)
	return client
}

// A caller that on_publish allowed resends its conclusion while its origin is
// not there yet; the hook was already asked, so the caller gets one on_publish
// and one on_unpublish.
func TestSRTHooks_RetriedConclusionAsksOnce(t *testing.T) {
	h := newProxyTestHooks(t, `{"code":0}`)
	f := newSRTConnFixture()
	f.conn.hooks = h.hooks()
	f.lb.PickReturns(nil, errors.New("no origin yet"))
	addr := &net.UDPAddr{IP: net.ParseIP("1.2.3.4"), Port: 9000}

	hs0 := newHandshake0(0x1111)
	if _, err := f.conn.HandlePacket(hs0, addr, marshalOrFatal(t, hs0)); err != nil {
		t.Fatalf("handshake 0: %+v", err)
	}
	drainListenerWrite(t, f.listener, addr)

	hs2 := newHandshake2(0x1111, 0x418d5e4e, "#!::r=live/livestream,m=publish")
	for i := 0; i < 2; i++ {
		if _, err := f.conn.HandlePacket(hs2, addr, marshalOrFatal(t, hs2)); err == nil {
			t.Fatalf("conclusion %v with no origin passed", i)
		}
	}

	h.next(t, "on_publish", map[string]any{"stream": "livestream"})
	h.none(t)

	f.conn.Close()
	h.next(t, "on_unpublish", map[string]any{"stream": "livestream"})
	h.none(t)
}
