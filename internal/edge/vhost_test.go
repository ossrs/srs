// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bytes"
	"context"
	"slices"
	"testing"

	"srsx/internal/lb"
)

func (v *edgeHubsFixture) hubKeys() []string {
	v.hubs.lock.Lock()
	defer v.hubs.lock.Unlock()
	var keys []string
	for key := range v.hubs.hubs {
		keys = append(keys, key)
	}
	return keys
}

func TestEdgeHubs_VhostTransformsUpstreamAndKey(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.config.Vhost = "origin.example.com" })

	a := f.join(t, "rtmp://edge.example.com:1935/live", "livestream?token=abc")
	defer a.Leave()
	d := f.dialer.next(t)
	if d.req.TcUrl != "rtmp://origin.example.com:1935/live" || d.req.StreamName != "livestream?token=abc" {
		t.Fatalf("upstream got %v/%v, want rtmp://origin.example.com:1935/live/livestream?token=abc", d.req.TcUrl, d.req.StreamName)
	}
	if keys := f.hubKeys(); len(keys) != 1 || keys[0] != "origin.example.com/live/livestream" {
		t.Fatalf("hub keys %v, want [origin.example.com/live/livestream]", keys)
	}

	for _, tcUrl := range []string{"rtmp://other.example.com/live", "rtmp://127.0.0.1:1935/live", "rtmp://origin.example.com/live"} {
		viewer := f.join(t, tcUrl, "livestream")
		defer viewer.Leave()
	}
	f.dialer.none(t)
	if n := f.hubCount(); n != 1 {
		t.Fatalf("%v hubs, want 1", n)
	}
}

func TestEdgeHubs_EmptyVhostKeepsClientVhost(t *testing.T) {
	f := newEdgeHubsFixture(t)

	a := f.join(t, "rtmp://a.example.com/live", "livestream")
	defer a.Leave()
	if d := f.dialer.next(t); d.req.TcUrl != "rtmp://a.example.com/live" {
		t.Fatalf("upstream got tcUrl %v, want rtmp://a.example.com/live", d.req.TcUrl)
	}

	b := f.join(t, "rtmp://b.example.com/live", "livestream")
	defer b.Leave()
	if d := f.dialer.next(t); d.req.TcUrl != "rtmp://b.example.com/live" {
		t.Fatalf("upstream got tcUrl %v, want rtmp://b.example.com/live", d.req.TcUrl)
	}
	if n := f.hubCount(); n != 2 {
		t.Fatalf("%v hubs, want 2", n)
	}
}

func TestEdgeHubs_VhostKeepsProtocol(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.config.Vhost = "origin.example.com" })
	viewer, err := f.hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", Protocol: "flv"})
	if err != nil {
		t.Fatalf("join %+v", err)
	}
	defer viewer.Leave()
	if d := f.dialer.next(t); d.req.Protocol != "flv" {
		t.Fatalf("upstream got protocol %q, want flv", d.req.Protocol)
	}
}

// The FLV pull asks the LB and the origin for the configured vhost, which the
// origin picks by Host.
func TestEdgeHubs_VhostReachesFLVOrigin(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, false, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)}, HTTP: []string{origin.port(t)}})
	hubs := NewHubs(context.Background(), loadBalancer, func(v *Hubs) { v.config.Protocol, v.config.Vhost = "flv", "origin.example.com" })
	defer hubs.Close()

	viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", Protocol: "flv"})
	if err != nil {
		t.Fatalf("join %+v", err)
	}
	defer viewer.Leave()
	if m := edgeTestRead(t, viewer); !bytes.Equal(m.Payload, video.Payload) {
		t.Fatalf("got %+v, want %+v", m, video)
	}

	if _, streamURL := loadBalancer.PickArgsForCall(0); streamURL != "origin.example.com/live/livestream" {
		t.Fatalf("picked the origin of %q, want origin.example.com/live/livestream", streamURL)
	}
	if r := origin.request(t); r.Host != "origin.example.com" || r.URL.Path != "/live/livestream.flv" {
		t.Fatalf("origin got Host %q and %v, want origin.example.com and /live/livestream.flv", r.Host, r.URL)
	}
}

