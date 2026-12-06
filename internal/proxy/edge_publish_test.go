// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"errors"
	"io"
	"net"
	"slices"
	"testing"
	"time"

	"srsx/internal/edge"
	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/rtmp"
)

// The connect app the publisher's backend sends to the origin, and the stream
// URL it picks the origin of. The fake origin ends the backend after the
// connect app, so the proxy connection ends.
type edgeTestPublish struct {
	tcUrl     string
	streamURL string
}

func (v *edgeRTMPFixture) publish(t *testing.T, tcUrl, streamName string) *edgeTestPublish {
	t.Helper()
	backend := newBackendFixture(RTMPClientTypePublisher)
	pickOK(backend)
	got := v.publishTo(t, backend, true, tcUrl, streamName)
	if got == nil {
		t.Fatal("backend wrote no connect app")
	}
	return got
}

// Publishes through a proxy connection, with the edge on or off, to the
// backend, and returns its connect app, nil when it wrote none.
func (v *edgeRTMPFixture) publishTo(t *testing.T, backend *backendFixture, edge bool, tcUrl, streamName string) *edgeTestPublish {
	t.Helper()
	readMessageOK(backend.protocol)
	queueDecode(backend.protocol)

	rc := v.newConnection()
	if !edge {
		rc.edgeHubs = nil
	}
	rc.newBackend = func(clientType RTMPClientType) *rtmpClientToBackend {
		v.backendCalls.Add(1)
		if clientType != RTMPClientTypePublisher {
			t.Errorf("backend for a %v, want a publisher", clientType)
		}
		return backend.client
	}

	server, conn := net.Pipe()
	defer conn.Close()
	served := make(chan error, 1)
	go func() { served <- rc.serve(context.Background(), server) }()

	origin := &lbfakes.FakeOriginLoadBalancer{}
	origin.PickReturns(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}, nil)
	publisher := newRTMPClientToBackend(func(c *rtmpClientToBackend) {
		c.typ = RTMPClientTypePublisher
		c.loadBalancer = origin
		c.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
			return conn, nil
		}
	})
	conn.SetDeadline(time.Now().Add(edgeTestTimeout))
	go publisher.Connect(context.Background(), tcUrl, streamName)

	select {
	case err := <-served:
		if err == nil {
			t.Fatal("publisher with a failed backend ended with nil")
		}
	case <-time.After(edgeTestTimeout):
		t.Fatal("publisher connection did not end")
	}

	if n := backend.lb.PickCallCount(); n != 1 {
		t.Fatalf("publisher picked %v origins, want 1", n)
	}
	_, streamURL := backend.lb.PickArgsForCall(0)
	n := backend.protocol.WritePacketCallCount()
	if n == 0 {
		return nil
	}
	if n != 1 {
		t.Fatalf("backend wrote %v packets, want the connect app", n)
	}
	_, pkt, _ := backend.protocol.WritePacketArgsForCall(0)
	connectApp, ok := pkt.(*rtmp.ConnectAppPacket)
	if !ok {
		t.Fatalf("backend wrote %T, want the connect app", pkt)
	}
	return &edgeTestPublish{tcUrl: connectApp.TcUrl(), streamURL: streamURL}
}

// A publisher on the edge passes through to the origin of the stream URL the
// hub of its viewers picks, on the vhost the hub pulls, so the viewers play it.
func TestEdgeRTMPPublisher_ReachesTheOriginOfItsViewersHub(t *testing.T) {
	for _, c := range []struct {
		vhost, tcUrl, wantTcUrl, wantStreamURL string
	}{
		{"", "rtmp://edge.example.com:1935/live", "rtmp://edge.example.com:1935/live", "edge.example.com/live/livestream"},
		{"", "rtmp://127.0.0.1/live", "rtmp://127.0.0.1/live", "__defaultVhost__/live/livestream"},
		{"origin.example.com", "rtmp://edge.example.com:1935/live", "rtmp://origin.example.com:1935/live", "origin.example.com/live/livestream"},
		{"origin.example.com", "rtmp://127.0.0.1/live", "rtmp://origin.example.com/live", "origin.example.com/live/livestream"},
	} {
		f := newEdgeRTMPFixture(t, edge.WithConfig(edge.Config{GopCache: true, Protocol: "rtmp", Vhost: c.vhost}))

		got := f.publish(t, c.tcUrl, "livestream?token=abc")
		if got.tcUrl != c.wantTcUrl {
			t.Fatalf("vhost %q, client %v: origin got tcUrl %v, want %v", c.vhost, c.tcUrl, got.tcUrl, c.wantTcUrl)
		}
		if got.streamURL != c.wantStreamURL {
			t.Fatalf("vhost %q, client %v: publisher picked the origin of %q, want %q", c.vhost, c.tcUrl, got.streamURL, c.wantStreamURL)
		}
		// The publish never starts a hub.
		f.dialer.none(t)
		if n := f.hubCount(); n != 0 {
			t.Fatalf("vhost %q: publish made %v hubs, want 0", c.vhost, n)
		}

		viewer := f.join(t, c.tcUrl, "livestream")
		f.dialer.next(t)
		if _, hubStreamURL := f.lb.PickArgsForCall(0); hubStreamURL != got.streamURL {
			t.Fatalf("vhost %q: hub picked the origin of %q, publisher of %q", c.vhost, hubStreamURL, got.streamURL)
		}
		viewer.Leave()
		f.hubs.Close()
	}
}

