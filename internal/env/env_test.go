// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package env

import (
	"context"
	"errors"
	"io"
	"os"
	"strings"
	"testing"

	srserrors "srsx/internal/errors"
)

// fakeEnv is an in-memory replacement for process environment variables.
// Tests install it via withFakeEnv so no real os.Setenv/os.Getenv call is
// ever made, which keeps tests hermetic and free of global side effects.
type fakeEnv struct {
	store map[string]string
}

func (f *fakeEnv) get(k string) string   { return f.store[k] }
func (f *fakeEnv) set(k, v string) error { f.store[k] = v; return nil }
func (f *fakeEnv) lookup(k string) (string, bool) {
	v, ok := f.store[k]
	return v, ok
}

// withFakeEnv swaps getEnv/setEnv/lookupEnv to an in-memory map for the
// duration of the test and restores the originals on cleanup.
func withFakeEnv(t *testing.T) *fakeEnv {
	t.Helper()
	fe := &fakeEnv{store: map[string]string{}}
	origGet, origSet, origLookup := getEnv, setEnv, lookupEnv
	getEnv, setEnv, lookupEnv = fe.get, fe.set, fe.lookup
	t.Cleanup(func() {
		getEnv, setEnv, lookupEnv = origGet, origSet, origLookup
	})
	return fe
}

// withFakeOpen swaps openFile to return either content or err, and
// restores the original on cleanup. If err is non-nil, content is ignored.
func withFakeOpen(t *testing.T, content string, err error) {
	t.Helper()
	orig := openFile
	openFile = func(string) (io.ReadCloser, error) {
		if err != nil {
			return nil, err
		}
		return io.NopCloser(strings.NewReader(content)), nil
	}
	t.Cleanup(func() { openFile = orig })
}

func TestParseEnvReader_BasicKeyValue(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("FOO=bar\nHELLO=world\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["FOO"] != "bar" {
		t.Errorf("FOO = %q, want %q", m["FOO"], "bar")
	}
	if m["HELLO"] != "world" {
		t.Errorf("HELLO = %q, want %q", m["HELLO"], "world")
	}
}

func TestParseEnvReader_SkipCommentsAndBlankLines(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("# this is a comment\n\nKEY=value\n\n# another comment\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(m) != 1 {
		t.Errorf("got %d entries, want 1", len(m))
	}
	if m["KEY"] != "value" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "value")
	}
}

func TestParseEnvReader_ExportPrefix(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("export PORT=8080\nexport HOST=localhost\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["PORT"] != "8080" {
		t.Errorf("PORT = %q, want %q", m["PORT"], "8080")
	}
	if m["HOST"] != "localhost" {
		t.Errorf("HOST = %q, want %q", m["HOST"], "localhost")
	}
}

func TestParseEnvReader_SingleQuoted(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("KEY='hello world'\nRAW='no\\nescaping'\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["KEY"] != "hello world" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "hello world")
	}
	if m["RAW"] != `no\nescaping` {
		t.Errorf("RAW = %q, want %q", m["RAW"], `no\nescaping`)
	}
}

func TestParseEnvReader_DoubleQuoted(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader(`KEY="hello world"` + "\n" + `MSG="line1\nline2"` + "\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["KEY"] != "hello world" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "hello world")
	}
	if m["MSG"] != "line1\nline2" {
		t.Errorf("MSG = %q, want %q", m["MSG"], "line1\nline2")
	}
}

func TestParseEnvReader_DoubleQuotedEscapes(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader(`KEY="say \"hi\""` + "\n" + `BS="back\\slash"` + "\n" + `CR="a\rb"` + "\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["KEY"] != `say "hi"` {
		t.Errorf("KEY = %q, want %q", m["KEY"], `say "hi"`)
	}
	if m["BS"] != `back\slash` {
		t.Errorf("BS = %q, want %q", m["BS"], `back\slash`)
	}
	if m["CR"] != "a\rb" {
		t.Errorf("CR = %q, want %q", m["CR"], "a\rb")
	}
}

