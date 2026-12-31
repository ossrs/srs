// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package rtmp

import (
	"bytes"
	"context"
	"errors"
	"testing"
	"time"

	"srs-integ/internal/media"
)

func newServer(t *testing.T) *Server {
	t.Helper()
	s, err := NewServer()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(s.Close)
	return s
}

func publishTo(t *testing.T, s *Server, path string) (*Client, error) {
	t.Helper()
	c := dial(t, "rtmp://"+s.Addr()+"/live/"+path, nil)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_, err := c.Publish(ctx, FMLE)
	return c, err
}

func waitUntil(t *testing.T, what string, ok func() bool) {
	t.Helper()
	for deadline := time.Now().Add(2 * time.Second); !ok(); time.Sleep(5 * time.Millisecond) {
		if time.Now().After(deadline) {
			t.Fatalf("timeout waiting for %v", what)
		}
	}
}

func TestServerRecordsPublish(t *testing.T) {
	s := newServer(t)
	c, err := publishTo(t, s, "a?token=1")
	if err != nil {
		t.Fatal(err)
	}
	video := &media.FLVTag{Type: media.TagVideo, Timestamp: 40, Data: bytes.Repeat([]byte{0x17}, 9000)}
	audio := &media.FLVTag{Type: media.TagAudio, Timestamp: 50, Data: []byte{0xaf, 1, 2}}
	for _, tag := range []*media.FLVTag{video, audio} {
		if err := c.WriteTag(tag); err != nil {
			t.Fatal(err)
		}
	}

	ps := s.Publications("a")
	if len(ps) != 1 || ps[0].Index != 0 || ps[0].At.IsZero() {
		t.Fatalf("publications %v", ps)
	}
	p := ps[0]
	waitUntil(t, "two tags", func() bool { return len(p.Tags()) == 2 })
	for i, want := range []*media.FLVTag{video, audio} {
		got := p.Tags()[i]
		if got.Type != want.Type || got.Timestamp != want.Timestamp || !bytes.Equal(got.Data, want.Data) {
			t.Errorf("tag %d: type %v at %v of %d bytes", i, got.Type, got.Timestamp, len(got.Data))
		}
	}

	if !p.ClosedAt().IsZero() {
		t.Error("closed while the client is connected")
	}
	c.Close()
	waitUntil(t, "the close", func() bool { return !p.ClosedAt().IsZero() })
	if len(s.Publications("b")) != 0 {
		t.Error("a publish of another stream")
	}
}

func TestServerScript(t *testing.T) {
	s := newServer(t)
	s.Script("busy", func(p *Publication) {
		if p.Index == 0 {
			p.Status("error", "NetStream.Publish.BadName", "Already publishing")
			return
		}
		p.Accept()
	})

	_, err := publishTo(t, s, "busy")
	var refused *StatusError
	if !errors.As(err, &refused) || refused.Status.Code != "NetStream.Publish.BadName" || refused.Status.Level != "error" {
		t.Fatalf("the first publish: %v, want BadName", err)
	}
	if p := s.Publications("busy")[0]; !p.ClosedAt().IsZero() {
		t.Error("the server closed the refused publish")
	}
	if _, err := publishTo(t, s, "busy"); err != nil {
		t.Errorf("the second publish: %v", err)
	}
	if _, err := publishTo(t, s, "free"); err != nil {
		t.Errorf("another stream: %v", err)
	}
}
