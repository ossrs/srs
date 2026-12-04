// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	"srsx/internal/env/envfakes"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
)

// Two proxies that share one load balancer, as proxies that share Redis do,
// behind an L7 load balancer that sends each request to either of them.
type crossProxies struct {
	h      *proxyTestHooks
	muxes  [2]*http.ServeMux
	srvs   [2]*httpStreamProxyServer
	shared lb.OriginLoadBalancer
}

func newCrossProxies(t *testing.T, segment string, ttl string) *crossProxies {
	t.Helper()
	v := &crossProxies{h: newProxyTestHooks(t, `{"code":0}`)}

	environment := &envfakes.FakeProxyEnvironment{}
	environment.HttpServerReturns(":0")
	environment.OriginServerTTLReturns("300s")
	environment.HLSSessionTTLReturns(ttl)
	v.h.env(environment)

	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	v.shared = lb.NewMemoryLoadBalancer(environment)
	if err := v.shared.Initialize(ctx); err != nil {
		t.Fatalf("initialize the load balancer: %+v", err)
	}

	origin := newHLSTestOrigin(t, segment, nil)
	origin.ServerID, origin.UpdatedAt = "origin", time.Now()
	if err := v.shared.Update(ctx, origin); err != nil {
		t.Fatalf("register the origin: %+v", err)
	}

	for i := range v.muxes {
		v.muxes[i], _, v.srvs[i] = captureMuxFromRun(t, environment, v.shared, ctx)
	}
	return v
}

// GETs target from proxy i, which is 0 or 1.
func (v *crossProxies) get(t *testing.T, i int, target string) *httptest.ResponseRecorder {
	t.Helper()
	rec := httptest.NewRecorder()
	v.muxes[i].ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "http://example.com"+target, nil))
	return rec
}

// Starts an HLS session of stream on proxy i: the 302 and on_play. Returns
// the playlist URL with the session's spbhid, and the spbhid.
func (v *crossProxies) start(t *testing.T, i int, stream string) (string, string) {
	t.Helper()
	rec := v.get(t, i, "/live/"+stream+".m3u8?token=abc")
	if rec.Code != http.StatusFound {
		t.Fatalf("proxy %v: status %v %q, want 302", i+1, rec.Code, rec.Body.String())
	}

	v.h.next(t, "on_play", map[string]any{"type": "hls-play", "stream": stream, "param": "?token=abc"})
	location := rec.Header().Get("Location")
	return location, mustQuery(t, location, "spbhid")
}

// Checks that proxy i answers target with status.
func (v *crossProxies) want(t *testing.T, i int, target string, status int) {
	t.Helper()
	if rec := v.get(t, i, target); rec.Code != status {
		t.Fatalf("proxy %v GET %v: status %v %q Location %q, want %v",
			i+1, target, rec.Code, rec.Body.String(), rec.Header().Get("Location"), status)
	}
}

// A viewer fetches the playlist and a segment from proxy 1, then a segment and
// a refresh from proxy 2: proxy 2 serves the same session, and asks no hook.
func TestHLSCrossProxy_SegmentOnAnotherProxy(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	location, spbhid := p.start(t, 0, "s")
	segment := "/live/s-0.ts?spbhid=" + spbhid

	p.want(t, 0, location, http.StatusOK)
	p.want(t, 0, segment, http.StatusOK)
	p.want(t, 1, segment, http.StatusOK)
	p.want(t, 1, location, http.StatusOK)
	p.want(t, 1, segment, http.StatusOK)
	p.h.none(t)
}

// The playlist comes from proxy 2 before any request of the viewer reaches it,
// then the segments from proxy 1.
func TestHLSCrossProxy_PlaylistOnAnotherProxy(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	location, spbhid := p.start(t, 0, "s")

	p.want(t, 1, location, http.StatusOK)
	p.want(t, 0, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)
	p.want(t, 1, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)
	p.h.none(t)
}

// Every request goes to the other proxy than the one before: one on_play for
// the viewer, and no other hook while it plays.
func TestHLSCrossProxy_EveryRequestOnTheOtherProxy(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	location, spbhid := p.start(t, 0, "s")

	for i := 0; i < 10; i++ {
		p.want(t, (i+1)%2, location, http.StatusOK)
		p.want(t, i%2, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)
	}
	p.h.none(t)
}

// Two viewers of a stream start on different proxies: each its own session
// and on_play, and each served by both proxies.
func TestHLSCrossProxy_TwoViewersOnTwoProxies(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	location1, spbhid1 := p.start(t, 0, "s")
	location2, spbhid2 := p.start(t, 1, "s")
	if spbhid1 == spbhid2 {
		t.Fatalf("both viewers got session %v", spbhid1)
	}

	for _, location := range []string{location1, location2} {
		for i := 0; i < 2; i++ {
			p.want(t, i, location, http.StatusOK)
		}
	}

	for _, spbhid := range []string{spbhid1, spbhid2} {
		for i := 0; i < 2; i++ {
			p.want(t, i, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)
		}
	}
	p.h.none(t)
}