func TestParseEnvReader_InlineComment(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("KEY=value # this is a comment\nNUM=42 # the answer\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["KEY"] != "value" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "value")
	}
	if m["NUM"] != "42" {
		t.Errorf("NUM = %q, want %q", m["NUM"], "42")
	}
}

func TestParseEnvReader_NoEqualsSign(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("NOEQUALS\nKEY=value\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(m) != 1 {
		t.Errorf("got %d entries, want 1", len(m))
	}
	if m["KEY"] != "value" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "value")
	}
}

func TestParseEnvReader_EmptyValue(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("KEY=\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if v, ok := m["KEY"]; !ok || v != "" {
		t.Errorf("KEY = %q (ok=%v), want empty string", v, ok)
	}
}

func TestParseEnvReader_ValueWithEquals(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("URL=postgres://host:5432/db?opt=val\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["URL"] != "postgres://host:5432/db?opt=val" {
		t.Errorf("URL = %q, want %q", m["URL"], "postgres://host:5432/db?opt=val")
	}
}

func TestParseEnvReader_WhitespaceAroundKeyValue(t *testing.T) {
	m, err := parseEnvReader(strings.NewReader("  KEY  =  value  \n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["KEY"] != "value" {
		t.Errorf("KEY = %q, want %q", m["KEY"], "value")
	}
}

func TestParseEnvReader_ShortValue(t *testing.T) {
	// Single-character value exercises the len(value) < 2 short-value branch.
	m, err := parseEnvReader(strings.NewReader("A=x\nB=y\n"))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["A"] != "x" {
		t.Errorf("A = %q, want %q", m["A"], "x")
	}
	if m["B"] != "y" {
		t.Errorf("B = %q, want %q", m["B"], "y")
	}
}

func TestParseEnvFile_FileNotFound(t *testing.T) {
	withFakeOpen(t, "", os.ErrNotExist)
	_, err := parseEnvFile(".env")
	if !errors.Is(err, os.ErrNotExist) {
		t.Errorf("expected os.ErrNotExist, got: %v", err)
	}
}

func TestParseEnvFile_OpenError(t *testing.T) {
	// A non-NotExist open error should bubble up as-is.
	sentinel := errors.New("boom")
	withFakeOpen(t, "", sentinel)
	_, err := parseEnvFile(".env")
	if !errors.Is(err, sentinel) {
		t.Errorf("expected sentinel error, got: %v", err)
	}
}

func TestParseEnvFile_DelegatesToReader(t *testing.T) {
	withFakeOpen(t, "FOO=bar\n", nil)
	m, err := parseEnvFile(".env")
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if m["FOO"] != "bar" {
		t.Errorf("FOO = %q, want %q", m["FOO"], "bar")
	}
}

func TestLoadEnvFile_DoesNotOverwriteExisting(t *testing.T) {
	fe := withFakeEnv(t)
	fe.store["TEST_EXISTING"] = "fromshell"
	// TEST_NEW is absent from the store, so it should be loaded from the file.
	withFakeOpen(t, "TEST_EXISTING=fromfile\nTEST_NEW=fromfile\n", nil)

	if err := loadEnvFile(context.Background()); err != nil {
		t.Fatalf("loadEnvFile: %v", err)
	}
	if got := fe.store["TEST_EXISTING"]; got != "fromshell" {
		t.Errorf("TEST_EXISTING = %q, want %q (should not overwrite)", got, "fromshell")
	}
	if got := fe.store["TEST_NEW"]; got != "fromfile" {
		t.Errorf("TEST_NEW = %q, want %q", got, "fromfile")
	}
}

func TestLoadEnvFile_NoFileIsNoError(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	if err := loadEnvFile(context.Background()); err != nil {
		t.Errorf("unexpected error: %v", err)
	}
}

func TestLoadEnvFile_OpenErrorIsWrapped(t *testing.T) {
	withFakeEnv(t)
	sentinel := errors.New("disk gone")
	withFakeOpen(t, "", sentinel)
	err := loadEnvFile(context.Background())
	if err == nil {
		t.Fatal("expected error, got nil")
	}
	if srserrors.Cause(err) != sentinel {
		t.Errorf("expected wrapped sentinel, got: %v", err)
	}
}

func TestLoadEnvFile_AppliesFromFile(t *testing.T) {
	fe := withFakeEnv(t)
	withFakeOpen(t, "TEST_LOAD_ENV_FILE_APPLIES=loaded\n", nil)

	if err := loadEnvFile(context.Background()); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if got := fe.store["TEST_LOAD_ENV_FILE_APPLIES"]; got != "loaded" {
		t.Errorf("got %q, want %q", got, "loaded")
	}
}

func TestSetEnvDefault_SetsWhenEmpty(t *testing.T) {
	fe := withFakeEnv(t)
	// Key is absent (getEnv returns ""), so the default should apply.
	setEnvDefault("KEY", "defaultVal")
	if got := fe.store["KEY"]; got != "defaultVal" {
		t.Errorf("KEY = %q, want %q", got, "defaultVal")
	}
}

func TestSetEnvDefault_PreservesExisting(t *testing.T) {
	fe := withFakeEnv(t)
	fe.store["KEY"] = "original"
	setEnvDefault("KEY", "shouldNotApply")
	if got := fe.store["KEY"]; got != "original" {
		t.Errorf("KEY = %q, want %q", got, "original")
	}
}

func TestNewProxyEnvironment_AppliesDefaultsAndAccessors(t *testing.T) {
	withFakeEnv(t)
	// No .env file present.
	withFakeOpen(t, "", os.ErrNotExist)

	// PROXY_DEFAULT_BACKEND_HTTP and PROXY_DEFAULT_BACKEND_HTTPS have no default in
	// buildDefaultEnvironmentVariables; pre-set them so the accessors have a value to return.
	setEnv("PROXY_DEFAULT_BACKEND_HTTP", "8080")
	setEnv("PROXY_DEFAULT_BACKEND_HTTPS", "8088")

	env, err := NewProxyEnvironment(context.Background())
	if err != nil {
		t.Fatalf("NewProxyEnvironment: %v", err)
	}

	cases := []struct {
		name string
		got  string
		want string
	}{
		{"GoPprof", env.GoPprof(), ""},
		{"GraceQuitTimeout", env.GraceQuitTimeout(), "20s"},
		{"ForceQuitTimeout", env.ForceQuitTimeout(), "30s"},
		{"HttpAPI", env.HttpAPI(), "11985"},
		{"HttpServer", env.HttpServer(), "18080"},
		{"RtmpServer", env.RtmpServer(), "11935"},
		{"WebRTCServer", env.WebRTCServer(), "18000"},
		{"SRTServer", env.SRTServer(), "20080"},
		{"SystemAPI", env.SystemAPI(), "12025"},
		{"HttpAPIAuthEnabled", env.HttpAPIAuthEnabled(), "off"},
		{"HttpAPIAuthType", env.HttpAPIAuthType(), ""},
		{"HttpAPIAuthToken", env.HttpAPIAuthToken(), ""},
		{"StaticFiles", env.StaticFiles(), "./trunk/research"},
		{"LoadBalancerType", env.LoadBalancerType(), "memory"},
		{"RedisHost", env.RedisHost(), "127.0.0.1"},
		{"RedisPort", env.RedisPort(), "6379"},
		{"RedisPassword", env.RedisPassword(), ""},
		{"RedisDB", env.RedisDB(), "0"},
		{"RedisKeyPrefix", env.RedisKeyPrefix(), ""},
		{"OriginServerTTL", env.OriginServerTTL(), "300s"},
		{"DefaultBackendEnabled", env.DefaultBackendEnabled(), "off"},
		{"DefaultBackendIP", env.DefaultBackendIP(), "127.0.0.1"},
		{"DefaultBackendRTMP", env.DefaultBackendRTMP(), "1935"},
		{"DefaultBackendHttp", env.DefaultBackendHttp(), "8080"},
		{"DefaultBackendHttps", env.DefaultBackendHttps(), "8088"},
		{"DefaultBackendAPI", env.DefaultBackendAPI(), "1985"},
		{"DefaultBackendRTC", env.DefaultBackendRTC(), "8000"},
		{"DefaultBackendSRT", env.DefaultBackendSRT(), "10080"},
		{"Edge", env.Edge(), "off"},
		{"EdgeProtocol", env.EdgeProtocol(), "rtmp"},
		{"EdgeFollowClient", env.EdgeFollowClient(), "off"},
		{"EdgeVhost", env.EdgeVhost(), ""},
		{"EdgeGopCache", env.EdgeGopCache(), "on"},
		{"EdgeLinger", env.EdgeLinger(), "10s"},
	}
	for _, c := range cases {
		if c.got != c.want {
			t.Errorf("%s() = %q, want %q", c.name, c.got, c.want)
		}
	}
}

func TestProxyEnvironment_ValidateHTTPAPIAuth(t *testing.T) {
	tests := []struct {
		name      string
		enabled   string
		authType  string
		token     string
		wantError string
	}{
		{
			name:     "disabled ignores credentials",
			enabled:  "off",
			authType: "basic",
		},
		{
			name:      "enabled requires type",
			enabled:   "on",
			wantError: "PROXY_HTTP_API_AUTH_TYPE",
		},
		{
			name:      "enabled rejects unsupported type",
			enabled:   "on",
			authType:  "basic",
			wantError: "only supports bearer",
		},
		{
			name:      "bearer requires token",
			enabled:   "on",
			authType:  "bearer",
			wantError: "PROXY_HTTP_API_AUTH_TOKEN",
		},
		{
			name:     "bearer with token",
			enabled:  "on",
			authType: "bearer",
			token:    "secret-token",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			withFakeEnv(t)
			setEnv("PROXY_HTTP_API_AUTH_ENABLED", tc.enabled)
			setEnv("PROXY_HTTP_API_AUTH_TYPE", tc.authType)
			setEnv("PROXY_HTTP_API_AUTH_TOKEN", tc.token)

			err := (&proxyEnvironment{}).validateHTTPAPIAuth()
			if tc.wantError != "" {
				if err == nil || !strings.Contains(err.Error(), tc.wantError) {
					t.Fatalf("error = %v, want error containing %q", err, tc.wantError)
				}
				return
			}
			if err != nil {
				t.Fatalf("validate: %v", err)
			}
		})
	}
}

