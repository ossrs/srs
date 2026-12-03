// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"encoding/json"
	"errors"
	"reflect"
	"testing"
	"time"

	"github.com/go-redis/redis/v8"

	"srsx/internal/env/envfakes"
	"srsx/internal/hooks"
	"srsx/internal/redisclient/redisclientfakes"
)

func testRTCSession(ufrag string) *RTCSession {
	return &RTCSession{
		Ufrag: ufrag, StreamURL: "__defaultVhost__/live/s", DeleteToken: "t1",
		Client: &hooks.Client{
			ID: "c1", IP: "1.2.3.4", Type: "rtc-publish", Vhost: "__defaultVhost__",
			App: "live", Stream: "s", TcUrl: "webrtc://example.com/live", Param: "?token=abc",
		},
		UpdatedAt: time.Unix(1700000000, 0).UTC(),
	}
}

func newMemWithRTCTTL(t *testing.T, ttl string) *memoryLoadBalancer {
	t.Helper()
	env := &envfakes.FakeProxyEnvironment{}
	env.RTCSessionTTLReturns(ttl)
	v := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	if err := v.Initialize(context.Background()); err != nil {
		t.Fatalf("initialize: %+v", err)
	}
	return v
}

// A session lives from its create to its end: a second create of its ufrag
// fails, and an update of a session that is not stored reports that. The
// first proxy that ends it, and only the first, sends the end hook.
func TestMemoryLB_RTCSessionLifecycle(t *testing.T) {
	ctx := context.Background()
	v := newMemWithRTCTTL(t, "")

	if err := v.UpdateRTC(ctx, testRTCSession("a:b")); !errors.Is(err, ErrNoRTCSession) {
		t.Fatalf("update before create: %v, want ErrNoRTCSession", err)
	}
	if got, err := v.LoadRTC(ctx, "a:b"); err != nil || got != nil {
		t.Fatalf("load before create: %v, %v, want none", got, err)
	}

	if err := v.CreateRTC(ctx, testRTCSession("a:b")); err != nil {
		t.Fatalf("create: %+v", err)
	}
	if err := v.CreateRTC(ctx, testRTCSession("a:b")); err == nil {
		t.Fatal("a second create of the ufrag passed")
	}

	updated := testRTCSession("a:b")
	updated.UpdatedAt = updated.UpdatedAt.Add(time.Second)
	if err := v.UpdateRTC(ctx, updated); err != nil {
		t.Fatalf("update: %+v", err)
	}
	if got, err := v.LoadRTC(ctx, "a:b"); err != nil || !reflect.DeepEqual(got, updated) {
		t.Fatalf("load: %+v, %v, want %+v", got, err, updated)
	}

	if first, err := v.DeleteRTC(ctx, "a:b"); err != nil || !first {
		t.Fatalf("first end: %v, %v, want first", first, err)
	}
	if first, err := v.DeleteRTC(ctx, "a:b"); err != nil || first {
		t.Fatalf("second end: %v, %v, want not first", first, err)
	}
	if got, _ := v.LoadRTC(ctx, "a:b"); got != nil {
		t.Fatalf("load after end: %+v", got)
	}
	if err := v.UpdateRTC(ctx, updated); !errors.Is(err, ErrNoRTCSession) {
		t.Fatalf("update after end: %v, want ErrNoRTCSession", err)
	}
}

// A session the load balancer lost still ends once: the first proxy that
// ends it is the first.
func TestMemoryLB_RTCSessionLostEndsOnce(t *testing.T) {
	ctx := context.Background()
	v := newMemWithRTCTTL(t, "")
	if first, err := v.DeleteRTC(ctx, "lost:b"); err != nil || !first {
		t.Fatalf("first end: %v, %v, want first", first, err)
	}
	if first, err := v.DeleteRTC(ctx, "lost:b"); err != nil || first {
		t.Fatalf("second end: %v, %v, want not first", first, err)
	}
}

