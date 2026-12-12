// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"
	"errors"
	"strings"
	"sync"
	"testing"
	"time"

	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
)

// An origin that checks each play's token, as an on_play hook does: it refuses
// every request but token=good, and records the requests it got.
type edgeTestAuthOrigin struct {
	lock   sync.Mutex
	played []string
	media  *Message
}

func (v *edgeTestAuthOrigin) dial(ctx context.Context, req *PlayRequest, origin *lb.OriginServer) (upstream, error) {
	v.lock.Lock()
	v.played = append(v.played, req.StreamName)
	v.lock.Unlock()
	if !strings.Contains(req.StreamName, "token=good") {
		return nil, errors.New("origin refused the play, on_play denied")
	}
	up := newFakeEdgeUpstream()
	up.messages <- v.media
	return up, nil
}

func (v *edgeTestAuthOrigin) requests() []string {
	v.lock.Lock()
	defer v.lock.Unlock()
	return append([]string(nil), v.played...)
}

func newEdgeTestAuthHubs(t *testing.T, origin *edgeTestAuthOrigin) *Hubs {
	t.Helper()
	fakeLB := &lbfakes.FakeOriginLoadBalancer{}
	fakeLB.PickReturns(edgeTestOriginA, nil)
	fakeLB.RepickReturns(edgeTestOriginA, nil)
	hubs := NewHubs(context.Background(), fakeLB, func(v *Hubs) {
		v.dial = origin.dial
		v.retryInterval = 10 * time.Millisecond
		v.retryTimeout = 2 * time.Second
	})
	t.Cleanup(func() { hubs.Close() })
	return hubs
}

func edgeTestJoinStream(t *testing.T, hubs *Hubs, streamName string) *Viewer {
	t.Helper()
	viewer, err := hubs.Join(context.Background(), &PlayRequest{TcUrl: "rtmp://127.0.0.1/live", StreamName: streamName})
	if err != nil {
		t.Fatalf("join %v: %+v", streamName, err)
	}
	t.Cleanup(viewer.Leave)
	return viewer
}

// The hub plays the request of the viewer that started it, for every attempt.
// The hub does not check viewers, the proxy's hooks do before a viewer joins: a
// later viewer's token is never sent to the origin, so when the origin refuses
// the first viewer's token, every viewer of the stream is closed at the retry
// timeout.
func TestEdgeHubs_PullsWithFirstViewerRequest(t *testing.T) {
	origin := &edgeTestAuthOrigin{media: edgeTestVideo(40, 0x17, 0x01)}
	hubs := newEdgeTestAuthHubs(t, origin)

	x := edgeTestJoinStream(t, hubs, "livestream?token=bad")
	y := edgeTestJoinStream(t, hubs, "livestream?token=good")

	for _, viewer := range []*Viewer{x, y} {
		if err := edgeTestReadError(t, viewer); err == nil {
			t.Fatal("viewer not closed with an error")
		}
	}
	got := origin.requests()
	if len(got) < 2 {
		t.Fatalf("the origin got %v, want the hub to retry", got)
	}
	for _, req := range got {
		if req != "livestream?token=bad" {
			t.Fatalf("the origin got %v, want only the first viewer's livestream?token=bad", got)
		}
	}
}