func TestNewProxyEnvironment_ValidatesHTTPAPIAuth(t *testing.T) {
	tests := []struct {
		name      string
		enabled   string
		authType  string
		token     string
		wantError string
	}{
		{
			name:     "disabled by default",
			enabled:  "off",
			authType: "basic",
		},
		{
			name:      "enabled requires type",
			enabled:   "on",
			wantError: "PROXY_HTTP_API_AUTH_TYPE",
		},
		{
			name:      "proxy rejects basic",
			enabled:   "on",
			authType:  "basic",
			wantError: "only supports bearer",
		},
		{
			name:      "bearer requires token",
			enabled:   "on",
			authType:  "bearer",
			wantError: "PROXY_HTTP_API_AUTH_TOKEN",
		},
		{
			name:     "bearer with token",
			enabled:  "on",
			authType: "bearer",
			token:    "secret-token",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			withFakeEnv(t)
			withFakeOpen(t, "", os.ErrNotExist)
			setEnv("PROXY_HTTP_API_AUTH_ENABLED", tc.enabled)
			setEnv("PROXY_HTTP_API_AUTH_TYPE", tc.authType)
			setEnv("PROXY_HTTP_API_AUTH_TOKEN", tc.token)

			environment, err := NewProxyEnvironment(context.Background())
			if tc.wantError != "" {
				if err == nil || !strings.Contains(err.Error(), tc.wantError) {
					t.Fatalf("error = %v, want error containing %q", err, tc.wantError)
				}
				return
			}
			if err != nil {
				t.Fatalf("NewProxyEnvironment: %v", err)
			}
			if got := environment.HttpAPIAuthEnabled(); got != tc.enabled {
				t.Errorf("HttpAPIAuthEnabled() = %q, want %q", got, tc.enabled)
			}
			if got := environment.HttpAPIAuthType(); got != tc.authType {
				t.Errorf("HttpAPIAuthType() = %q, want %q", got, tc.authType)
			}
			if got := environment.HttpAPIAuthToken(); got != tc.token {
				t.Errorf("HttpAPIAuthToken() = %q, want %q", got, tc.token)
			}
		})
	}
}