// A publisher that names its vhost in the stream, as SRS allows with a vhost or
// domain parameter, still reaches the origin of the hub that pulls the
// configured vhost, as the viewers of the same stream do.
func TestEdgeRTMPPublisher_StreamVhostFollowsTheHub(t *testing.T) {
	for _, streamName := range []string{"livestream?vhost=a.com", "livestream?domain=a.com&token=abc"} {
		f := newEdgeRTMPFixture(t, edge.WithConfig(edge.Config{GopCache: true, Protocol: "rtmp", Vhost: "origin.example.com"}))

		got := f.publish(t, "rtmp://127.0.0.1/live", streamName)
		if got.streamURL != "origin.example.com/live/livestream" {
			t.Fatalf("stream %q: publisher picked the origin of %q, want %q", streamName, got.streamURL, "origin.example.com/live/livestream")
		}

		viewer := f.join(t, "rtmp://127.0.0.1/live", streamName)
		f.dialer.next(t)
		if _, hubStreamURL := f.lb.PickArgsForCall(0); hubStreamURL != got.streamURL {
			t.Fatalf("stream %q: hub picked the origin of %q, publisher of %q", streamName, hubStreamURL, got.streamURL)
		}
		viewer.Leave()
		f.hubs.Close()
	}
}

// Makes the backend's dial refuse the origins of the down IPs, as an origin
// that is down, and returns the IPs it dialed, in order.
func dialDown(backend *backendFixture, down ...string) *[]string {
	var dials []string
	backend.client.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
		dials = append(dials, ip)
		if slices.Contains(down, ip) {
			return nil, errors.New("connection refused")
		}
		return backend.conn, nil
	}
	return &dials
}

// A publisher on the edge whose origin cannot be dialed, such as one that is
// down within its TTL, publishes to the origin the load balancer re-picks
// without it, as the edge hub's pull does.
func TestEdgeRTMPPublisher_UnreachableOriginRepicks(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	backend := newBackendFixture(RTMPClientTypePublisher)
	down := &lb.OriginServer{IP: "10.0.0.1", RTMP: []string{"1935"}}
	backend.lb.PickReturns(down, nil)
	backend.lb.RepickReturns(&lb.OriginServer{IP: "10.0.0.2", RTMP: []string{"1935"}}, nil)
	dials := dialDown(backend, down.IP)

	if got := f.publishTo(t, backend, true, "rtmp://127.0.0.1/live", "livestream"); got == nil {
		t.Fatal("the re-picked origin got no connect app")
	}
	if want := []string{"10.0.0.1", "10.0.0.2"}; !slices.Equal(*dials, want) {
		t.Fatalf("dialed %v, want %v", *dials, want)
	}
	if n := backend.lb.RepickCallCount(); n != 1 {
		t.Fatalf("re-picked %v times, want 1", n)
	}
	if _, streamURL, failed := backend.lb.RepickArgsForCall(0); streamURL != "__defaultVhost__/live/livestream" || len(failed) != 1 || failed[0] != down {
		t.Fatalf("re-picked %v without %v, want %v without the down origin", streamURL, failed, "__defaultVhost__/live/livestream")
	}
}