// A loaded session shares nothing with the stored one, as one from Redis.
func TestMemoryLB_RTCSessionIsACopy(t *testing.T) {
	ctx := context.Background()
	v := newMemWithRTCTTL(t, "")
	session := testRTCSession("a:b")
	if err := v.CreateRTC(ctx, session); err != nil {
		t.Fatalf("create: %+v", err)
	}
	session.Client.Param = "?changed"

	got, err := v.LoadRTC(ctx, "a:b")
	if err != nil || got.Client == session.Client || got.Client.Param != "?token=abc" {
		t.Fatalf("load: %+v, %v, want a copy of the stored client", got, err)
	}
}

// A session not updated for twice the TTL is gone, as its Redis key expires,
// and so is the mark of an ended one.
func TestMemoryLB_RTCSessionExpires(t *testing.T) {
	ctx := context.Background()
	v := newMemWithRTCTTL(t, "20ms")
	if err := v.CreateRTC(ctx, testRTCSession("a:b")); err != nil {
		t.Fatalf("create: %+v", err)
	}
	if first, _ := v.DeleteRTC(ctx, "c:d"); !first {
		t.Fatal("first end of c:d is not first")
	}
	time.Sleep(25 * time.Millisecond)
	if got, _ := v.LoadRTC(ctx, "a:b"); got == nil {
		t.Fatal("gone after one TTL, want it kept for two")
	}
	if first, _ := v.DeleteRTC(ctx, "c:d"); first {
		t.Fatal("the mark of c:d is gone after one TTL, want it kept for two")
	}
	time.Sleep(30 * time.Millisecond)
	if got, _ := v.LoadRTC(ctx, "a:b"); got != nil {
		t.Fatalf("kept after twice the TTL: %+v", got)
	}
	if err := v.CreateRTC(ctx, testRTCSession("a:b")); err != nil {
		t.Fatalf("create after it expired: %+v", err)
	}
}

func TestMemoryLB_RTCSessionTTLInvalid(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.RTCSessionTTLReturns("-1s")
	if err := NewMemoryLoadBalancer(env).Initialize(context.Background()); err == nil {
		t.Fatal("initialize with a negative PROXY_RTC_SESSION_TTL passed")
	}
}

func intResult(v int64, err error) *redis.IntCmd {
	c := redis.NewIntCmd(context.Background())
	c.SetVal(v)
	c.SetErr(err)
	return c
}