func TestNewProxyEnvironment_PreservesPreSetValues(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	setEnv("PROXY_HTTP_API", "9999")
	setEnv("PROXY_REDIS_KEY_PREFIX", "xxx")
	setEnv("PROXY_ORIGIN_SERVER_TTL", "45s")
	setEnv("PROXY_RTC_SESSION_TTL", "10s")

	env, err := NewProxyEnvironment(context.Background())
	if err != nil {
		t.Fatalf("NewProxyEnvironment: %v", err)
	}
	if got := env.HttpAPI(); got != "9999" {
		t.Errorf("HttpAPI() = %q, want %q", got, "9999")
	}
	if got := env.RedisKeyPrefix(); got != "xxx" {
		t.Errorf("RedisKeyPrefix() = %q, want %q", got, "xxx")
	}
	if got := env.RTCSessionTTL(); got != "10s" {
		t.Errorf("RTCSessionTTL() = %q, want %q", got, "10s")
	}
	if got := env.OriginServerTTL(); got != "45s" {
		t.Errorf("OriginServerTTL() = %q, want %q", got, "45s")
	}
}

func TestNewProxyEnvironment_PreservesHooks(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	setEnv("PROXY_HOOKS_ON_PUBLISH", "http://127.0.0.1:8085/api/v1/streams http://127.0.0.1:8086/streams")
	setEnv("PROXY_HOOKS_ON_UNPUBLISH", "http://127.0.0.1:8085/api/v1/streams")
	setEnv("PROXY_HOOKS_ON_PLAY", "https://hooks.example.com/plays")
	setEnv("PROXY_HOOKS_ON_STOP", "https://hooks.example.com/stops")
	setEnv("PROXY_HLS_SESSION_TTL", "30s")

	env, err := NewProxyEnvironment(context.Background())
	if err != nil {
		t.Fatalf("NewProxyEnvironment: %v", err)
	}

	for name, c := range map[string][2]string{
		"HooksOnPublish":   {env.HooksOnPublish(), "http://127.0.0.1:8085/api/v1/streams http://127.0.0.1:8086/streams"},
		"HooksOnUnpublish": {env.HooksOnUnpublish(), "http://127.0.0.1:8085/api/v1/streams"},
		"HooksOnPlay":      {env.HooksOnPlay(), "https://hooks.example.com/plays"},
		"HooksOnStop":      {env.HooksOnStop(), "https://hooks.example.com/stops"},
		"HLSSessionTTL":    {env.HLSSessionTTL(), "30s"},
	} {
		if c[0] != c[1] {
			t.Errorf("%v() = %q, want %q", name, c[0], c[1])
		}
	}
}

