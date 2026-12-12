// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/go-redis/redis/v8"

	"srsx/internal/env/envfakes"
	"srsx/internal/redisclient"
	"srsx/internal/redisclient/redisclientfakes"
)

// ----------------------------------------------------------------------------
// Helpers.
// ----------------------------------------------------------------------------

// statusCmd returns a *redis.StatusCmd that resolves to the given error.
func statusCmd(err error) *redis.StatusCmd {
	c := redis.NewStatusCmd(context.Background())
	if err != nil {
		c.SetErr(err)
	}
	return c
}

// stringOK returns a *redis.StringCmd that resolves to the given bytes.
func stringOK(b []byte) *redis.StringCmd {
	c := redis.NewStringCmd(context.Background())
	c.SetVal(string(b))
	return c
}

// stringErr returns a *redis.StringCmd that resolves to the given error.
func stringErr(err error) *redis.StringCmd {
	c := redis.NewStringCmd(context.Background())
	c.SetErr(err)
	return c
}

// evalCmd returns a *redis.Cmd that resolves to the given integer, or to the error.
func evalCmd(val int64, err error) *redis.Cmd {
	c := redis.NewCmd(context.Background())
	if err != nil {
		c.SetErr(err)
	} else {
		c.SetVal(val)
	}
	return c
}

// withFakeClient returns a fresh *redisLoadBalancer whose newClient factory is
// wired to return the supplied fake. Each test gets its own instance, so
// concurrent tests cannot race on shared state.
func withFakeClient(env *envfakes.FakeProxyEnvironment, client redisclient.RedisClient) *redisLoadBalancer {
	lb := NewRedisLoadBalancer(env).(*redisLoadBalancer)
	lb.newClient = func(string, string, int) redisclient.RedisClient { return client }
	return lb
}

// newRedisLB constructs a redisLoadBalancer with a fake rdb already wired in.
// Used by tests that exercise methods other than Initialize.
func newRedisLB(rdb redisclient.RedisClient) *redisLoadBalancer {
	env := &envfakes.FakeProxyEnvironment{}
	lb := NewRedisLoadBalancer(env).(*redisLoadBalancer)
	lb.rdb = rdb
	return lb
}

// ----------------------------------------------------------------------------
// Constructor & Initialize.
// ----------------------------------------------------------------------------

func TestNewRedisLoadBalancer(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	if lb := NewRedisLoadBalancer(env); lb == nil {
		t.Fatal("NewRedisLoadBalancer returned nil")
	}
}

func TestRedisLB_Initialize_BadRedisDB(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("not-a-number")
	err := NewRedisLoadBalancer(env).Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "invalid PROXY_REDIS_DB") {
		t.Fatalf("expected Atoi error, got %v", err)
	}
}

func TestRedisLB_Initialize_PingFails(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(fmt.Errorf("connection refused")))
	fake.StringReturns("Redis<fake>")

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	err := withFakeClient(env, fake).Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "unable to connect to redis") {
		t.Fatalf("expected ping error, got %v", err)
	}
}

func TestRedisLB_Initialize_DefaultBackendDisabled(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(nil))

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	// DefaultBackendEnabled defaults to "" (not "on") => no server registered.
	if err := withFakeClient(env, fake).Initialize(context.Background()); err != nil {
		t.Fatalf("Initialize: %v", err)
	}
}

func TestRedisLB_Initialize_DefaultBackendError(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(nil))

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("") // triggers NewDefaultOriginServerForDebugging error
	err := withFakeClient(env, fake).Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "initialize default SRS") {
		t.Fatalf("expected default-SRS error, got %v", err)
	}
}

func TestRedisLB_Initialize_UpdateFails(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(nil))
	fake.SetReturns(statusCmd(fmt.Errorf("set failed"))) // every Set fails

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("1.2.3.4")
	env.DefaultBackendRTMPReturns(":1935")
	err := withFakeClient(env, fake).Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "update default SRS") {
		t.Fatalf("expected update error, got %v", err)
	}
}

