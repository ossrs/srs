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
	"srsx/internal/redisclient/redisclientfakes"
)

func testHLSSession(spbhid string) *HLSSession {
	return &HLSSession{
		SPBHID: spbhid, StreamURL: "__defaultVhost__/live/s", FullURL: "http://example.com/live/s.m3u8",
		Segments: []string{"/live/s-1.ts"}, LastSegments: []string{"/live/s-0.ts"},
		UpdatedAt: time.Unix(1700000000, 0).UTC(),
	}
}

func newMemWithHLSTTL(t *testing.T, ttl string) *memoryLoadBalancer {
	t.Helper()
	env := &envfakes.FakeProxyEnvironment{}
	env.HLSSessionTTLReturns(ttl)
	v := NewMemoryLoadBalancer(env).(*memoryLoadBalancer)
	if err := v.Initialize(context.Background()); err != nil {
		t.Fatalf("initialize: %+v", err)
	}
	return v
}

// A session lives from its create to its delete: a second create of its spbhid
// fails, and an update of a session that is not stored reports that.
func TestMemoryLB_HLSSessionLifecycle(t *testing.T) {
	ctx := context.Background()
	v := newMemWithHLSTTL(t, "")

	if err := v.UpdateHLS(ctx, testHLSSession("a")); !errors.Is(err, ErrNoHLSSession) {
		t.Fatalf("update before create: %v, want ErrNoHLSSession", err)
	}
	if got, err := v.LoadHLS(ctx, "a"); err != nil || got != nil {
		t.Fatalf("load before create: %v, %v, want none", got, err)
	}

	if err := v.CreateHLS(ctx, testHLSSession("a")); err != nil {
		t.Fatalf("create: %+v", err)
	}
	if err := v.CreateHLS(ctx, testHLSSession("a")); err == nil {
		t.Fatal("a second create of the spbhid passed")
	}

	updated := testHLSSession("a")
	updated.Segments = []string{"/live/s-2.ts"}
	if err := v.UpdateHLS(ctx, updated); err != nil {
		t.Fatalf("update: %+v", err)
	}
	if got, err := v.LoadHLS(ctx, "a"); err != nil || !reflect.DeepEqual(got, updated) {
		t.Fatalf("load: %+v, %v, want %+v", got, err, updated)
	}

	if err := v.DeleteHLS(ctx, "a"); err != nil {
		t.Fatalf("delete: %+v", err)
	}
	if got, _ := v.LoadHLS(ctx, "a"); got != nil {
		t.Fatalf("load after delete: %+v", got)
	}
	if err := v.UpdateHLS(ctx, updated); !errors.Is(err, ErrNoHLSSession) {
		t.Fatalf("update after delete: %v, want ErrNoHLSSession", err)
	}
}

// A session not updated for twice the TTL is gone, as its Redis key expires.
func TestMemoryLB_HLSSessionExpires(t *testing.T) {
	ctx := context.Background()
	v := newMemWithHLSTTL(t, "20ms")
	if err := v.CreateHLS(ctx, testHLSSession("a")); err != nil {
		t.Fatalf("create: %+v", err)
	}

	time.Sleep(25 * time.Millisecond)
	if got, _ := v.LoadHLS(ctx, "a"); got == nil {
		t.Fatal("gone after one TTL, want it kept for two")
	}

	time.Sleep(30 * time.Millisecond)
	if got, _ := v.LoadHLS(ctx, "a"); got != nil {
		t.Fatalf("kept after twice the TTL: %+v", got)
	}

	if err := v.CreateHLS(ctx, testHLSSession("a")); err != nil {
		t.Fatalf("create after it expired: %+v", err)
	}
}

func TestMemoryLB_HLSSessionTTLInvalid(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.HLSSessionTTLReturns("-1s")
	if err := NewMemoryLoadBalancer(env).Initialize(context.Background()); err == nil {
		t.Fatal("initialize with a negative PROXY_HLS_SESSION_TTL passed")
	}
}