// The vhost in the tcUrl query, such as rtmp://ip/live?vhost=a.com with the
// stream s1, keeps the stream name: viewers of s1 and s2 get their own pulls
// and their own media.
func TestEdgeHubs_VhostInTcUrlQueryKeepsStreamsApart(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live?vhost=a.com", "s1")
	defer a.Leave()
	da := f.dialer.next(t)
	b := f.join(t, "rtmp://127.0.0.1/live?vhost=a.com", "s2")
	defer b.Leave()
	db := f.dialer.next(t)

	if keys := f.hubKeys(); len(keys) != 2 || !slices.Contains(keys, "a.com/live/s1") || !slices.Contains(keys, "a.com/live/s2") {
		t.Fatalf("hub keys %v, want a.com/live/s1 and a.com/live/s2", keys)
	}
	if da.req.StreamName != "s1" || db.req.StreamName != "s2" {
		t.Fatalf("upstreams play %v and %v, want s1 and s2", da.req.StreamName, db.req.StreamName)
	}

	m1, m2 := edgeTestVideo(1, 0x27, 0x01), edgeTestVideo(2, 0x27, 0x01)
	da.upstream.messages <- m1
	db.upstream.messages <- m2
	if got := edgeTestRead(t, a); got != m1 {
		t.Fatalf("viewer of s1 got %+v, want %+v", got, m1)
	}
	if got := edgeTestRead(t, b); got != m2 {
		t.Fatalf("viewer of s2 got %+v, want %+v", got, m2)
	}
}

// The vhost in the stream query keeps two vhosts of one stream name apart.
func TestEdgeHubs_VhostInStreamQueryKeepsVhostsApart(t *testing.T) {
	f := newEdgeHubsFixture(t)
	a := f.join(t, "rtmp://127.0.0.1/live", "livestream?vhost=a.com")
	defer a.Leave()
	f.dialer.next(t)
	b := f.join(t, "rtmp://127.0.0.1/live", "livestream?vhost=b.com")
	defer b.Leave()
	f.dialer.next(t)

	if keys := f.hubKeys(); len(keys) != 2 || !slices.Contains(keys, "a.com/live/livestream") || !slices.Contains(keys, "b.com/live/livestream") {
		t.Fatalf("hub keys %v, want a.com/live/livestream and b.com/live/livestream", keys)
	}
	if _, streamURL := f.lb.PickArgsForCall(0); streamURL != "a.com/live/livestream" {
		t.Fatalf("picked the origin of %q, want a.com/live/livestream", streamURL)
	}
}

// The configured vhost replaces a vhost in the query too, for the hub key and
// the origin, and keeps the other parameters.
func TestEdgeHubs_VhostReplacesVhostInQuery(t *testing.T) {
	f := newEdgeHubsFixture(t, func(v *Hubs) { v.config.Vhost = "origin.example.com" })

	a := f.join(t, "rtmp://127.0.0.1:1935/live?vhost=a.com&app=x", "livestream?token=abc&domain=b.com")
	defer a.Leave()
	d := f.dialer.next(t)
	if d.req.TcUrl != "rtmp://origin.example.com:1935/live?app=x" || d.req.StreamName != "livestream?token=abc" {
		t.Fatalf("upstream got %v/%v, want rtmp://origin.example.com:1935/live?app=x/livestream?token=abc", d.req.TcUrl, d.req.StreamName)
	}

	b := f.join(t, "rtmp://127.0.0.1/live", "livestream?vhost=b.com")
	defer b.Leave()
	f.dialer.none(t)
	if keys := f.hubKeys(); len(keys) != 1 || keys[0] != "origin.example.com/live/livestream" {
		t.Fatalf("hub keys %v, want [origin.example.com/live/livestream]", keys)
	}
}