func TestRedisLB_Initialize_Success(t *testing.T) {
	var setCalls atomic.Int32
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(nil))
	fake.SetStub = func(ctx context.Context, key string, value interface{}, ttl time.Duration) *redis.StatusCmd {
		setCalls.Add(1)
		return statusCmd(nil)
	}
	// Every Get returns redis.Nil-style error so the server list is treated as empty.
	fake.GetReturns(stringErr(fmt.Errorf("redis: nil")))

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	env.DefaultBackendEnabledReturns("on")
	env.DefaultBackendIPReturns("1.2.3.4")
	env.DefaultBackendRTMPReturns(":1935")

	lb := withFakeClient(env, fake)
	lb.keepaliveInterval = time.Millisecond

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	if err := lb.Initialize(ctx); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	// Initial Update made 2 Set calls (server + server list). Wait long enough
	// for the keep-alive tick to issue more.
	deadline := time.Now().Add(200 * time.Millisecond)
	for time.Now().Before(deadline) && setCalls.Load() < 4 {
		time.Sleep(5 * time.Millisecond)
	}
	cancel()
	time.Sleep(10 * time.Millisecond)
	if setCalls.Load() < 4 {
		t.Fatalf("keep-alive did not tick: setCalls=%d", setCalls.Load())
	}
}

func TestRedisLB_Update_UsesConfiguredOriginServerTTL(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.PingReturns(statusCmd(nil))
	fake.SetReturns(statusCmd(nil))
	fake.GetReturns(stringErr(redis.Nil))

	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	env.OriginServerTTLReturns("45s")
	lb := withFakeClient(env, fake)
	if err := lb.Initialize(context.Background()); err != nil {
		t.Fatalf("Initialize: %v", err)
	}

	server := &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"}
	if err := lb.Update(context.Background(), server); err != nil {
		t.Fatalf("Update: %v", err)
	}
	if got := fake.SetCallCount(); got != 2 {
		t.Fatalf("Set call count = %d, want 2", got)
	}

	_, serverKey, _, serverTTL := fake.SetArgsForCall(0)
	if want := lb.redisKeyServer(server.ID()); serverKey != want {
		t.Fatalf("server key = %q, want %q", serverKey, want)
	}
	if serverTTL != 45*time.Second {
		t.Fatalf("server TTL = %v, want %v", serverTTL, 45*time.Second)
	}

	_, serversKey, _, serversTTL := fake.SetArgsForCall(1)
	if want := lb.redisKeyServers(); serversKey != want {
		t.Fatalf("server-index key = %q, want %q", serversKey, want)
	}
	if serversTTL != 0 {
		t.Fatalf("server-index TTL = %v, want no expiration", serversTTL)
	}
}

// ----------------------------------------------------------------------------
// Update.
// ----------------------------------------------------------------------------

func TestRedisLB_Update_SetServerFails(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(fmt.Errorf("boom")))
	lb := newRedisLB(fake)
	err := lb.Update(context.Background(), &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"})
	if err == nil || !strings.Contains(err.Error(), "set key=") {
		t.Fatalf("expected set-server error, got %v", err)
	}
}

func TestRedisLB_Update_FreshList(t *testing.T) {
	// No existing server list => Get for server-list key returns error.
	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(nil))
	fake.GetReturns(stringErr(fmt.Errorf("nil")))

	lb := newRedisLB(fake)
	server := &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"}
	if err := lb.Update(context.Background(), server); err != nil {
		t.Fatalf("Update: %v", err)
	}

	// Two Set calls: server + servers-list.
	if got := fake.SetCallCount(); got != 2 {
		t.Fatalf("Set call count=%d, want 2", got)
	}
	// The second Set value should be a JSON array containing the server key.
	_, _, value, _ := fake.SetArgsForCall(1)
	var keys []string
	if err := json.Unmarshal(value.([]byte), &keys); err != nil {
		t.Fatalf("server-list value not JSON: %v", err)
	}
	want := lb.redisKeyServer(server.ID())
	if len(keys) != 1 || keys[0] != want {
		t.Fatalf("server-list keys=%v, want [%q]", keys, want)
	}
}