// Each hook takes only http or https URLs.
func TestNewProxyEnvironment_ValidatesHooks(t *testing.T) {
	for _, tc := range []struct {
		variable, value, wantError string
	}{
		{"PROXY_HOOKS_ON_PUBLISH", "http://127.0.0.1:8085/a https://b.example.com/a", ""},
		{"PROXY_HOOKS_ON_PLAY", "127.0.0.1:8085/plays", "PROXY_HOOKS_ON_PLAY=127.0.0.1:8085/plays"},
		{"PROXY_HOOKS_ON_STOP", "http://a/stops rtmp://b/stops", "rtmp://b/stops must be"},
		{"PROXY_HOOKS_ON_UNPUBLISH", "http:///streams", "PROXY_HOOKS_ON_UNPUBLISH=http:///streams"},
	} {
		t.Run(tc.variable, func(t *testing.T) {
			withFakeEnv(t)
			withFakeOpen(t, "", os.ErrNotExist)
			setEnv(tc.variable, tc.value)

			_, err := NewProxyEnvironment(context.Background())
			if tc.wantError == "" && err != nil {
				t.Fatalf("NewProxyEnvironment: %v", err)
			}
			if tc.wantError != "" && (err == nil || !strings.Contains(err.Error(), tc.wantError)) {
				t.Fatalf("error = %v, want error containing %q", err, tc.wantError)
			}
		})
	}
}

