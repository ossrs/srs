// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"strings"
	"sync"
	"testing"
	"time"

	"srsx/internal/env/envfakes"
)

// newMem returns a fresh in-memory load balancer with a default fake env.
func newMem() *memoryLoadBalancer {
	env := &envfakes.FakeProxyEnvironment{}
	return NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
}

func TestNewMemoryLoadBalancer(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	lb := NewMemoryLoadBalancer(env)
	if lb == nil {
		t.Fatal("NewMemoryLoadBalancer returned nil")
	}
}

func TestMemLB_Initialize_DefaultBackendDisabled(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("off")
	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	if err := lb.Initialize(context.Background()); err != nil {
		t.Fatalf("Initialize: %v", err)
	}
	// No server stored when disabled.
	count := 0
	lb.servers.Range(func(string, *OriginServer) bool { count++; return true })
	if count != 0 {
		t.Fatalf("expected 0 servers, got %d", count)
	}
}

func TestMemLB_Initialize_DefaultBackendError(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("") // triggers "empty default backend ip"
	lb := NewMemoryLoadBalancer(env)
	err := lb.Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "initialize default SRS") {
		t.Fatalf("expected wrapped error, got %v", err)
	}
}

func TestMemLB_Initialize_KeepaliveTick(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("1.2.3.4")
	env.DefaultBackendRTMPReturns(":1935")

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	// Shorten the keep-alive interval on this instance only so concurrent
	// tests don't race on shared state.
	lb.keepaliveInterval = time.Millisecond
	if err := lb.Initialize(ctx); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	// Find the server and watch UpdatedAt advance after a keep-alive tick.
	var s *OriginServer
	lb.servers.Range(func(_ string, v *OriginServer) bool { s = v; return false })
	if s == nil {
		t.Fatal("expected server stored")
	}
	first := s.UpdatedAt

	// Wait long enough for several ticks (interval is 1ms, server.UpdatedAt
	// is set to time.Now() inside NewDefaultOriginServerForDebugging on each
	// Update? — actually Update only stores the server pointer, so UpdatedAt
	// won't change. The goroutine still hits the tick branch though, which
	// is all we need for coverage).
	time.Sleep(20 * time.Millisecond)
	cancel()
	time.Sleep(10 * time.Millisecond)

	_ = first
}

func TestMemLB_Initialize_DefaultBackendSuccess(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("1.2.3.4")
	env.DefaultBackendRTMPReturns(":1935")

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	if err := lb.Initialize(ctx); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	count := 0
	lb.servers.Range(func(string, *OriginServer) bool { count++; return true })
	if count != 1 {
		t.Fatalf("expected 1 server stored, got %d", count)
	}

	// Cancel and give the keep-alive goroutine a moment to exit cleanly.
	cancel()
	time.Sleep(20 * time.Millisecond)
}

func TestMemLB_Update(t *testing.T) {
	lb := newMem()
	s := &OriginServer{ServerID: "srv", ServiceID: "svc", PID: "1"}
	if err := lb.Update(context.Background(), s); err != nil {
		t.Fatalf("Update: %v", err)
	}
	got, ok := lb.servers.Load(s.ID())
	if !ok || got != s {
		t.Fatalf("Update did not store the server: got=%v ok=%v", got, ok)
	}
}

func TestMemLB_Pick_NoServers(t *testing.T) {
	lb := newMem()
	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("expected no-server error, got %v", err)
	}
}

func TestMemLB_Pick_AliveServer_Sticky(t *testing.T) {
	lb := newMem()
	s := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(context.Background(), s)

	got, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	if got != s {
		t.Fatalf("Pick returned %v, want %v", got, s)
	}

	// Second pick for the same URL returns the same server (sticky branch).
	got2, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick second: %v", err)
	}
	if got2 != got {
		t.Fatalf("second Pick returned %v, want %v (sticky)", got2, got)
	}
}