func TestRedisLB_Update_PrunesDeadAndAppends(t *testing.T) {
	server := &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"}

	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(nil))

	// First Get: server-list, returns ["dead", "alive"].
	// Subsequent Gets: probe each key — "dead" missing, "alive" present.
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{"dead", "alive"})
			return stringOK(b)
		}
		if key == "alive" {
			return stringOK([]byte("ok"))
		}
		return stringErr(fmt.Errorf("nil"))
	}

	lb := newRedisLB(fake)
	if err := lb.Update(context.Background(), server); err != nil {
		t.Fatalf("Update: %v", err)
	}

	// Inspect the server-list Set call: should contain "alive" (kept) and the
	// new server key (appended); "dead" should be pruned.
	_, _, value, _ := fake.SetArgsForCall(1)
	var keys []string
	if err := json.Unmarshal(value.([]byte), &keys); err != nil {
		t.Fatalf("not JSON: %v", err)
	}
	wantNew := lb.redisKeyServer(server.ID())
	if len(keys) != 2 || keys[0] != "alive" || keys[1] != wantNew {
		t.Fatalf("server-list keys=%v, want [alive, %q]", keys, wantNew)
	}
}

func TestRedisLB_Update_AlreadyInList(t *testing.T) {
	server := &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"}

	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(nil))
	lb := newRedisLB(fake)
	wantKey := lb.redisKeyServer(server.ID())

	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{wantKey})
			return stringOK(b)
		}
		return stringOK([]byte("ok"))
	}

	if err := lb.Update(context.Background(), server); err != nil {
		t.Fatalf("Update: %v", err)
	}
	_, _, value, _ := fake.SetArgsForCall(1)
	var keys []string
	_ = json.Unmarshal(value.([]byte), &keys)
	if len(keys) != 1 || keys[0] != wantKey {
		t.Fatalf("expected no duplication, got %v", keys)
	}
}

func TestRedisLB_Update_BadServerListJSON(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(nil))
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			return stringOK([]byte("not-json"))
		}
		return stringErr(fmt.Errorf("nil"))
	}
	lb := newRedisLB(fake)
	err := lb.Update(context.Background(), &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"})
	if err == nil || !strings.Contains(err.Error(), "unmarshal") {
		t.Fatalf("expected unmarshal error, got %v", err)
	}
}

func TestRedisLB_Update_SetServerListFails(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	// First Set ok (server), second Set fails (server list).
	fake.SetReturnsOnCall(0, statusCmd(nil))
	fake.SetReturnsOnCall(1, statusCmd(fmt.Errorf("set list failed")))
	fake.GetReturns(stringErr(fmt.Errorf("nil")))

	lb := newRedisLB(fake)
	err := lb.Update(context.Background(), &OriginServer{ServerID: "s", ServiceID: "v", PID: "1"})
	if err == nil || !strings.Contains(err.Error(), "set list failed") {
		t.Fatalf("expected server-list set error, got %v", err)
	}
}

// ----------------------------------------------------------------------------
// Pick.
// ----------------------------------------------------------------------------

func TestRedisLB_Pick_StickyHit(t *testing.T) {
	server := &OriginServer{ServerID: "a", ServiceID: "b", PID: "1"}
	serverJSON, _ := json.Marshal(server)

	fake := &redisclientfakes.FakeRedisClient{}
	fake.SetReturns(statusCmd(nil))
	lb := newRedisLB(fake)
	streamKey := "srs-proxy-url:url1"
	serverKey := lb.redisKeyServer(server.ID())

	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		switch key {
		case streamKey:
			return stringOK([]byte(serverKey))
		case serverKey:
			return stringOK(serverJSON)
		}
		return stringErr(redis.Nil)
	}

	got, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	if got.ID() != server.ID() {
		t.Fatalf("Pick returned %v, want %v", got, server)
	}
}

