// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"testing"
	"time"
	"unicode/utf8"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/report"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
)

const (
	// forwardRetryAfter is less than the 3s a forwarder waits before it
	// connects again, by the slack of a timer.
	forwardRetryAfter = 2500 * time.Millisecond
	// forwardNoRetry is longer than that wait, for a case that sees no retry.
	forwardNoRetry = 3500 * time.Millisecond
)

// A refusal is how a destination says no to a publish, by an onStatus, while
// it keeps the connection open.
type refusal struct{ level, code, description string }

func (r refusal) send(p *rtmp.Publication) { p.Status(r.level, r.code, r.description) }

var (
	// nginx-rtmp, when the stream name is in use.
	refusedBadName = refusal{"error", "NetStream.Publish.BadName", "Already publishing"}
	// Node-Media-Server, when the sign is wrong, with a lower case publish.
	refusedUnauthorized = refusal{"error", "NetStream.publish.Unauthorized", "Authorization required."}
	// nginx-rtmp, when it can't open the recording: it still serves the stream.
	recordFailed = refusal{"error", "NetStream.Record.Failed", "Record failed"}
)

// refuseFirst refuses the first publish of a stream and accepts the others.
func refuseFirst(r refusal) func(p *rtmp.Publication) {
	return func(p *rtmp.Publication) {
		if p.Index == 0 {
			r.send(p)
			return
		}
		p.Accept()
	}
}

