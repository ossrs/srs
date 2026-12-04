// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"

	"srsx/internal/env/envfakes"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
)

// A memory load balancer that holds WebRTC sessions for ttl.
func newRTCStore(ttl time.Duration) lb.OriginLoadBalancer {
	environment := &envfakes.FakeProxyEnvironment{}
	environment.RTCSessionTTLReturns(ttl.String())
	store := lb.NewMemoryLoadBalancer(environment)
	if err := store.Initialize(context.Background()); err != nil {
		panic(err)
	}
	return store
}

// Backs the WebRTC sessions of a fake load balancer with store. A load decodes
// its own copy of the session, as from Redis, so no two proxies share a client.
func useRTCStore(lbFake *lbfakes.FakeOriginLoadBalancer, store lb.OriginLoadBalancer) {
	lbFake.CreateRTCStub = store.CreateRTC
	lbFake.UpdateRTCStub = store.UpdateRTC
	lbFake.LoadRTCStub = func(ctx context.Context, ufrag string) (*lb.RTCSession, error) {
		session, err := store.LoadRTC(ctx, ufrag)
		if err != nil || session == nil {
			return session, err
		}

		b, err := json.Marshal(session)
		if err != nil {
			return nil, err
		}

		var loaded lb.RTCSession
		return &loaded, json.Unmarshal(b, &loaded)
	}
	lbFake.DeleteRTCStub = store.DeleteRTC
}

// Backs the WebRTC sessions of a fake load balancer with a memory one.
func withRTCStore(lbFake *lbfakes.FakeOriginLoadBalancer) {
	useRTCStore(lbFake, newRTCStore(lb.DefaultRTCSessionTTL))
}

// Two proxies that share one load balancer, as proxies that share Redis do,
// and one origin: a UDP load balancer may send a client's media to the other
// proxy than its WHIP or WHEP request, and an L7 one its DELETE.
type crossRTCProxies struct {
	h       *proxyTestHooks
	ttl     time.Duration
	proxies [2]*rtcSessionFixture
}

func newCrossRTCProxies(t *testing.T, ttl time.Duration) *crossRTCProxies {
	t.Helper()
	v := &crossRTCProxies{h: newProxyTestHooks(t, `{"code":0}`), ttl: ttl}
	store := newRTCStore(ttl)
	for i := range v.proxies {
		f := newRTCSessionFixture(t)
		useRTCStore(f.lb, store)
		f.server.hooks = v.h.hooks()
		f.server.sessionTTL = ttl
		v.proxies[i] = f
	}

	v.proxies[1].server.backendURL = v.proxies[0].server.backendURL
	return v
}

// Negotiates a session through proxy i by WHIP, or WHEP for a player, with its
// start hook. Returns its ICE username and the Location to DELETE.
func (v *crossRTCProxies) start(t *testing.T, i int, whip bool) (string, string) {
	t.Helper()
	path, action := "whep", "on_play"
	if whip {
		path, action = "whip", "on_publish"
	}

	req := httptest.NewRequest(http.MethodPost, "http://proxy/rtc/v1/"+path+"/?app=live&stream=demo&token=abc", strings.NewReader(sampleSDPOffer))
	rec := httptest.NewRecorder()
	handle := v.proxies[i].server.HandleApiForWHEP
	if whip {
		handle = v.proxies[i].server.HandleApiForWHIP
	}
	if err := handle(context.Background(), rec, req); err != nil {
		t.Fatalf("proxy %v %v: %+v", i+1, path, err)
	}

	v.h.next(t, action, map[string]any{"stream": "demo", "param": "?app=live&stream=demo&token=abc"})

	location := rec.Header().Get("Location")
	u, err := url.Parse(location)
	if err != nil {
		t.Fatalf("parse Location %q: %v", location, err)
	}
	return u.Query().Get("session"), location
}

// Runs the idle check of both proxies at now.
func (v *crossRTCProxies) expire(now time.Time) {
	for _, f := range v.proxies {
		f.server.expireIdleConnections(now)
	}
}

func (v *crossRTCProxies) held(i int, ufrag string) bool {
	_, ok := v.proxies[i].server.usernames.Load(ufrag)
	return ok
}

// A publisher signals through proxy 1 and sends its media to proxy 2, which
// forwards it to the origin, with no hook of its own. Its DELETE through
// proxy 1 ends it with one on_unpublish, and proxy 2 drops its copy, with
// none.
func TestRTCCrossProxy_MediaOnAnotherProxy(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	ufrag, location := p.start(t, 0, true)

	backend := p.proxies[1].connect(t, ufrag, clientAddr(5001))
	p.proxies[1].send(t, clientAddr(5001), fakeRTPPacket())
	receive(t, backend, "RTP through proxy 2")
	p.h.none(t)

	if _, err := p.proxies[0].delete(t, location); err != nil {
		t.Fatalf("DELETE: %v", err)
	}
	p.h.next(t, "on_unpublish", map[string]any{"type": "rtc-publish", "stream": "demo", "param": "?app=live&stream=demo&token=abc"})

	waitClockPast(t, p.proxies[1].lastPacketOf(t, ufrag))
	p.proxies[1].send(t, clientAddr(5001), fakeRTPPacket())
	p.expire(time.Now())
	if p.held(1, ufrag) {
		t.Fatal("proxy 2 still serves a session that proxy 1 ended")
	}
	p.h.none(t)
}