func TestRedisLB_Pick_StickyBadJSON(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	lb := newRedisLB(fake)
	streamKey := "srs-proxy-url:url1"

	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		switch key {
		case streamKey:
			return stringOK([]byte("srv-key"))
		case "srv-key":
			return stringOK([]byte("not-json"))
		}
		return stringErr(redis.Nil)
	}

	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "unmarshal") {
		t.Fatalf("expected unmarshal error, got %v", err)
	}
}

func TestRedisLB_Pick_NoServersAvailable(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	// Sticky miss + server list missing.
	fake.GetReturns(stringErr(redis.Nil))
	lb := newRedisLB(fake)
	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("expected no-server error, got %v", err)
	}
}

func TestRedisLB_Pick_BadServerListJSON(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			return stringOK([]byte("not-json"))
		}
		return stringErr(redis.Nil)
	}
	lb := newRedisLB(fake)
	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "unmarshal") {
		t.Fatalf("expected unmarshal error, got %v", err)
	}
}

func TestRedisLB_Pick_AllProbesFail(t *testing.T) {
	// Server list contains one key, but probing it returns nil bytes (the
	// `len(b) > 0` guard rejects it). After 3 attempts, Pick errors out.
	fake := &redisclientfakes.FakeRedisClient{}
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{"srv-key"})
			return stringOK(b)
		}
		// "srv-key" probe returns empty bytes — falls through the available check.
		if key == "srv-key" {
			return stringOK(nil)
		}
		return stringErr(redis.Nil)
	}
	lb := newRedisLB(fake)
	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "no server available in") {
		t.Fatalf("expected exhausted-probes error, got %v", err)
	}
}

func TestRedisLB_Pick_ScanSuccess(t *testing.T) {
	server := &OriginServer{ServerID: "a", ServiceID: "b", PID: "1"}
	serverJSON, _ := json.Marshal(server)

	fake := &redisclientfakes.FakeRedisClient{}
	fake.EvalReturns(evalCmd(1, nil))
	lb := newRedisLB(fake)
	serverKey := lb.redisKeyServer(server.ID())

	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{serverKey})
			return stringOK(b)
		}
		if key == serverKey {
			return stringOK(serverJSON)
		}
		// Sticky lookup for the URL key misses.
		return stringErr(redis.Nil)
	}

	got, err := lb.Pick(context.Background(), "url1")
	if err != nil {
		t.Fatalf("Pick: %v", err)
	}
	if got.ID() != server.ID() {
		t.Fatalf("Pick returned %v", got)
	}
	if fake.EvalCallCount() != 1 {
		t.Fatalf("stored the pick %d times, want once", fake.EvalCallCount())
	}
	if _, _, keys, args := fake.EvalArgsForCall(0); len(keys) != 1 || keys[0] != lb.redisKeyURL("url1") || len(args) != 2 || args[0] != "" || args[1] != serverKey {
		t.Fatalf("stored the pick with keys %v and args %v, want %v replacing no pick by %v", keys, args, lb.redisKeyURL("url1"), serverKey)
	}
}

func TestRedisLB_Pick_ScanBadJSON(t *testing.T) {
	fake := &redisclientfakes.FakeRedisClient{}
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{"srv-key"})
			return stringOK(b)
		}
		if key == "srv-key" {
			return stringOK([]byte("not-json"))
		}
		return stringErr(redis.Nil)
	}
	lb := newRedisLB(fake)
	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "unmarshal") {
		t.Fatalf("expected unmarshal error, got %v", err)
	}
}

func TestRedisLB_Pick_StoreMappingFails(t *testing.T) {
	server := &OriginServer{ServerID: "a", ServiceID: "b", PID: "1"}
	serverJSON, _ := json.Marshal(server)

	fake := &redisclientfakes.FakeRedisClient{}
	fake.EvalReturns(evalCmd(0, fmt.Errorf("set failed")))
	lb := newRedisLB(fake)
	serverKey := lb.redisKeyServer(server.ID())

	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if strings.HasSuffix(key, "all-servers") {
			b, _ := json.Marshal([]string{serverKey})
			return stringOK(b)
		}
		if key == serverKey {
			return stringOK(serverJSON)
		}
		return stringErr(redis.Nil)
	}

	_, err := lb.Pick(context.Background(), "url1")
	if err == nil || !strings.Contains(err.Error(), "set failed") {
		t.Fatalf("expected set-mapping error, got %v", err)
	}
}