func TestNewProxyEnvironment_PreservesEdgeValues(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	setEnv("PROXY_EDGE", "on")
	setEnv("PROXY_EDGE_PROTOCOL", "flvs")
	setEnv("PROXY_EDGE_FOLLOW_CLIENT", "on")
	setEnv("PROXY_EDGE_VHOST", "origin.example.com")
	setEnv("PROXY_EDGE_GOP_CACHE", "off")
	setEnv("PROXY_EDGE_LINGER", "30s")

	env, err := NewProxyEnvironment(context.Background())
	if err != nil {
		t.Fatalf("NewProxyEnvironment: %v", err)
	}
	if got := env.Edge(); got != "on" {
		t.Errorf("Edge() = %q, want %q", got, "on")
	}
	if got := env.EdgeProtocol(); got != "flvs" {
		t.Errorf("EdgeProtocol() = %q, want %q", got, "flvs")
	}
	if got := env.EdgeFollowClient(); got != "on" {
		t.Errorf("EdgeFollowClient() = %q, want %q", got, "on")
	}
	if got := env.EdgeVhost(); got != "origin.example.com" {
		t.Errorf("EdgeVhost() = %q, want %q", got, "origin.example.com")
	}
	if got := env.EdgeGopCache(); got != "off" {
		t.Errorf("EdgeGopCache() = %q, want %q", got, "off")
	}
	if got := env.EdgeLinger(); got != "30s" {
		t.Errorf("EdgeLinger() = %q, want %q", got, "30s")
	}
}