func boolCmd(v bool, err error) *redis.BoolCmd {
	c := redis.NewBoolCmd(context.Background())
	c.SetVal(v)
	c.SetErr(err)
	return c
}

func intCmd(err error) *redis.IntCmd {
	c := redis.NewIntCmd(context.Background())
	c.SetErr(err)
	return c
}

// Redis stores a session as JSON under its spbhid, for twice the TTL: SETNX to
// create it, SETXX to update it, so an ended session is not stored again.
func TestRedisLB_HLSSession(t *testing.T) {
	ctx := context.Background()
	env := &envfakes.FakeProxyEnvironment{}
	env.RedisKeyPrefixReturns("p")
	rdb := &redisclientfakes.FakeRedisClient{}
	v := NewRedisLoadBalancer(env).(*redisLoadBalancer)
	v.rdb, v.hlsSessionTTL = rdb, 10*time.Second
	session := testHLSSession("a")

	rdb.SetNXReturns(boolCmd(true, nil))
	if err := v.CreateHLS(ctx, session); err != nil {
		t.Fatalf("create: %+v", err)
	}
	_, key, value, expiration := rdb.SetNXArgsForCall(0)
	if key != "p:srs-proxy-hls:a" || expiration != 20*time.Second {
		t.Fatalf("SETNX %v for %v, want p:srs-proxy-hls:a for 20s", key, expiration)
	}
	var stored HLSSession
	if err := json.Unmarshal(value.([]byte), &stored); err != nil || !reflect.DeepEqual(&stored, session) {
		t.Fatalf("stored %s, %v, want %+v", value, err, session)
	}

	rdb.SetNXReturns(boolCmd(false, nil))
	if err := v.CreateHLS(ctx, session); err == nil {
		t.Fatal("create of a taken spbhid passed")
	}

	rdb.SetXXReturns(boolCmd(true, nil))
	if err := v.UpdateHLS(ctx, session); err != nil {
		t.Fatalf("update: %+v", err)
	}
	if _, key, _, expiration := rdb.SetXXArgsForCall(0); key != "p:srs-proxy-hls:a" || expiration != 20*time.Second {
		t.Fatalf("SETXX %v for %v", key, expiration)
	}

	rdb.SetXXReturns(boolCmd(false, nil))
	if err := v.UpdateHLS(ctx, session); !errors.Is(err, ErrNoHLSSession) {
		t.Fatalf("update of an ended session: %v, want ErrNoHLSSession", err)
	}

	rdb.SetXXReturns(boolCmd(false, errors.New("down")))
	if err := v.UpdateHLS(ctx, session); err == nil || errors.Is(err, ErrNoHLSSession) {
		t.Fatalf("update with Redis down: %v, want its error", err)
	}

	rdb.GetReturns(stringOK(value.([]byte)))
	if got, err := v.LoadHLS(ctx, "a"); err != nil || !reflect.DeepEqual(got, session) {
		t.Fatalf("load: %+v, %v", got, err)
	}

	rdb.GetReturns(stringErr(redis.Nil))
	if got, err := v.LoadHLS(ctx, "a"); err != nil || got != nil {
		t.Fatalf("load of none: %+v, %v, want none", got, err)
	}

	rdb.GetReturns(stringErr(errors.New("down")))
	if _, err := v.LoadHLS(ctx, "a"); err == nil {
		t.Fatal("load with Redis down passed")
	}

	rdb.GetReturns(stringOK([]byte("{")))
	if _, err := v.LoadHLS(ctx, "a"); err == nil {
		t.Fatal("load of bad JSON passed")
	}

	rdb.DelReturns(intCmd(nil))
	if err := v.DeleteHLS(ctx, "a"); err != nil {
		t.Fatalf("delete: %+v", err)
	}
	if _, keys := rdb.DelArgsForCall(0); !reflect.DeepEqual(keys, []string{"p:srs-proxy-hls:a"}) {
		t.Fatalf("DEL %v", keys)
	}

	rdb.DelReturns(intCmd(errors.New("down")))
	if err := v.DeleteHLS(ctx, "a"); err == nil {
		t.Fatal("delete with Redis down passed")
	}
}