func TestRedisLB_Initialize_InvalidRTCSessionTTL(t *testing.T) {
	env := &envfakes.FakeProxyEnvironment{}
	env.RedisDBReturns("0")
	env.RTCSessionTTLReturns("soon")
	lb := withFakeClient(env, &redisclientfakes.FakeRedisClient{})
	err := lb.Initialize(context.Background())
	if err == nil || !strings.Contains(err.Error(), "PROXY_RTC_SESSION_TTL") {
		t.Fatalf("Initialize: err = %v, want a configuration error", err)
	}
}

// ----------------------------------------------------------------------------
// Key helpers.
// ----------------------------------------------------------------------------

func TestRedisLB_KeyHelpers(t *testing.T) {
	for _, tc := range []struct {
		name, prefix, wantPrefix string
	}{
		{"default", "", ""},
		{"configured", "xxx", "xxx:"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			env := &envfakes.FakeProxyEnvironment{}
			env.RedisKeyPrefixReturns(tc.prefix)
			lb := NewRedisLoadBalancer(env).(*redisLoadBalancer)

			for _, tt := range []struct {
				got, want string
			}{
				{lb.redisKeyUfrag("u"), tc.wantPrefix + "srs-proxy-ufrag:u"},
				{lb.redisKeyURL("url"), tc.wantPrefix + "srs-proxy-url:url"},
				{lb.redisKeyServer("id"), tc.wantPrefix + "srs-proxy-server:id"},
				{lb.redisKeyServers(), tc.wantPrefix + "srs-proxy-all-servers"},
			} {
				if tt.got != tt.want {
					t.Errorf("got %q, want %q", tt.got, tt.want)
				}
			}
		})
	}
}

// ----------------------------------------------------------------------------
// Pick past the TTL and Repick.
// ----------------------------------------------------------------------------

// fakeRedisStore is a Redis key space for the pick tests: a key that Redis expired is a key
// that is not in the map.
type fakeRedisStore struct {
	lock sync.Mutex
	keys map[string]string
}

// newPickLB returns a Redis load balancer on a fake key space that lists the origins and holds
// the keys of the live ones.
func newPickLB(t *testing.T, live []*OriginServer, listed ...*OriginServer) (*redisLoadBalancer, *fakeRedisStore, *redisclientfakes.FakeRedisClient) {
	store := &fakeRedisStore{keys: map[string]string{}}
	fake := &redisclientfakes.FakeRedisClient{}
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		store.lock.Lock()
		defer store.lock.Unlock()

		if value, ok := store.keys[key]; ok {
			return stringOK([]byte(value))
		}
		return stringErr(redis.Nil)
	}
	fake.SetStub = func(ctx context.Context, key string, value interface{}, expiration time.Duration) *redis.StatusCmd {
		store.lock.Lock()
		defer store.lock.Unlock()

		switch value := value.(type) {
		case []byte:
			store.keys[key] = string(value)
		case string:
			store.keys[key] = value
		default:
			t.Fatalf("Set %v with a value of type %T", key, value)
		}
		return statusCmd(nil)
	}
	// The pick script: sets the stream's pick only while it is still the pick the caller read,
	// "" for none, as one Redis command.
	fake.EvalStub = func(ctx context.Context, script string, keys []string, args ...interface{}) *redis.Cmd {
		store.lock.Lock()
		defer store.lock.Unlock()

		cmd := redis.NewCmd(ctx)
		if len(keys) != 1 || len(args) != 2 {
			t.Fatalf("Eval with keys %v and args %v, want a stream key, the pick read and the new pick", keys, args)
		}
		old, _ := args[0].(string)
		if store.keys[keys[0]] != old {
			cmd.SetVal(int64(0))
			return cmd
		}
		store.keys[keys[0]], _ = args[1].(string)
		cmd.SetVal(int64(1))
		return cmd
	}

	lb := newRedisLB(fake)
	var serverKeys []string
	for _, server := range append(append([]*OriginServer{}, live...), listed...) {
		serverKeys = append(serverKeys, lb.redisKeyServer(server.ID()))
	}
	b, _ := json.Marshal(serverKeys)
	store.keys[lb.redisKeyServers()] = string(b)
	for _, server := range live {
		b, _ := json.Marshal(server)
		store.keys[lb.redisKeyServer(server.ID())] = string(b)
	}
	return lb, store, fake
}