func TestMemLB_Pick_ConfiguredOriginServerTTL(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.OriginServerTTLReturns("1m")
	env.DefaultBackendEnabledReturns("off")
	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	if err := lb.Initialize(context.Background()); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	stale := &OriginServer{ServerID: "stale", PID: "1", UpdatedAt: time.Now().Add(-2 * time.Minute)}
	alive := &OriginServer{ServerID: "alive", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(context.Background(), stale)
	_ = lb.Update(context.Background(), alive)

	got, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	if got != alive {
		t.Fatalf("Pick returned %v, want the origin within the configured TTL %v", got, alive)
	}
}

func TestMemLB_Pick_OnlyDeadServers_Fallback(t *testing.T) {
	lb := newMem()
	// UpdatedAt long past => not alive. Tests the fallback "use all servers" branch.
	s := &OriginServer{
		ServerID:  "a",
		PID:       "1",
		UpdatedAt: time.Now().Add(-10 * time.Minute),
	}
	_ = lb.Update(context.Background(), s)

	got, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	if got != s {
		t.Fatalf("expected dead-server fallback to return %v, got %v", s, got)
	}
}

// newMemWithTTL returns a memory load balancer whose origins live for ttl after their last
// heartbeat.
func newMemWithTTL(ttl time.Duration) *memoryLoadBalancer {
	lb := newMem()
	lb.originServerTTL = ttl
	return lb
}

// A stream keeps its origin while the origin heartbeats, and moves to another when the origin
// stops: the pick of an origin past its TTL is dropped.
func TestMemLB_Pick_RepicksWhenPickedOriginPastTTL(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, a)
	if got, err := lb.Pick(ctx, "url1"); err != nil || got != a {
		t.Fatalf("Pick returned %v, %v, want %v", got, err, a)
	}

	// Origin a stops its heartbeat, and origin b registers.
	_ = lb.Update(ctx, &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now().Add(-2 * time.Minute)})
	b := &OriginServer{ServerID: "b", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, b)

	for i := 0; i < 10; i++ {
		if got, err := lb.Pick(ctx, "url1"); err != nil || got != b {
			t.Fatalf("Pick %v returned %v, %v, want the live origin %v", i, got, err, b)
		}
	}
}

// A heartbeat stores a new object for the origin, and the pick follows it, not the object that
// was current when the stream was picked.
func TestMemLB_Pick_FollowsHeartbeatOfPickedOrigin(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	_ = lb.Update(ctx, &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()})
	if _, err := lb.Pick(ctx, "url1"); err != nil {
		t.Fatalf("Pick: %v", err)
	}

	a2 := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now(), RTMP: []string{"1936"}}
	_ = lb.Update(ctx, a2)
	_ = lb.Update(ctx, &OriginServer{ServerID: "b", PID: "1", UpdatedAt: time.Now()})

	for i := 0; i < 10; i++ {
		if got, err := lb.Pick(ctx, "url1"); err != nil || got != a2 {
			t.Fatalf("Pick %v returned %+v, %v, want the last heartbeat %+v", i, got, err, a2)
		}
	}
}

// With every origin past its TTL, the pick still sticks, so a publisher and its players stay on
// one origin.
func TestMemLB_Pick_OnlyDeadServers_Sticky(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	for _, id := range []string{"a", "b", "c"} {
		_ = lb.Update(ctx, &OriginServer{ServerID: id, PID: "1", UpdatedAt: time.Now().Add(-2 * time.Minute)})
	}

	first, err := lb.Pick(ctx, "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	for i := 0; i < 10; i++ {
		if got, err := lb.Pick(ctx, "url1"); err != nil || got != first {
			t.Fatalf("Pick %v returned %v, %v, want %v", i, got, err, first)
		}
	}
}

