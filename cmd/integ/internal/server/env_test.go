// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package server

import (
	"reflect"
	"strconv"
	"strings"
	"testing"
)

func TestBuildEnvAPIOnly(t *testing.T) {
	env, err := BuildEnv(Config{Listeners: []Listener{HTTPAPI}}, map[Listener]int{HTTPAPI: 14000}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}

	// Every listener but the API is off, so no SRS default port is left in use.
	want := []string{
		"SRS_CIRCUIT_BREAKER_ENABLED=off",
		"SRS_DAEMON=off",
		"SRS_EXPORTER_ENABLED=off",
		"SRS_HTTP_API_ENABLED=on",
		"SRS_HTTP_API_HTTPS_ENABLED=off",
		"SRS_HTTP_API_LISTEN=14000",
		"SRS_HTTP_SERVER_ENABLED=off",
		"SRS_HTTP_SERVER_HTTPS_ENABLED=off",
		"SRS_LOG_TANK=console",
		"SRS_PID=/w/srs.pid",
		"SRS_RTC_SERVER_ENABLED=off",
		"SRS_RTC_SERVER_TCP_ENABLED=off",
		"SRS_RTMPS_ENABLED=off",
		"SRS_RTSP_SERVER_ENABLED=off",
		"SRS_SRT_SERVER_ENABLED=off",
		"SRS_STREAM_CASTER_ENABLED=off",
	}
	if !reflect.DeepEqual(env, want) {
		t.Errorf("env =\n%s\nwant\n%s", strings.Join(env, "\n"), strings.Join(want, "\n"))
	}
}

func TestBuildEnvCommon(t *testing.T) {
	ports := map[Listener]int{}
	for i, l := range CommonListeners {
		ports[l] = 14100 + i
	}
	env, err := BuildEnv(Config{Listeners: CommonListeners}, ports, "/w", TLSFiles{Key: "/t/server.key", Cert: "/t/server.crt"})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)

	listen := map[Listener]string{
		RTMP:        "SRS_RTMP_LISTEN",
		HTTPAPI:     "SRS_HTTP_API_LISTEN",
		HTTPServer:  "SRS_HTTP_SERVER_LISTEN",
		RTCUDP:      "SRS_RTC_SERVER_LISTEN",
		RTCTCP:      "SRS_RTC_SERVER_TCP_LISTEN",
		SRT:         "SRS_SRT_SERVER_LISTEN",
		RTSP:        "SRS_RTSP_SERVER_LISTEN",
		Exporter:    "SRS_EXPORTER_LISTEN",
		GB:          "SRS_STREAM_CASTER_LISTEN",
		HTTPSAPI:    "SRS_HTTP_API_HTTPS_LISTEN",
		HTTPSServer: "SRS_HTTP_SERVER_HTTPS_LISTEN",
		RTMPS:       "SRS_RTMPS_LISTEN",
	}
	for l, name := range listen {
		if got, want := m[name], strconv.Itoa(ports[l]); got != want {
			t.Errorf("%s=%q, want %q for %v", name, got, want, l)
		}
	}

	on := []string{
		"SRS_HTTP_API_ENABLED", "SRS_HTTP_SERVER_ENABLED", "SRS_RTC_SERVER_ENABLED", "SRS_RTC_SERVER_TCP_ENABLED",
		"SRS_SRT_SERVER_ENABLED", "SRS_RTSP_SERVER_ENABLED", "SRS_EXPORTER_ENABLED", "SRS_STREAM_CASTER_ENABLED",
		"SRS_HTTP_API_HTTPS_ENABLED", "SRS_HTTP_SERVER_HTTPS_ENABLED", "SRS_RTMPS_ENABLED",
	}
	for _, name := range on {
		if m[name] != "on" {
			t.Errorf("%s=%q, want on", name, m[name])
		}
	}

	// SRS opens the WebRTC TCP listener only when its protocol is not udp.
	if m["SRS_RTC_SERVER_PROTOCOL"] != "all" {
		t.Errorf("SRS_RTC_SERVER_PROTOCOL=%q, want all", m["SRS_RTC_SERVER_PROTOCOL"])
	}
	if m["SRS_STREAM_CASTER_CASTER"] != "gb28181" {
		t.Errorf("SRS_STREAM_CASTER_CASTER=%q, want gb28181", m["SRS_STREAM_CASTER_CASTER"])
	}
	if want := "rtmp://127.0.0.1:" + strconv.Itoa(ports[RTMP]) + "/live/[stream]"; m["SRS_STREAM_CASTER_OUTPUT"] != want {
		t.Errorf("SRS_STREAM_CASTER_OUTPUT=%q, want %q", m["SRS_STREAM_CASTER_OUTPUT"], want)
	}
	for _, prefix := range []string{"SRS_HTTP_API_HTTPS_", "SRS_HTTP_SERVER_HTTPS_", "SRS_RTMPS_"} {
		if m[prefix+"KEY"] != "/t/server.key" || m[prefix+"CERT"] != "/t/server.crt" {
			t.Errorf("%sKEY=%q %sCERT=%q, want the test certificate", prefix, m[prefix+"KEY"], prefix, m[prefix+"CERT"])
		}
	}

	// Every port in the env is one the adapter allocated.
	allocated := map[string]bool{}
	for _, p := range ports {
		allocated[strconv.Itoa(p)] = true
	}
	for name, v := range m {
		if strings.HasSuffix(name, "_LISTEN") && !allocated[v] {
			t.Errorf("%s=%s is not an allocated port", name, v)
		}
	}
}