// Redis expired the key of the picked origin, so the stream moves to a live origin of the list.
func TestRedisLB_Pick_RepicksWhenPickedOriginExpired(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	for i := 0; i < 20; i++ {
		lb, store, _ := newPickLB(t, []*OriginServer{b}, a)
		store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(a.ID())

		got, err := lb.Pick(context.Background(), "url1")
		if err != nil || got.ID() != b.ID() {
			t.Fatalf("Pick %v returned %v, %v, want the live origin %v", i, got, err, b)
		}
		if pick := store.keys[lb.redisKeyURL("url1")]; pick != lb.redisKeyServer(b.ID()) {
			t.Fatalf("Pick %v stored the pick %q, want the key of %v", i, pick, b)
		}
	}
}

// The server list keeps the keys of dead origins until the next heartbeat; Pick tries every
// listed origin before it gives up.
func TestRedisLB_Pick_TriesEveryListedOrigin(t *testing.T) {
	alive := &OriginServer{ServerID: "alive", ServiceID: "s", PID: "1"}
	var dead []*OriginServer
	for i := 0; i < 5; i++ {
		dead = append(dead, &OriginServer{ServerID: fmt.Sprintf("dead%v", i), ServiceID: "s", PID: "1"})
	}
	for i := 0; i < 20; i++ {
		lb, _, _ := newPickLB(t, []*OriginServer{alive}, dead...)
		if got, err := lb.Pick(context.Background(), "url1"); err != nil || got.ID() != alive.ID() {
			t.Fatalf("Pick %v returned %v, %v, want the only live origin %v", i, got, err, alive)
		}
	}
}

func TestRedisLB_Repick_ExcludesFailedOrigin(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	for i := 0; i < 20; i++ {
		lb, store, _ := newPickLB(t, []*OriginServer{a, b})
		store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(a.ID())

		got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a})
		if err != nil || got.ID() != b.ID() {
			t.Fatalf("Repick %v returned %v, %v, want %v", i, got, err, b)
		}
		if got, err := lb.Pick(context.Background(), "url1"); err != nil || got.ID() != b.ID() {
			t.Fatalf("Pick %v after Repick returned %v, %v, want %v", i, got, err, b)
		}
	}
}

// Two origins down within their TTL: a Repick without both never gives one back,
// even when the stream's pick is one of them.
func TestRedisLB_Repick_ExcludesEveryFailedOrigin(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	c := &OriginServer{ServerID: "c", ServiceID: "s", PID: "1"}
	for i := 0; i < 20; i++ {
		lb, store, _ := newPickLB(t, []*OriginServer{a, b, c})
		store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(a.ID())
		if i%2 == 1 {
			store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(b.ID())
		}

		got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a, b})
		if err != nil || got.ID() != c.ID() {
			t.Fatalf("Repick %v returned %v, %v, want %v", i, got, err, c)
		}
	}

	lb, _, _ := newPickLB(t, []*OriginServer{a, b})
	if got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a, b}); err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("Repick without every origin returned %v, %v, want no server available", got, err)
	}
}

// Another proxy already moved the stream; a late Repick for the same failed origin follows it.
func TestRedisLB_Repick_KeepsNewerPick(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	c := &OriginServer{ServerID: "c", ServiceID: "s", PID: "1"}
	for i := 0; i < 20; i++ {
		lb, store, fake := newPickLB(t, []*OriginServer{a, b, c})
		store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(b.ID())

		got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a})
		if err != nil || got.ID() != b.ID() {
			t.Fatalf("Repick %v returned %v, %v, want the newer pick %v", i, got, err, b)
		}
		if fake.SetCallCount() != 0 {
			t.Fatalf("Repick %v stored a pick over the newer one", i)
		}
	}
}