// The other proxy, like the one that started the session, serves only the
// segments of the session's own playlists, and of no other stream.
func TestHLSCrossProxy_ServesOnlyTheSessionSegments(t *testing.T) {
	p := newCrossProxies(t, "public-0.ts", "")
	location, spbhid := p.start(t, 0, "public")

	p.want(t, 1, "/live/public-0.ts?spbhid="+spbhid, http.StatusForbidden)
	p.want(t, 0, location, http.StatusOK)

	for i := 0; i < 2; i++ {
		p.want(t, i, "/live/public-0.ts?spbhid="+spbhid, http.StatusOK)
		p.want(t, i, "/live/secret-0.ts?spbhid="+spbhid, http.StatusForbidden)
		p.want(t, i, "/live/secret.flv?spbhid="+spbhid, http.StatusForbidden)
	}

	// A session of another stream starts a new one, on either proxy.
	for i := 0; i < 2; i++ {
		p.want(t, i, "/live/secret.m3u8?spbhid="+spbhid, http.StatusFound)
		p.h.next(t, "on_play", map[string]any{"stream": "secret"})
	}
	p.h.none(t)
}

// A segment of a session no proxy knows is not found on either proxy.
func TestHLSCrossProxy_UnknownSession(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	for i := 0; i < 2; i++ {
		p.want(t, i, "/live/s-0.ts?spbhid=unknown", http.StatusNotFound)
	}
	p.h.none(t)
}

// A viewer that moves to proxy 2 for good: proxy 1 sends no on_stop while
// proxy 2 serves the viewer, and one on_stop after the viewer stops; proxy 2
// sends none. A refresh after the end starts a new session.
func TestHLSCrossProxy_ViewerMovesToAnotherProxy(t *testing.T) {
	const ttl = time.Second
	p := newCrossProxies(t, "s-0.ts", ttl.String())
	location, spbhid := p.start(t, 0, "s")

	p.want(t, 0, location, http.StatusOK)

	// Proxy 1 sees nothing for longer than the TTL, while proxy 2 serves the
	// viewer.
	deadline := time.Now().Add(2 * ttl)
	for time.Now().Before(deadline) {
		p.want(t, 1, location, http.StatusOK)
		p.want(t, 1, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)
		time.Sleep(ttl / 4)
		for _, srv := range p.srvs {
			srv.expireHLSSessions(time.Now())
		}
	}
	p.h.none(t)

	time.Sleep(ttl + ttl/2)
	for _, srv := range p.srvs {
		srv.expireHLSSessions(time.Now())
	}

	p.h.next(t, "on_stop", map[string]any{"type": "hls-play", "stream": "s", "param": "?token=abc"})
	p.h.none(t)

	for i := 0; i < 2; i++ {
		p.want(t, i, "/live/s-0.ts?spbhid="+spbhid, http.StatusNotFound)
	}

	p.want(t, 1, location, http.StatusFound)
	p.h.next(t, "on_play", nil)
}

// When proxy 1, which started a session, stops, it ends the session with
// on_stop, and proxy 2 no longer serves it: a refresh starts a new session.
func TestHLSCrossProxy_StartingProxyStops(t *testing.T) {
	p := newCrossProxies(t, "s-0.ts", "")
	location, spbhid := p.start(t, 0, "s")

	p.want(t, 1, location, http.StatusOK)
	p.want(t, 1, "/live/s-0.ts?spbhid="+spbhid, http.StatusOK)

	p.srvs[0].expireHLSSessions(time.Time{})
	p.h.next(t, "on_stop", map[string]any{"stream": "s"})

	p.want(t, 1, location, http.StatusFound)
	p.h.next(t, "on_play", nil)
	p.h.none(t)
}

// A memory load balancer that holds an HLS session of each spbhid.
func newHLSStore(t *testing.T, spbhids ...string) lb.OriginLoadBalancer {
	t.Helper()
	store := lb.NewMemoryLoadBalancer(&envfakes.FakeProxyEnvironment{})
	if err := store.Initialize(context.Background()); err != nil {
		t.Fatalf("initialize the load balancer: %+v", err)
	}

	for _, spbhid := range spbhids {
		if err := store.CreateHLS(context.Background(), &lb.HLSSession{SPBHID: spbhid}); err != nil {
			t.Fatalf("store HLS session %v: %+v", spbhid, err)
		}
	}
	return store
}

// Backs the HLS sessions of a fake load balancer with a memory one.
func withHLSStore(t *testing.T, lbFake *lbfakes.FakeOriginLoadBalancer, spbhids ...string) {
	t.Helper()
	store := newHLSStore(t, spbhids...)
	lbFake.CreateHLSStub = store.CreateHLS
	lbFake.UpdateHLSStub = store.UpdateHLS
	lbFake.LoadHLSStub = store.LoadHLS
	lbFake.DeleteHLSStub = store.DeleteHLS
}

// A session the load balancer lost, as when Redis restarts, ends with on_stop
// on the proxy that started it, and the next playlist request starts a new
// one.
func TestHLSCrossProxy_LoadBalancerLosesTheSession(t *testing.T) {
	for i := 0; i < 2; i++ {
		p := newCrossProxies(t, "s-0.ts", "")
		location, spbhid := p.start(t, 0, "s")
		p.want(t, 0, location, http.StatusOK)

		if err := p.shared.DeleteHLS(context.Background(), spbhid); err != nil {
			t.Fatalf("delete the session: %+v", err)
		}

		if i == 0 {
			p.want(t, 0, location, http.StatusFound)
		} else {
			p.want(t, 0, "/live/s-1.ts?spbhid="+spbhid, http.StatusNotFound)
		}

		p.h.next(t, "on_stop", map[string]any{"stream": "s"})
		if i == 0 {
			p.h.next(t, "on_play", nil)
		}
		p.h.none(t)
	}
}