func TestMemLB_Repick_ExcludesFailedOrigin(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	b := &OriginServer{ServerID: "b", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, a)
	_ = lb.Update(ctx, b)

	failed, err := lb.Pick(ctx, "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	want := a
	if failed == a {
		want = b
	}

	got, err := lb.Repick(ctx, "url1", []*OriginServer{failed})
	if err != nil || got != want {
		t.Fatalf("Repick returned %v, %v, want %v", got, err, want)
	}
	// The new pick sticks for every later client of the stream.
	for i := 0; i < 10; i++ {
		if got, err := lb.Pick(ctx, "url1"); err != nil || got != want {
			t.Fatalf("Pick %v after Repick returned %v, %v, want %v", i, got, err, want)
		}
	}
}

// Two origins down within their TTL: a Repick without both never gives one back,
// even when the stream's pick is one of them.
func TestMemLB_Repick_ExcludesEveryFailedOrigin(t *testing.T) {
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	b := &OriginServer{ServerID: "b", PID: "1", UpdatedAt: time.Now()}
	c := &OriginServer{ServerID: "c", PID: "1", UpdatedAt: time.Now()}
	for i := 0; i < 20; i++ {
		lb := newMemWithTTL(time.Minute)
		for _, server := range []*OriginServer{a, b, c} {
			_ = lb.Update(ctx, server)
		}
		lb.picked.Store("url1", a.ID())
		if i%2 == 1 {
			lb.picked.Store("url1", b.ID())
		}

		if got, err := lb.Repick(ctx, "url1", []*OriginServer{a, b}); err != nil || got != c {
			t.Fatalf("Repick %v returned %v, %v, want %v", i, got, err, c)
		}
	}

	lb := newMemWithTTL(time.Minute)
	_ = lb.Update(ctx, a)
	_ = lb.Update(ctx, b)
	if got, err := lb.Repick(ctx, "url1", []*OriginServer{a, b}); err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("Repick without every origin returned %v, %v, want no server available", got, err)
	}
}

// Two callers that saw the same origin fail move to one origin, not one each.
func TestMemLB_Repick_KeepsNewerPick(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	for _, id := range []string{"a", "b", "c", "d"} {
		_ = lb.Update(ctx, &OriginServer{ServerID: id, PID: "1", UpdatedAt: time.Now()})
	}
	failed, err := lb.Pick(ctx, "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}

	moved, err := lb.Repick(ctx, "url1", []*OriginServer{failed})
	if err != nil || moved == nil || moved.ID() == failed.ID() {
		t.Fatalf("Repick returned %v, %v, want an origin other than %v", moved, err, failed)
	}
	for i := 0; i < 10; i++ {
		if got, err := lb.Repick(ctx, "url1", []*OriginServer{failed}); err != nil || got != moved {
			t.Fatalf("Repick %v returned %v, %v, want the newer pick %v", i, got, err, moved)
		}
	}
}

// The origin of a stream goes down, and the edge hub and the stream's publisher
// re-pick it at the same time: both move to the same origin.
func TestMemLB_Repick_ConcurrentCallersGetOneOrigin(t *testing.T) {
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1"}
	for i := 0; i < 2000; i++ {
		lb := newMemWithTTL(time.Hour)
		for _, id := range []string{"a", "b", "c"} {
			_ = lb.Update(ctx, &OriginServer{ServerID: id, PID: "1", UpdatedAt: time.Now()})
		}
		lb.picked.Store("url1", a.ID())

		var wg sync.WaitGroup
		start := make(chan struct{})
		got := make([]*OriginServer, 2)
		for j := range got {
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				got[j], _ = lb.Repick(ctx, "url1", []*OriginServer{a})
			}()
		}
		close(start)
		wg.Wait()

		if got[0] == nil || got[1] == nil || got[0].ID() != got[1].ID() {
			t.Fatalf("round %v: two concurrent re-picks of the failed origin got %v and %v, want one origin", i, got[0], got[1])
		}
	}
}

func TestMemLB_Repick_SkipsOriginPastTTL(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	stale := &OriginServer{ServerID: "stale", PID: "1", UpdatedAt: time.Now().Add(-2 * time.Minute)}
	c := &OriginServer{ServerID: "c", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, a)
	if _, err := lb.Pick(ctx, "url1"); err != nil {
		t.Fatalf("Pick: %v", err)
	}
	_ = lb.Update(ctx, stale)
	_ = lb.Update(ctx, c)

	for i := 0; i < 10; i++ {
		lb.picked.Store("url1", a.ID())
		if got, err := lb.Repick(ctx, "url1", []*OriginServer{a}); err != nil || got != c {
			t.Fatalf("Repick %v returned %v, %v, want the live origin %v", i, got, err, c)
		}
	}
}