// The origin of a stream goes down, and two clients of it, on one proxy or two, re-pick it at
// the same time: both move to the same origin.
func TestRedisLB_Repick_ConcurrentCallersGetOneOrigin(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	c := &OriginServer{ServerID: "c", ServiceID: "s", PID: "1"}
	for i := 0; i < 2000; i++ {
		lb, store, _ := newPickLB(t, []*OriginServer{a, b, c})
		store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(a.ID())

		var wg sync.WaitGroup
		start := make(chan struct{})
		got := make([]*OriginServer, 2)
		for j := range got {
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				got[j], _ = lb.Repick(context.Background(), "url1", []*OriginServer{a})
			}()
		}
		close(start)
		wg.Wait()

		if got[0] == nil || got[1] == nil || got[0].ID() != got[1].ID() {
			t.Fatalf("round %v: two concurrent re-picks of the failed origin got %v and %v, want one origin", i, got[0], got[1])
		}
	}
}

// Another proxy moves the stream to c after this Repick read the failed pick and before it
// stored its own: this Repick follows c.
func TestRedisLB_Repick_FollowsPickStoredMeanwhile(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	b := &OriginServer{ServerID: "b", ServiceID: "s", PID: "1"}
	c := &OriginServer{ServerID: "c", ServiceID: "s", PID: "1"}
	for i := 0; i < 20; i++ {
		lb, store, fake := newPickLB(t, []*OriginServer{a, b, c})
		urlKey := lb.redisKeyURL("url1")
		store.keys[urlKey] = lb.redisKeyServer(a.ID())

		var once sync.Once
		readPick := fake.GetStub
		fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
			cmd := readPick(ctx, key)
			if key == urlKey {
				once.Do(func() { store.keys[urlKey] = lb.redisKeyServer(c.ID()) })
			}
			return cmd
		}

		got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a})
		if err != nil || got.ID() != c.ID() {
			t.Fatalf("Repick %v returned %v, %v, want the pick %v another proxy stored", i, got, err, c)
		}
		if pick := store.keys[urlKey]; pick != lb.redisKeyServer(c.ID()) {
			t.Fatalf("Repick %v left the pick %v, want %v", i, pick, lb.redisKeyServer(c.ID()))
		}
	}
}

// Redis fails to read the stream's pick: the pick is not replaced, as it may hold the publisher.
func TestRedisLB_Pick_UnreadablePickFails(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	lb, _, fake := newPickLB(t, []*OriginServer{a})
	urlKey := lb.redisKeyURL("url1")

	readKey := fake.GetStub
	fake.GetStub = func(ctx context.Context, key string) *redis.StringCmd {
		if key == urlKey {
			return stringErr(fmt.Errorf("connection reset"))
		}
		return readKey(ctx, key)
	}

	if got, err := lb.Pick(context.Background(), "url1"); err == nil || !strings.Contains(err.Error(), "connection reset") {
		t.Fatalf("Pick returned %v, %v, want the read error", got, err)
	}
	if fake.SetCallCount() != 0 || fake.EvalCallCount() != 0 {
		t.Fatal("Pick stored a pick over one it could not read")
	}
}

func TestRedisLB_Repick_OnlyFailedOriginRefused(t *testing.T) {
	a := &OriginServer{ServerID: "a", ServiceID: "s", PID: "1"}
	lb, store, _ := newPickLB(t, []*OriginServer{a})
	store.keys[lb.redisKeyURL("url1")] = lb.redisKeyServer(a.ID())

	got, err := lb.Repick(context.Background(), "url1", []*OriginServer{a})
	if err == nil || !strings.Contains(err.Error(), "no server available") {
		t.Fatalf("Repick returned %v, %v, want no server available", got, err)
	}
	if pick := store.keys[lb.redisKeyURL("url1")]; pick != lb.redisKeyServer(a.ID()) {
		t.Fatalf("a refused Repick changed the pick to %q", pick)
	}
}