func TestNewProxyEnvironment_ValidatesEdge(t *testing.T) {
	tests := []struct {
		name      string
		variable  string
		value     string
		wantError string
	}{
		{name: "edge on", variable: "PROXY_EDGE", value: "on"},
		{name: "edge off", variable: "PROXY_EDGE", value: "off"},
		{name: "edge yes refused", variable: "PROXY_EDGE", value: "yes", wantError: "PROXY_EDGE=yes"},
		{name: "edge upper case refused", variable: "PROXY_EDGE", value: "ON", wantError: "PROXY_EDGE=ON"},
		{name: "protocol rtmp", variable: "PROXY_EDGE_PROTOCOL", value: "rtmp"},
		{name: "protocol flv", variable: "PROXY_EDGE_PROTOCOL", value: "flv"},
		{name: "protocol flvs", variable: "PROXY_EDGE_PROTOCOL", value: "flvs"},
		{name: "protocol srt refused", variable: "PROXY_EDGE_PROTOCOL", value: "srt", wantError: "PROXY_EDGE_PROTOCOL=srt"},
		{name: "follow client on", variable: "PROXY_EDGE_FOLLOW_CLIENT", value: "on"},
		{name: "follow client 1 refused", variable: "PROXY_EDGE_FOLLOW_CLIENT", value: "1", wantError: "PROXY_EDGE_FOLLOW_CLIENT=1"},
		{name: "gop cache off", variable: "PROXY_EDGE_GOP_CACHE", value: "off"},
		{name: "gop cache true refused", variable: "PROXY_EDGE_GOP_CACHE", value: "true", wantError: "PROXY_EDGE_GOP_CACHE=true"},
		{name: "vhost name", variable: "PROXY_EDGE_VHOST", value: "origin.example.com"},
		{name: "vhost ip", variable: "PROXY_EDGE_VHOST", value: "10.0.0.1"},
		{name: "vhost with port refused", variable: "PROXY_EDGE_VHOST", value: "origin:1935", wantError: "PROXY_EDGE_VHOST=origin:1935"},
		{name: "vhost with path refused", variable: "PROXY_EDGE_VHOST", value: "origin/live", wantError: "PROXY_EDGE_VHOST=origin/live"},
		{name: "vhost with query refused", variable: "PROXY_EDGE_VHOST", value: "origin?vhost=x", wantError: "PROXY_EDGE_VHOST=origin?vhost=x"},
		{name: "vhost with space refused", variable: "PROXY_EDGE_VHOST", value: "ori gin", wantError: "PROXY_EDGE_VHOST=ori gin"},
		{name: "linger seconds", variable: "PROXY_EDGE_LINGER", value: "3s"},
		{name: "linger milliseconds", variable: "PROXY_EDGE_LINGER", value: "500ms"},
		{name: "linger zero refused", variable: "PROXY_EDGE_LINGER", value: "0s", wantError: "PROXY_EDGE_LINGER=0s"},
		{name: "linger negative refused", variable: "PROXY_EDGE_LINGER", value: "-1s", wantError: "PROXY_EDGE_LINGER=-1s"},
		{name: "linger without unit refused", variable: "PROXY_EDGE_LINGER", value: "10", wantError: "PROXY_EDGE_LINGER=10"},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			withFakeEnv(t)
			withFakeOpen(t, "", os.ErrNotExist)
			setEnv(tc.variable, tc.value)

			environment, err := NewProxyEnvironment(context.Background())
			if tc.wantError != "" {
				if err == nil || !strings.Contains(err.Error(), tc.wantError) {
					t.Fatalf("error = %v, want error containing %q", err, tc.wantError)
				}
				return
			}
			if err != nil {
				t.Fatalf("NewProxyEnvironment: %v", err)
			}
			if got := getEnv(tc.variable); got != tc.value {
				t.Errorf("%s = %q, want %q", tc.variable, got, tc.value)
			}
			if environment == nil {
				t.Fatalf("NewProxyEnvironment returned nil environment")
			}
		})
	}
}

// A bad edge value is refused even when the edge is off, so a typo shows at
// start, not when the edge is later turned on.
func TestNewProxyEnvironment_RefusesBadEdgeValueWhenEdgeOff(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	setEnv("PROXY_EDGE", "off")
	setEnv("PROXY_EDGE_PROTOCOL", "hls")

	_, err := NewProxyEnvironment(context.Background())
	if err == nil || !strings.Contains(err.Error(), "PROXY_EDGE_PROTOCOL=hls") {
		t.Fatalf("error = %v, want error containing %q", err, "PROXY_EDGE_PROTOCOL=hls")
	}
}

// The HTTP API auth check and the edge check both run: a valid auth setup
// does not skip the edge check.
func TestNewProxyEnvironment_ValidatesEdgeWithAuthEnabled(t *testing.T) {
	withFakeEnv(t)
	withFakeOpen(t, "", os.ErrNotExist)
	setEnv("PROXY_HTTP_API_AUTH_ENABLED", "on")
	setEnv("PROXY_HTTP_API_AUTH_TYPE", "bearer")
	setEnv("PROXY_HTTP_API_AUTH_TOKEN", "secret-token")
	setEnv("PROXY_EDGE", "enabled")

	_, err := NewProxyEnvironment(context.Background())
	if err == nil || !strings.Contains(err.Error(), "PROXY_EDGE=enabled") {
		t.Fatalf("error = %v, want error containing %q", err, "PROXY_EDGE=enabled")
	}
}

func TestNewProxyEnvironment_LoadEnvFailurePropagates(t *testing.T) {
	withFakeEnv(t)
	sentinel := errors.New("open failed")
	withFakeOpen(t, "", sentinel)

	_, err := NewProxyEnvironment(context.Background())
	if srserrors.Cause(err) != sentinel {
		t.Errorf("expected wrapped sentinel, got: %v", err)
	}
}