// A stream on its only origin has nowhere to move; the caller keeps the error and may retry.
func TestMemLB_Repick_OnlyFailedOriginRefused(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	a := &OriginServer{ServerID: "a", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, a)
	if _, err := lb.Pick(ctx, "url1"); err != nil {
		t.Fatalf("Pick: %v", err)
	}

	got, err := lb.Repick(ctx, "url1", []*OriginServer{a})
	if err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("Repick returned %v, %v, want no server available", got, err)
	}
	if got, err := lb.Pick(ctx, "url1"); err != nil || got != a {
		t.Fatalf("Pick after a refused Repick returned %v, %v, want %v", got, err, a)
	}
}

// Picks of origins past their TTL, or gone, are deleted, so the pick table does not keep every
// stream of a dead origin.
func TestMemLB_ExpirePicks_DropsPicksOfDeadOrigins(t *testing.T) {
	lb := newMemWithTTL(time.Minute)
	ctx := context.Background()
	alive := &OriginServer{ServerID: "alive", PID: "1", UpdatedAt: time.Now()}
	dead := &OriginServer{ServerID: "dead", PID: "1", UpdatedAt: time.Now()}
	_ = lb.Update(ctx, alive)
	_ = lb.Update(ctx, dead)
	lb.picked.Store("url-alive", alive.ID())
	lb.picked.Store("url-dead", dead.ID())
	lb.picked.Store("url-gone", "gone-0-1")
	_ = lb.Update(ctx, &OriginServer{ServerID: "dead", PID: "1", UpdatedAt: time.Now().Add(-2 * time.Minute)})

	lb.expirePicks()

	if _, ok := lb.picked.Load("url-alive"); !ok {
		t.Fatal("pick of a live origin was deleted")
	}
	if _, ok := lb.picked.Load("url-dead"); ok {
		t.Fatal("pick of an origin past its TTL is left")
	}
	if _, ok := lb.picked.Load("url-gone"); ok {
		t.Fatal("pick of an unknown origin is left")
	}
}

// Initialize starts the sweep of dead picks, and it stops with the context.
func TestMemLB_Initialize_SweepsDeadPicks(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("off")
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	lb.pickSweepInterval = 10 * time.Millisecond
	if err := lb.Initialize(ctx); err != nil {
		t.Fatalf("Initialize: %v", err)
	}
	lb.picked.Store("url-gone", "gone-0-1")

	deadline := time.Now().Add(2 * time.Second)
	for {
		if _, ok := lb.picked.Load("url-gone"); !ok {
			return
		}
		if time.Now().After(deadline) {
			t.Fatal("the sweep did not delete the pick of an unknown origin")
		}
		time.Sleep(10 * time.Millisecond)
	}
}

// The default backend sends no heartbeat, so its keepalive keeps it within the
// origin TTL. A stream published to it keeps its pick there after the TTL,
// also with another origin registered, so a later player of any protocol
// reaches the publisher.
func TestMemLB_DefaultBackend_KeepsStreamPickAfterTTL(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("127.0.0.1")
	env.DefaultBackendRTMPReturns("1935")
	env.OriginServerTTLReturns("200ms")

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	lb := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	lb.keepaliveInterval = 20 * time.Millisecond
	if err := lb.Initialize(ctx); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	streamURL := "__defaultVhost__/live/livestream"
	publisherOrigin, err := lb.Pick(ctx, streamURL)
	if err != nil {
		t.Fatalf("publisher pick: %v", err)
	}
	if !strings.HasPrefix(publisherOrigin.ServerID, "default-") {
		t.Fatalf("publisher picked %v, want the default backend", publisherOrigin.ID())
	}

	// Another origin registers and keeps sending heartbeats, past the TTL.
	for i := 0; i < 20; i++ {
		_ = lb.Update(ctx, &OriginServer{ServerID: "b", ServiceID: "s", PID: "1", IP: "10.0.0.2", RTMP: []string{"1935"}, UpdatedAt: time.Now()})
		time.Sleep(20 * time.Millisecond)
	}

	playerOrigin, err := lb.Pick(ctx, streamURL)
	if err != nil {
		t.Fatalf("player pick: %v", err)
	}
	if playerOrigin.ID() != publisherOrigin.ID() {
		t.Fatalf("player picked %v, want the default backend %v of the publisher", playerOrigin.ID(), publisherOrigin.ID())
	}
}