// TestTimer_Forward_Refused checks a forward whose destination, a scripted
// RTMP server, refuses the publish and keeps the connection open: SRS closes
// the connection, the forward is retrying, and it publishes again after 3s
// until the destination accepts. One origin forwards by destination, and one
// by a backend.
func TestTimer_Forward_Refused(t *testing.T) {
	t.Parallel()
	dest, err := rtmp.NewServer()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(dest.Close)
	good := forwardDest1(t)
	byDest := server.Group(t, server.WithForward(forwardServerConfig(), server.Forward{Destinations: []string{dest.Addr()}}))
	cfg := forwardServerConfig()
	cfg.ForwardBackend = true
	byBackend := server.Group(t, cfg)
	urlOf := func(path string) string { return "rtmp://" + dest.Addr() + "/" + path }

	// NameInUse and Unauthorized refuse the first publish, each as a real
	// server does.
	for _, tc := range []struct {
		name string
		r    refusal
	}{
		{"NameInUse", refusedBadName},
		{"Unauthorized", refusedUnauthorized},
	} {
		check.Case(t, tc.name, check.Timer, func(c *check.C) {
			stream := streamName(c)
			dest.Script(stream, refuseFirst(tc.r))
			streamID := publishRefused(c, byDest, stream)
			checkRefusedThenForwarded(c, byDest, dest, streamID, stream, urlOf("live/"+stream))
		})
	}

	// The texts refuse the publish with a description that JSON can't have as
	// is: the API still answers JSON in UTF-8, with the reason.
	for _, tc := range []struct{ name, description, want string }{
		{"TextWithQuotes", "\"a\\b\"\r\n in use", "\"a\\b\"\r\n in use"},
		{"TextWithControlBytes", "in\x01 use\x1f", "in\x01 use\x1f"},
		{"TextInUtf8", "视频 in use", "视频 in use"},
		{"TextInGbk", "\xc1\xf7 in use", "?? in use"},
	} {
		check.Case(t, tc.name, check.Timer, func(c *check.C) {
			stream := streamName(c)
			dest.Script(stream, refusal{"error", "NetStream.Publish.BadName", tc.description}.send)
			streamID := publishRefused(c, byDest, stream)
			waitPublications(c, dest, stream, 1)

			var r apiReply
			c.Check(until(check.Scaled(time.Second), func() bool {
				r = apiFetch(c, byDest, "/api/v1/forwards/?stream="+streamID)
				return bytes.Contains(r.body, []byte("PublishRefused"))
			}), "no refusal in %q", r.body)

			c.Check(utf8.Valid(r.body), "the answer is not UTF-8: %q", r.body)
			var v struct{ Forwards []struct{ Msg string } }
			c.Must(json.Unmarshal(r.body, &v), fmt.Sprintf("parse %q", r.body))
			if len(v.Forwards) != 1 {
				c.Fatalf("%d forwards, want 1", len(v.Forwards))
			}
			c.Check(strings.HasSuffix(v.Forwards[0].Msg, "description="+tc.want), "msg %q, want the description %q", v.Forwards[0].Msg, tc.want)
		})
	}

	// Backend refuses the first publish of the URL a backend answered.
	check.Case(t, "Backend", check.Timer, func(c *check.C) {
		stream := streamName(c)
		url := urlOf("live2/" + stream + "-to?token=t1")
		byBackend.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, forwardTo(url))
		dest.Script(stream+"-to", refuseFirst(refusedBadName))
		streamID := publishRefused(c, byBackend, stream)
		checkRefusedThenForwarded(c, byBackend, dest, streamID, stream+"-to", url)
	})

	// WhileForwarding accepts the first publish and refuses it once media
	// came, such as a login check that is slow or a stream it ends.
	check.Case(t, "WhileForwarding", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, func(p *rtmp.Publication) {
			p.Accept()
			if p.Index == 0 {
				until(check.Scaled(3*time.Second), func() bool { return len(p.Tags()) >= 10 })
				refusedBadName.send(p)
			}
		})
		streamID := publishRefused(c, byDest, stream)
		checkRefusedThenForwarded(c, byDest, dest, streamID, stream, urlOf("live/"+stream))
		n := len(dest.Publications(stream)[0].Tags())
		c.Check(n >= 10, "%d tags of the first publish, want at least 10 before its refusal", n)
	})

	// OtherStatuses accepts the publish, then sends an error about something
	// else and a notice about the publish: the forward goes on, on the same
	// connection.
	check.Case(t, "OtherStatuses", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, func(p *rtmp.Publication) {
			p.Accept()
			recordFailed.send(p)
			p.Status("status", "NetStream.Publish.Idle", "Idle")
		})
		streamID := publishRefused(c, byDest, stream)
		first := waitPublications(c, dest, stream, 1)[0]
		time.Sleep(forwardNoRetry)

		c.Check(first.ClosedAt().IsZero(), "SRS closed the connection, want it open")
		c.CheckEqual(len(dest.Publications(stream)), 1, "publishes")
		waitForwards(c, byDest, streamID, []string{urlOf("live/" + stream)}, "forwarding", check.Scaled(100*time.Millisecond))
		n := len(first.Tags())
		c.Check(until(check.Scaled(time.Second), func() bool { return len(first.Tags()) > n }), "no media after %d tags", n)
	})

	// OneOfTwo always refuses, while another destination gets the stream: its
	// forward and its player see nothing of the retries.
	check.Case(t, "OneOfTwo", check.Timer, func(c *check.C) {
		stream := streamName(c)
		goodURL := forwardURL(good, "live/"+stream)
		byBackend.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, forwardTo(urlOf("live/"+stream), goodURL))
		dest.Script(stream, refusedBadName.send)
		streamID := publishRefused(c, byBackend, stream)
		goodForward := func() map[string]any {
			for _, f := range forwardsOf(c, byBackend, streamID) {
				if u, _ := f["url"].(string); forwardURLIs(u, goodURL) {
					return f
				}
			}
			return nil
		}
		waitHook(c, good, "on_publish", stream)
		c.Must(waitState(goodForward, "forwarding"), "the other forward")
		before := goodForward()

		player := playerOf(c, goodURL)
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, check.Scaled(2*time.Second)), "play the other destination")
		waitPublications(c, dest, stream, 2)
		frames := a.Report.Video.Frames
		c.Must(readUntil(player, &a, report.Until{VideoFrames: frames + 25}, check.Scaled(2*time.Second)), "play it on after a retry")
		checkPlayed(c, &a.Report, "h264", "aac")

		after := goodForward()
		for _, k := range []string{"id", "state", "state_at", "err", "msg"} {
			c.CheckEqual(after[k], before[k], "the other forward's "+k)
		}
		c.CheckEqual(len(good.Hooks.Requests(mock.Match{Action: "on_publish", Stream: stream})), 1, "publishes to the other destination")
	})

	// KickWhileRetrying deletes the publisher while the refused forward waits:
	// the forward goes with it, and never publishes again.
	check.Case(t, "KickWhileRetrying", check.Timer, func(c *check.C) {
		stream := streamName(c)
		dest.Script(stream, refusedBadName.send)
		streamID := publishRefused(c, byDest, stream)
		waitForwards(c, byDest, streamID, []string{urlOf("live/" + stream)}, "retrying", check.Scaled(time.Second))

		checkKicked(c, apiKick(c, byDest, waitHook(c, byDest, "on_publish", stream).Field("client_id")))
		waitHook(c, byDest, "on_unpublish", stream)
		c.Check(len(forwardsOf(c, byDest, streamID)) == 0, "forwards after the kick, want none")
		time.Sleep(forwardNoRetry)
		c.CheckEqual(len(dest.Publications(stream)), 1, "publishes to the destination")
	})
}

