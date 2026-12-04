// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package lb

import (
	"testing"

	"srsx/internal/env/envfakes"
)

func TestNewDefaultOriginServerForDebugging_OptionalPorts(t *testing.T) {
	environment := &envfakes.FakeProxyEnvironment{}
	environment.DefaultBackendEnabledReturns("on")
	environment.DefaultBackendIPReturns("127.0.0.1")
	environment.DefaultBackendRTMPReturns("1935")

	server, err := NewDefaultOriginServerForDebugging(environment)
	if err != nil {
		t.Fatalf("no optional port: %+v", err)
	}
	if server.HTTP != nil || server.HTTPS != nil || server.API != nil || server.RTC != nil || server.SRT != nil {
		t.Fatalf("no optional port set, got %+v", server)
	}

	environment.DefaultBackendHttpReturns("8080")
	environment.DefaultBackendHttpsReturns("8088")
	environment.DefaultBackendAPIReturns("1985")
	environment.DefaultBackendRTCReturns("8000")
	environment.DefaultBackendSRTReturns("10080")
	server, err = NewDefaultOriginServerForDebugging(environment)
	if err != nil {
		t.Fatalf("all ports: %+v", err)
	}
	for _, c := range []struct {
		name string
		got  []string
		want string
	}{
		{"rtmp", server.RTMP, "1935"},
		{"http", server.HTTP, "8080"},
		{"https", server.HTTPS, "8088"},
		{"api", server.API, "1985"},
		{"rtc", server.RTC, "8000"},
		{"srt", server.SRT, "10080"},
	} {
		if len(c.got) != 1 || c.got[0] != c.want {
			t.Errorf("%v = %v, want [%v]", c.name, c.got, c.want)
		}
	}
}