func TestBuildEnvUDPTS(t *testing.T) {
	env, err := BuildEnv(Config{Listeners: []Listener{RTMP, HTTPAPI, UDPTS}},
		map[Listener]int{RTMP: 1, HTTPAPI: 2, UDPTS: 3}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)
	if m["SRS_STREAM_CASTER_CASTER"] != "mpegts_over_udp" || m["SRS_STREAM_CASTER_LISTEN"] != "3" ||
		m["SRS_STREAM_CASTER_OUTPUT"] != "rtmp://127.0.0.1:1/"+UDPTSStream || UDPTSStream != "live/udpts" {
		t.Errorf("caster env %v", env)
	}
}

func TestBuildEnvExtra(t *testing.T) {
	env, err := BuildEnv(Config{Listeners: []Listener{HTTPAPI}, Env: map[string]string{"SRS_VHOST_PLAY_GOP_CACHE": "off"}},
		map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	if envMap(env)["SRS_VHOST_PLAY_GOP_CACHE"] != "off" {
		t.Errorf("the extra env is missing: %v", env)
	}
}

func TestBuildEnvErrors(t *testing.T) {
	tls := TLSFiles{Key: "k", Cert: "c"}
	cases := []struct {
		name  string
		cfg   Config
		ports map[Listener]int
		tls   TLSFiles
		want  string
	}{
		{"no API", Config{Listeners: []Listener{RTMP}}, map[Listener]int{RTMP: 1}, tls, "HTTP API"},
		{"no port", Config{Listeners: []Listener{HTTPAPI, RTMP}}, map[Listener]int{HTTPAPI: 1}, tls, "no port"},
		{"RTC TCP alone", Config{Listeners: []Listener{HTTPAPI, RTCTCP}}, map[Listener]int{HTTPAPI: 1, RTCTCP: 2}, tls, "needs"},
		{"HTTPS server alone", Config{Listeners: []Listener{HTTPAPI, HTTPSServer}}, map[Listener]int{HTTPAPI: 1, HTTPSServer: 2}, tls, "needs"},
		{"two casters", Config{Listeners: []Listener{HTTPAPI, RTMP, GB, UDPTS}}, map[Listener]int{HTTPAPI: 1, RTMP: 2, GB: 3, UDPTS: 4}, tls, "one stream caster"},
		{"caster without RTMP", Config{Listeners: []Listener{HTTPAPI, GB}}, map[Listener]int{HTTPAPI: 1, GB: 2}, tls, "needs"},
		{"TLS without files", Config{Listeners: []Listener{HTTPAPI, RTMPS}}, map[Listener]int{HTTPAPI: 1, RTMPS: 2}, TLSFiles{}, "certificate"},
		{"extra overrides a port", Config{Listeners: []Listener{HTTPAPI}, Env: map[string]string{"SRS_HTTP_API_LISTEN": "1985"}}, map[Listener]int{HTTPAPI: 1}, tls, "set by the adapter"},
		{"extra turns on a listener", Config{Listeners: []Listener{HTTPAPI}, Env: map[string]string{"SRS_RTMP_LISTEN": "1935"}}, map[Listener]int{HTTPAPI: 1}, tls, "set by the adapter"},
		{"extra not SRS_", Config{Listeners: []Listener{HTTPAPI}, Env: map[string]string{"PATH": "/"}}, map[Listener]int{HTTPAPI: 1}, tls, "SRS_"},
	}
	for _, c := range cases {
		_, err := BuildEnv(c.cfg, c.ports, "/w", c.tls)
		if err == nil || !strings.Contains(err.Error(), c.want) {
			t.Errorf("%s: err=%v, want it to contain %q", c.name, err, c.want)
		}
	}
}

func TestListenerNames(t *testing.T) {
	seen := map[string]bool{}
	for l := RTMP; l <= RTMPS; l++ {
		name := l.String()
		if name == "" || seen[name] {
			t.Errorf("listener %d has the name %q, empty or not unique", int(l), name)
		}
		seen[name] = true
	}
	for _, l := range []Listener{RTCUDP, SRT, UDPTS} {
		if !l.UDP() {
			t.Errorf("%v is UDP", l)
		}
	}
	for _, l := range []Listener{RTMP, HTTPAPI, RTCTCP, GB, RTMPS} {
		if l.UDP() {
			t.Errorf("%v is TCP", l)
		}
	}
}

func envMap(env []string) map[string]string {
	m := map[string]string{}
	for _, kv := range env {
		k, v, _ := strings.Cut(kv, "=")
		m[k] = v
	}
	return m
}

// TestBuildEnvIPv6 checks IPv6 adds [::] on the same port to the RTMP
// listener, and leaves it out otherwise.
func TestBuildEnvIPv6(t *testing.T) {
	ls := []Listener{RTMP, HTTPAPI}
	ports := map[Listener]int{RTMP: 14000, HTTPAPI: 14001}
	for _, tc := range []struct {
		ipv6 bool
		want string
	}{{true, "14000 [::]:14000"}, {false, "14000"}} {
		env, err := BuildEnv(Config{Listeners: ls, IPv6: tc.ipv6}, ports, "/w", TLSFiles{})
		if err != nil {
			t.Fatal(err)
		}
		m := envMap(env)
		if got := m["SRS_RTMP_LISTEN"]; got != tc.want {
			t.Errorf("IPv6 %v: SRS_RTMP_LISTEN=%q, want %q", tc.ipv6, got, tc.want)
		}
		if got := m["SRS_HTTP_API_LISTEN"]; got != "14001" {
			t.Errorf("IPv6 %v: SRS_HTTP_API_LISTEN=%q, want only the IPv4 port", tc.ipv6, got)
		}
	}
}

// TestBuildEnvSRTListen checks SRTIPv6 adds [::] on the same port to the SRT
// listener, and SRTMorePorts the ports after it, and IPv6 leaves SRT alone.
func TestBuildEnvSRTListen(t *testing.T) {
	ls := []Listener{HTTPAPI, SRT}
	ports := map[Listener]int{HTTPAPI: 14001, SRT: 14002}
	for _, tc := range []struct {
		name string
		cfg  Config
		want string
	}{
		{"Neither", Config{}, "14002"},
		{"RtmpIPv6", Config{IPv6: true}, "14002"},
		{"IPv6", Config{SRTIPv6: true}, "14002 [::]:14002"},
		{"MorePorts", Config{SRTMorePorts: []int{14003, 14004}}, "14002 14003 14004"},
		{"Both", Config{SRTIPv6: true, SRTMorePorts: []int{14003}}, "14002 [::]:14002 14003"},
	} {
		tc.cfg.Listeners = ls
		env, err := BuildEnv(tc.cfg, ports, "/w", TLSFiles{})
		if err != nil {
			t.Fatal(err)
		}
		if got := envMap(env)["SRS_SRT_SERVER_LISTEN"]; got != tc.want {
			t.Errorf("%v: SRS_SRT_SERVER_LISTEN=%q, want %q", tc.name, got, tc.want)
		}
	}
}

// TestBuildEnvProcess checks Process replaces the adapter's process settings,
// such as the pid file and the log tank, and nothing else.
func TestBuildEnvProcess(t *testing.T) {
	env, err := BuildEnv(Config{
		Listeners: []Listener{HTTPAPI},
		Process:   map[string]string{"SRS_PID": "./env.pid", "SRS_LOG_TANK": "file"},
	}, map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)
	if m["SRS_PID"] != "./env.pid" || m["SRS_LOG_TANK"] != "file" {
		t.Errorf("SRS_PID=%q SRS_LOG_TANK=%q, want the Process values", m["SRS_PID"], m["SRS_LOG_TANK"])
	}
	if m["SRS_DAEMON"] != "off" {
		t.Errorf("SRS_DAEMON=%q, want the adapter's off", m["SRS_DAEMON"])
	}

	for _, k := range []string{"SRS_HTTP_API_LISTEN", "SRS_VHOST_PLAY_GOP_CACHE", "SRS_MAX_CONNECTIONS"} {
		_, err := BuildEnv(Config{Listeners: []Listener{HTTPAPI}, Process: map[string]string{k: "1"}},
			map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{})
		if err == nil || !strings.Contains(err.Error(), "not a process setting") {
			t.Errorf("Process %s: err=%v, want not a process setting", k, err)
		}
	}
}

// TestBuildEnvListenAlias checks ListenAlias sets RTMP's port by SRS_LISTEN,
// not SRS_RTMP_LISTEN, and that a variant can't set either.
func TestBuildEnvListenAlias(t *testing.T) {
	env, err := BuildEnv(Config{Listeners: []Listener{RTMP, HTTPAPI}, ListenAlias: true},
		map[Listener]int{RTMP: 14000, HTTPAPI: 14001}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)
	if m["SRS_LISTEN"] != "14000" {
		t.Errorf("SRS_LISTEN=%q, want 14000", m["SRS_LISTEN"])
	}
	if _, ok := m["SRS_RTMP_LISTEN"]; ok {
		t.Errorf("SRS_RTMP_LISTEN=%q, want it unset", m["SRS_RTMP_LISTEN"])
	}

	if _, err := BuildEnv(Config{Listeners: []Listener{HTTPAPI}, ListenAlias: true},
		map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{}); err == nil || !strings.Contains(err.Error(), "RTMP") {
		t.Errorf("ListenAlias without RTMP: err=%v, want it to need RTMP", err)
	}
}

// TestBuildEnvWorkDirTZ checks WorkDir sets SRS_WORK_DIR and TZ the server's
// time zone, and that a variant can't set the work dir apart from WorkDir.
func TestBuildEnvWorkDirTZ(t *testing.T) {
	env, err := BuildEnv(Config{Listeners: []Listener{HTTPAPI}, WorkDir: "work", TZ: "INTEG-5:45"},
		map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)
	if m["SRS_WORK_DIR"] != "./work" {
		t.Errorf("SRS_WORK_DIR=%q, want ./work", m["SRS_WORK_DIR"])
	}
	if m["TZ"] != "INTEG-5:45" {
		t.Errorf("TZ=%q, want INTEG-5:45", m["TZ"])
	}

	env, err = BuildEnv(Config{Listeners: []Listener{HTTPAPI}}, map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	for _, k := range []string{"SRS_WORK_DIR", "TZ"} {
		if _, ok := envMap(env)[k]; ok {
			t.Errorf("%s set without WorkDir or TZ: %v", k, env)
		}
	}

	for _, cfg := range []Config{
		{Listeners: []Listener{HTTPAPI}, WorkDir: "work", Env: map[string]string{"SRS_WORK_DIR": "./other"}},
		{Listeners: []Listener{HTTPAPI}, WorkDir: "/abs"},
		{Listeners: []Listener{HTTPAPI}, WorkDir: "../up"},
	} {
		if _, err := BuildEnv(cfg, map[Listener]int{HTTPAPI: 1}, "/w", TLSFiles{}); err == nil {
			t.Errorf("WorkDir %q with Env %v accepted, want an error", cfg.WorkDir, cfg.Env)
		}
	}
}

// TestBuildEnvListenMore checks ListenMore goes after its listener's port as
// it is, and leaves the other listeners alone.
func TestBuildEnvListenMore(t *testing.T) {
	env, err := BuildEnv(Config{
		Listeners:  []Listener{RTMP, HTTPAPI},
		ListenMore: map[Listener]string{RTMP: " \n14002 "},
	}, map[Listener]int{RTMP: 14000, HTTPAPI: 14001}, "/w", TLSFiles{})
	if err != nil {
		t.Fatal(err)
	}
	m := envMap(env)
	if m["SRS_RTMP_LISTEN"] != "14000 \n14002 " || m["SRS_HTTP_API_LISTEN"] != "14001" {
		t.Errorf("SRS_RTMP_LISTEN=%q SRS_HTTP_API_LISTEN=%q, want the text after only the RTMP port", m["SRS_RTMP_LISTEN"], m["SRS_HTTP_API_LISTEN"])
	}
}