// publishRefused publishes H.264/AAC on live/stream, not waiting for its
// forwards as publishForwarded does, since one is refused, and returns the
// stream's id.
func publishRefused(c *check.C, srs *server.Server, stream string) string {
	c.Helper()
	_, _, streamID := publishRTMP(c, srs, stream, media.H264HighAAC)
	return streamID
}

// waitPublications waits until a stream has n publishes on the destination,
// the time of a retry for each after the first.
func waitPublications(c *check.C, dest *rtmp.Server, stream string, n int) []*rtmp.Publication {
	c.Helper()
	d := check.Scaled(time.Second) + time.Duration(n-1)*3*time.Second
	c.Check(until(d, func() bool { return len(dest.Publications(stream)) >= n }), "%d publishes of %s in %v, want %d", len(dest.Publications(stream)), stream, d, n)
	ps := dest.Publications(stream)
	if len(ps) < n {
		c.Fatalf("no publish %d of %s", n, stream)
	}
	return ps
}

// waitState waits until a forward is in the state.
func waitState(forward func() map[string]any, state string) error {
	var got any
	if until(check.Scaled(time.Second), func() bool { got = forward()["state"]; return got == state }) {
		return nil
	}
	return fmt.Errorf("state %v, want %s", got, state)
}

// checkRefusedThenForwarded checks a stream whose first publish the
// destination refuses: SRS closes that connection at once, the forward is
// retrying, and with the same id it publishes again 3s later, and forwards
// the stream from its headers and a keyframe.
func checkRefusedThenForwarded(c *check.C, srs *server.Server, dest *rtmp.Server, streamID, stream, url string) {
	c.Helper()
	first := waitPublications(c, dest, stream, 1)[0]
	if !until(check.Scaled(2*time.Second), func() bool { return !first.ClosedAt().IsZero() }) {
		c.Fatalf("SRS keeps the refused connection open, forwards %v", forwardsOf(c, srs, streamID))
	}
	retrying := waitForwards(c, srs, streamID, []string{url}, "retrying", check.Scaled(500*time.Millisecond))

	checkForwardError(c, retrying[0], 2058, "code=2058(PublishRefused) : ")

	second := waitPublications(c, dest, stream, 2)[1]
	wait := second.At.Sub(first.ClosedAt())
	c.Check(wait >= forwardRetryAfter, "the next publish is %v after the close, want 3s", wait)
	forwarding := waitForwards(c, srs, streamID, []string{url}, "forwarding", check.Scaled(500*time.Millisecond))
	c.CheckEqual(ids(forwarding), ids(retrying), "the forward's id after the retry")
	checkForwardError(c, forwarding[0], 0, "Success")

	ctx, cancel := context.WithTimeout(context.Background(), check.Scaled(2500*time.Millisecond))
	defer cancel()
	r, err := receivedUntil(ctx, second, playedUntil)
	c.Must(err, "the media of the accepted publish")
	checkPlayed(c, r, "h264", "aac")
	c.CheckEqual(r.Metadata, 1, "metadata messages")
	c.CheckEqual(r.Video.LeadingFrames, 0, "video frames before the first keyframe")
}

// receivedUntil analyzes what a publish sent the destination, until u.
func receivedUntil(ctx context.Context, p *rtmp.Publication, u report.Until) (*report.Report, error) {
	var a flv.Analyzer
	for n := 0; ; n++ {
		for len(p.Tags()) <= n {
			select {
			case <-ctx.Done():
				return nil, ctx.Err()
			case <-time.After(10 * time.Millisecond):
			}
		}
		if err := a.Add(p.Tags()[n]); err != nil {
			return nil, err
		}
		if u.Done(&a.Report) {
			return &a.Report, nil
		}
	}
}