// Redis stores a session as JSON under its ufrag, for twice the TTL: SETNX to
// create it, SETXX to update it, so an ended session is not stored again. An
// end deletes it, and the SETNX of its mark tells the first.
func TestRedisLB_RTCSession(t *testing.T) {
	ctx := context.Background()
	env := &envfakes.FakeProxyEnvironment{}
	env.RedisKeyPrefixReturns("p")
	rdb := &redisclientfakes.FakeRedisClient{}
	v := NewRedisLoadBalancer(env).(*redisLoadBalancer)
	v.rdb, v.rtcSessionTTL = rdb, 10*time.Second
	session := testRTCSession("a:b")

	rdb.SetNXReturns(boolCmd(true, nil))
	if err := v.CreateRTC(ctx, session); err != nil {
		t.Fatalf("create: %+v", err)
	}
	_, key, value, expiration := rdb.SetNXArgsForCall(0)
	if key != "p:srs-proxy-ufrag:a:b" || expiration != 20*time.Second {
		t.Fatalf("SETNX %v for %v, want p:srs-proxy-ufrag:a:b for 20s", key, expiration)
	}
	var stored RTCSession
	if err := json.Unmarshal(value.([]byte), &stored); err != nil || !reflect.DeepEqual(&stored, session) {
		t.Fatalf("stored %s, %v, want %+v", value, err, session)
	}

	rdb.SetNXReturns(boolCmd(false, nil))
	if err := v.CreateRTC(ctx, session); err == nil {
		t.Fatal("create of a taken ufrag passed")
	}
	rdb.SetNXReturns(boolCmd(false, errors.New("down")))
	if err := v.CreateRTC(ctx, session); err == nil {
		t.Fatal("create with Redis down passed")
	}

	rdb.SetXXReturns(boolCmd(true, nil))
	if err := v.UpdateRTC(ctx, session); err != nil {
		t.Fatalf("update: %+v", err)
	}
	if _, key, _, expiration := rdb.SetXXArgsForCall(0); key != "p:srs-proxy-ufrag:a:b" || expiration != 20*time.Second {
		t.Fatalf("SETXX %v for %v", key, expiration)
	}
	rdb.SetXXReturns(boolCmd(false, nil))
	if err := v.UpdateRTC(ctx, session); !errors.Is(err, ErrNoRTCSession) {
		t.Fatalf("update of an ended session: %v, want ErrNoRTCSession", err)
	}
	rdb.SetXXReturns(boolCmd(false, errors.New("down")))
	if err := v.UpdateRTC(ctx, session); err == nil || errors.Is(err, ErrNoRTCSession) {
		t.Fatalf("update with Redis down: %v, want its error", err)
	}

	rdb.GetReturns(stringOK(value.([]byte)))
	if got, err := v.LoadRTC(ctx, "a:b"); err != nil || !reflect.DeepEqual(got, session) {
		t.Fatalf("load: %+v, %v", got, err)
	}
	rdb.GetReturns(stringErr(redis.Nil))
	if got, err := v.LoadRTC(ctx, "a:b"); err != nil || got != nil {
		t.Fatalf("load of none: %+v, %v, want none", got, err)
	}
	rdb.GetReturns(stringErr(errors.New("down")))
	if _, err := v.LoadRTC(ctx, "a:b"); err == nil {
		t.Fatal("load with Redis down passed")
	}
	rdb.GetReturns(stringOK([]byte("{")))
	if _, err := v.LoadRTC(ctx, "a:b"); err == nil {
		t.Fatal("load of bad JSON passed")
	}

	rdb.DelReturns(intResult(1, nil))
	rdb.SetNXReturns(boolCmd(true, nil))
	if first, err := v.DeleteRTC(ctx, "a:b"); err != nil || !first {
		t.Fatalf("first end: %v, %+v", first, err)
	}
	if _, keys := rdb.DelArgsForCall(0); !reflect.DeepEqual(keys, []string{"p:srs-proxy-ufrag:a:b"}) {
		t.Fatalf("DEL %v", keys)
	}
	n := rdb.SetNXCallCount()
	if _, key, _, expiration := rdb.SetNXArgsForCall(n - 1); key != "p:srs-proxy-ufrag-ended:a:b" || expiration != 20*time.Second {
		t.Fatalf("SETNX of the mark %v for %v", key, expiration)
	}
	rdb.SetNXReturns(boolCmd(false, nil))
	if first, err := v.DeleteRTC(ctx, "a:b"); err != nil || first {
		t.Fatalf("second end: %v, %+v, want not first", first, err)
	}
	rdb.SetNXReturns(boolCmd(false, errors.New("down")))
	if _, err := v.DeleteRTC(ctx, "a:b"); err == nil {
		t.Fatal("end with the mark failing passed")
	}
	rdb.DelReturns(intResult(0, errors.New("down")))
	if _, err := v.DeleteRTC(ctx, "a:b"); err == nil {
		t.Fatal("end with Redis down passed")
	}
}

// Other proxies find a WebRTC session in Redis for twice its TTL, so the
// proxies that look for its end can still read it.
func TestRedisLB_RTCSessionUsesRTCSessionTTL(t *testing.T) {
	for _, tt := range []struct {
		value string
		want  time.Duration
	}{
		{value: "", want: 240 * time.Second},
		{value: "10s", want: 20 * time.Second},
	} {
		fake := &redisclientfakes.FakeRedisClient{}
		fake.PingReturns(statusCmd(nil))
		fake.SetReturns(statusCmd(nil))
		fake.SetNXReturns(boolCmd(true, nil))
		env := &envfakes.FakeProxyEnvironment{}
		env.RedisDBReturns("0")
		env.RTCSessionTTLReturns(tt.value)
		lb := withFakeClient(env, fake)
		if err := lb.Initialize(context.Background()); err != nil {
			t.Fatalf("Initialize: %v", err)
		}

		if err := lb.CreateRTC(context.Background(), testRTCSession("a:b")); err != nil {
			t.Fatalf("CreateRTC: %v", err)
		}
		if _, key, _, ttl := fake.SetNXArgsForCall(0); ttl != tt.want {
			t.Fatalf("PROXY_RTC_SESSION_TTL=%q: key %v TTL = %v, want %v", tt.value, key, ttl, tt.want)
		}
	}
}