// Two origins are down within their TTL: a publisher on the edge re-picks
// without both, and publishes to the third.
func TestEdgeRTMPPublisher_RepickExcludesEveryUnreachableOrigin(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	backend := newBackendFixture(RTMPClientTypePublisher)
	downA := &lb.OriginServer{IP: "10.0.0.1", ServerID: "a", RTMP: []string{"1935"}}
	downB := &lb.OriginServer{IP: "10.0.0.2", ServerID: "b", RTMP: []string{"1935"}}
	live := &lb.OriginServer{IP: "10.0.0.3", ServerID: "c", RTMP: []string{"1935"}}
	backend.lb.PickReturns(downA, nil)
	backend.lb.RepickStub = func(ctx context.Context, streamURL string, failed []*lb.OriginServer) (*lb.OriginServer, error) {
		for _, origin := range []*lb.OriginServer{downA, downB, live} {
			if !slices.Contains(failed, origin) {
				return origin, nil
			}
		}
		return nil, errors.New("no server available")
	}
	dials := dialDown(backend, downA.IP, downB.IP)

	if got := f.publishTo(t, backend, true, "rtmp://127.0.0.1/live", "livestream"); got == nil {
		t.Fatal("the live origin got no connect app")
	}
	if want := []string{"10.0.0.1", "10.0.0.2", "10.0.0.3"}; !slices.Equal(*dials, want) {
		t.Fatalf("dialed %v, want %v", *dials, want)
	}
	if _, _, failed := backend.lb.RepickArgsForCall(1); !slices.Equal(failed, []*lb.OriginServer{downA, downB}) {
		t.Fatalf("second re-pick without %v, want both down origins", failed)
	}
}

// Every origin is down: the publisher fails after it tried each once.
func TestEdgeRTMPPublisher_EveryOriginUnreachableFails(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	backend := newBackendFixture(RTMPClientTypePublisher)
	downA := &lb.OriginServer{IP: "10.0.0.1", ServerID: "a", RTMP: []string{"1935"}}
	downB := &lb.OriginServer{IP: "10.0.0.2", ServerID: "b", RTMP: []string{"1935"}}
	backend.lb.PickReturns(downA, nil)
	backend.lb.RepickStub = func(ctx context.Context, streamURL string, failed []*lb.OriginServer) (*lb.OriginServer, error) {
		for _, origin := range []*lb.OriginServer{downA, downB} {
			if !slices.Contains(failed, origin) {
				return origin, nil
			}
		}
		return nil, errors.New("no server available")
	}
	dials := dialDown(backend, downA.IP, downB.IP)

	if got := f.publishTo(t, backend, true, "rtmp://127.0.0.1/live", "livestream"); got != nil {
		t.Fatalf("a down origin got the connect app %+v", got)
	}
	if want := []string{"10.0.0.1", "10.0.0.2"}; !slices.Equal(*dials, want) {
		t.Fatalf("dialed %v, want %v", *dials, want)
	}
}

// A publisher on the edge whose origin answers and then refuses, such as an
// origin that already publishes the stream, keeps that origin: another one
// would take a second publisher of the stream.
func TestEdgeRTMPPublisher_RefusingOriginKeepsPick(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	backend := newBackendFixture(RTMPClientTypePublisher)
	pickOK(backend)
	dials := dialDown(backend)

	if got := f.publishTo(t, backend, true, "rtmp://127.0.0.1/live", "livestream"); got == nil {
		t.Fatal("the origin got no connect app")
	}
	if len(*dials) != 1 {
		t.Fatalf("dialed %v, want the picked origin once", *dials)
	}
	if n := backend.lb.RepickCallCount(); n != 0 {
		t.Fatalf("re-picked %v times after a refusal, want 0", n)
	}
}

// With the edge off a publisher whose origin cannot be dialed fails, as
// before the edge.
func TestRTMPPublisher_EdgeOffUnreachableOriginFails(t *testing.T) {
	f := newEdgeRTMPFixture(t)
	backend := newBackendFixture(RTMPClientTypePublisher)
	pickOK(backend)
	dials := dialDown(backend, "10.0.0.1")

	if got := f.publishTo(t, backend, false, "rtmp://127.0.0.1/live", "livestream"); got != nil {
		t.Fatalf("a down origin got the connect app %+v", got)
	}
	if len(*dials) != 1 {
		t.Fatalf("dialed %v, want the picked origin once", *dials)
	}
	if n := backend.lb.RepickCallCount(); n != 0 {
		t.Fatalf("re-picked %v times with the edge off, want 0", n)
	}
}
