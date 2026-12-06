package main

import (
	"strings"
	"testing"
	"time"
)

// A player scenario's RTMP publisher can publish at another server than the
// one its players play, such as the origin behind an edge, so the measured
// edge pulls the stream as it does for real viewers.
func TestParseCommand_PublishAddr(t *testing.T) {
	got, err := parseCommand([]string{"run", "-scenario", "rtmp-rtmp", "-mode", "hold", "-publish-addr", "127.0.0.1:19351"})
	if err != nil {
		t.Fatal(err)
	}
	if got.publishAddr != "127.0.0.1:19351" {
		t.Errorf("publishAddr = %q, want 127.0.0.1:19351", got.publishAddr)
	}

	refused := []struct {
		args []string
		err  string
	}{
		// Only the parent's RTMP publisher dials it.
		{[]string{"run", "-scenario", "whip-whep", "-publish-addr", "127.0.0.1:19351"}, "publish-addr"},
		{[]string{"run", "-scenario", "srt-srt", "-publish-addr", "127.0.0.1:19351"}, "publish-addr"},
		// The publishers of these scenarios are the workers' own clients.
		{[]string{"run", "-scenario", "rtmp-pub", "-publish-addr", "127.0.0.1:19351"}, "publish-addr"},
		{[]string{"run", "-scenario", "many-streams", "-publish-addr", "127.0.0.1:19351"}, "publish-addr"},
		{[]string{"run", "-scenario", "rtmp-rtmp", "-no-publisher", "-publish-addr", "127.0.0.1:19351"}, "publish-addr"},
		{[]string{"run", "-scenario", "rtmp-rtmp", "-publish-addr", "19351"}, "publish-addr"},
	}
	for _, tt := range refused {
		if _, err := parseCommand(tt.args); err == nil || !strings.Contains(err.Error(), tt.err) {
			t.Errorf("parseCommand(%q) error = %v, want %q", tt.args, err, tt.err)
		}
	}
}

// The step's publisher dials the given address, and the default stays SRS's
// RTMP port in the shared network namespace.
func TestStartStepStreams_PublishAddr(t *testing.T) {
	hub := &fakeRTMPHub{}
	addr := hub.listen(t, 0, false)

	streams, err := startStepStreams("rtmp", addr, "perf-addr", "", cbrLikeTags(), nil)
	if err != nil {
		t.Fatalf("publish at %s: %v", addr, err)
	}
	defer stopStreams(streams)

	c, err := dialRTMP(addr, "live")
	if err != nil {
		t.Fatal(err)
	}
	stop := make(chan struct{})
	defer close(stop)
	report := make(chan rtmpMessage, 64)
	go playRTMP(c, "perf-addr", stop, report)
	select {
	case m := <-report:
		if m.typeID != 8 && m.typeID != 9 {
			t.Errorf("player got message type %d, want media", m.typeID)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("a player at the publish address got no media")
	}
}