// A publisher's DELETE reaches proxy 2, which neither answered its WHIP nor
// got its media: it ends the session with on_unpublish at once. Proxy 1 drops
// its copy with no other hook.
func TestRTCCrossProxy_DeleteOnAnotherProxy(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	ufrag, location := p.start(t, 0, true)
	p.proxies[0].connect(t, ufrag, clientAddr(5001))

	rec, err := p.proxies[1].delete(t, location)
	if err != nil || rec.Code != http.StatusOK {
		t.Fatalf("DELETE through proxy 2: %v %v", rec.Code, err)
	}
	p.h.next(t, "on_unpublish", map[string]any{"type": "rtc-publish", "stream": "demo"})

	waitClockPast(t, p.proxies[0].lastPacketOf(t, ufrag))
	p.proxies[0].send(t, clientAddr(5001), fakeRTPPacket())
	p.expire(time.Now())
	if p.held(0, ufrag) {
		t.Fatal("proxy 1 still serves a session that proxy 2 ended")
	}
	p.h.none(t)
}

// A DELETE through either proxy must carry the session's token.
func TestRTCCrossProxy_DeleteNeedsTheToken(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	ufrag, location := p.start(t, 0, true)
	p.proxies[0].connect(t, ufrag, clientAddr(5001))

	forged := strings.Replace(location, "token=", "token=forged", 1)
	for i := range p.proxies {
		if _, err := p.proxies[i].delete(t, forged); err != nil {
			t.Fatalf("DELETE through proxy %v: %v", i+1, err)
		}
	}
	p.h.none(t)
	if !p.held(0, ufrag) {
		t.Fatal("a DELETE with a wrong token ended the session")
	}
}

// A player signals through proxy 1 and sends to proxy 2 for longer than the
// TTL: proxy 1, which gets none of its packets, keeps the session while proxy
// 2 does. Once the player leaves without a DELETE, one of them sends one
// on_stop after the TTL.
func TestRTCCrossProxy_IdleOnTheSignalingProxy(t *testing.T) {
	const ttl = time.Second
	p := newCrossRTCProxies(t, ttl)
	ufrag, _ := p.start(t, 0, false)
	p.proxies[1].connect(t, ufrag, clientAddr(5001))

	deadline := time.Now().Add(2 * ttl)
	for time.Now().Before(deadline) {
		p.proxies[1].send(t, clientAddr(5001), newStunBindingRequest(ufrag))
		time.Sleep(ttl / 4)
		p.expire(time.Now())
	}
	p.h.none(t)
	if !p.held(0, ufrag) || !p.held(1, ufrag) {
		t.Fatal("a proxy ended a session whose client still sends")
	}

	time.Sleep(ttl + ttl/2)
	p.expire(time.Now())
	p.h.next(t, "on_stop", map[string]any{"type": "rtc-play", "stream": "demo", "param": "?app=live&stream=demo&token=abc"})
	p.expire(time.Now().Add(ttl))
	p.h.none(t)
	if p.held(0, ufrag) || p.held(1, ufrag) {
		t.Fatal("a proxy still serves a session whose client left")
	}
}

// A STUN binding request of a session that no proxy answered is dropped on
// either proxy.
func TestRTCCrossProxy_UnknownSession(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	for i := range p.proxies {
		err := p.proxies[i].server.handleClientUDP(context.Background(), clientAddr(5001), newStunBindingRequest("unknown:ufrag"))
		if err == nil || !strings.Contains(err.Error(), "no WebRTC session") {
			t.Fatalf("proxy %v: err=%v, want no session", i+1, err)
		}
		if p.held(i, "unknown:ufrag") {
			t.Fatalf("proxy %v holds an unknown session", i+1)
		}
	}
	p.h.none(t)
}

// When proxy 1, which answered a publisher, stops, it ends the session with
// on_unpublish, and proxy 2, which gets its media, drops its copy with none.
func TestRTCCrossProxy_SignalingProxyStops(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	ufrag, _ := p.start(t, 0, true)
	p.proxies[1].connect(t, ufrag, clientAddr(5001))

	p.proxies[0].server.Close()
	p.h.next(t, "on_unpublish", map[string]any{"stream": "demo"})

	waitClockPast(t, p.proxies[1].lastPacketOf(t, ufrag))
	p.proxies[1].send(t, clientAddr(5001), fakeRTPPacket())
	p.proxies[1].server.expireIdleConnections(time.Now())
	if p.held(1, ufrag) {
		t.Fatal("proxy 2 still serves a session that proxy 1 ended")
	}
	p.h.none(t)
}

// A session the load balancer lost, as when Redis restarts, ends on the proxy
// that gets its packets, with one on_unpublish, and on the other with none.
func TestRTCCrossProxy_LoadBalancerLosesTheSession(t *testing.T) {
	p := newCrossRTCProxies(t, time.Second)
	ufrag, _ := p.start(t, 0, true)
	p.proxies[1].connect(t, ufrag, clientAddr(5001))

	store := newRTCStore(p.ttl)
	for _, f := range p.proxies {
		useRTCStore(f.lb, store)
	}

	waitClockPast(t, p.proxies[1].lastPacketOf(t, ufrag))
	p.proxies[1].send(t, clientAddr(5001), fakeRTPPacket())
	p.expire(time.Now())
	p.h.next(t, "on_unpublish", map[string]any{"stream": "demo"})

	p.expire(time.Now().Add(p.ttl))
	if p.held(0, ufrag) || p.held(1, ufrag) {
		t.Fatal("a proxy still serves a session the load balancer lost")
	}
	p.h.none(t)
}
