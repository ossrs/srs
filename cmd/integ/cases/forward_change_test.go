// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"fmt"
	"net/http"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/report"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
	"srs-integ/internal/srt"
)

// forwardWait is how long a case waits for the forwards of a change to
// connect. SRS as the destination holds a stream until its on_unpublish is answered,
// and refuses a publish before that, which a forward sends again in 3s.
func forwardWait() time.Duration { return check.Scaled(5 * time.Second) }

// forwardChangeOwn is an origin like forwardChangeServer for one case.
func forwardChangeOwn(c *check.C) *server.Server {
	c.Helper()
	cfg := forwardServerConfig()
	cfg.ForwardBackend = true
	return server.Group(c, server.WithForward(cfg, server.Forward{}))
}

// forwardChangeDefault sets the default answer once, since the newest script of
// the mock wins over those of the cases.
var forwardChangeDefault sync.Once

// forwardChangeServer is the origin the groups of the change share. Its
// backend answers no URL but for the streams a case scripts.
func forwardChangeServer(t testing.TB) *server.Server {
	t.Helper()
	cfg := forwardServerConfig()
	cfg.ForwardBackend = true
	srs := server.Shared(t, "ForwardChange", server.WithForward(cfg, server.Forward{}))
	forwardChangeDefault.Do(func() { srs.Hooks.Script(mock.Match{Action: "on_forward"}, forwardTo()) })
	return srs
}

// scriptForwards sets the URLs the backend answers for a stream.
func scriptForwards(srs *server.Server, stream string, urls ...string) {
	srs.Hooks.Script(mock.Match{Action: "on_forward", Stream: stream}, forwardTo(urls...))
}

// changeTo posts a list, which SRS takes, and waits until the forwards are
// that list and all forward.
func changeTo(c *check.C, srs *server.Server, streamID string, urls ...string) []map[string]any {
	c.Helper()
	c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urls...)), 0, fmt.Sprintf("the code of the change to %v", urls))
	return waitForwards(c, srs, streamID, urls, "forwarding", forwardWait())
}

// publishesOf is the publishes of a stream a destination got.
func publishesOf(d *server.Server, stream string) []mock.Request {
	return d.Hooks.Requests(mock.Match{Action: "on_publish", Stream: stream})
}

// waitPublishes waits until a destination took n publishes of a stream, and
// returns them.
func waitPublishes(c *check.C, d *server.Server, stream string, n int) []mock.Request {
	c.Helper()
	if !until(forwardWait(), func() bool { return len(publishesOf(d, stream)) >= n }) {
		c.Fatalf("%d publishes of %s, want %d", len(publishesOf(d, stream)), stream, n)
	}
	return publishesOf(d, stream)
}

// forwardOf is the forward to a URL, or nil.
func forwardOf(fwds []map[string]any, url string) map[string]any {
	for _, f := range fwds {
		if u, _ := f["url"].(string); forwardURLIs(u, url) {
			return f
		}
	}
	return nil
}

// TestTimer_Forward_Change checks each use of POST /api/v1/forwards/ on a live
// stream: a list adds, removes and replaces forwards, and GET shows the result.
func TestTimer_Forward_Change(t *testing.T) {
	t.Parallel()
	d1, d2 := forwardDest1(t), forwardDest2(t)
	srs := forwardChangeServer(t)
	dest, err := rtmp.NewServer()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(dest.Close)

	// StartFromNone adds the first forward of a stream the backend forwards
	// nowhere, in the middle of the stream: the destination still gets the
	// metadata, both headers and a keyframe first.
	check.Case(t, "StartFromNone", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		playForwarded(c, srs, "live/"+stream)

		changeTo(c, srs, streamID, rtmpURL(d1, "live/"+stream))
		playForwarded(c, d1, "live/"+stream)
	})

	// StopAllThenStart sends the empty list: both forwards stop, while the
	// stream goes on for its player. A list then starts them again.
	check.Case(t, "StopAllThenStart", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a, b)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a, b})
		player := playerOf(c, rtmpURL(srs, "live/"+stream))
		var an flv.Analyzer
		c.Must(readUntil(player, &an, playedUntil, forwardWait()), "play the origin")

		changeTo(c, srs, streamID)
		waitHook(c, d1, "on_unpublish", stream+"-a")
		waitHook(c, d2, "on_unpublish", stream+"-b")
		changeTo(c, srs, streamID)
		published, _ := streamState(c, srs, "live/"+stream)
		c.Check(published, "the stream is not published after its forwards stopped")

		changeTo(c, srs, streamID, a, b)
		playForwarded(c, d1, "live/"+stream+"-a")
		playForwarded(c, d2, "live/"+stream+"-b")

		c.Must(readUntil(player, &an, report.Until{VideoFrames: an.Report.Video.Frames + 25}, forwardWait()), "play the origin on")
		checkPlayed(c, &an.Report, "h264", "aac")
	})

	// ReplaceAll sends a list with no URL of the one before.
	check.Case(t, "ReplaceAll", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{a})

		changeTo(c, srs, streamID, b)
		waitHook(c, d1, "on_unpublish", stream+"-a")
		playForwarded(c, d2, "live/"+stream+"-b")
	})

	// ChangeKey changes only the key of a URL. The destination has one
	// publisher per stream, so it takes the new one only after the old one
	// left.
	check.Case(t, "ChangeKey", check.Timer, func(c *check.C) {
		stream := streamName(c)
		to := rtmpURL(d1, "live/"+stream)
		scriptForwards(srs, stream, to+"?key=k1")
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{to + "?key=k1"})
		before := ids(forwardsOf(c, srs, streamID))

		after := changeTo(c, srs, streamID, to+"?key=k2")
		c.Check(ids(after)[0] != before[0], "the forward with the new key has the id %v of the old one", before)
		pubs := waitPublishes(c, d1, stream, 2)
		c.Check(strings.Contains(pubs[1].Field("param"), "key=k2"), "the param %q, want the new key", pubs[1].Field("param"))
		playForwarded(c, d1, "live/"+stream)
		checkForwardError(c, forwardsOf(c, srs, streamID)[0], 0, "Success")
	})

	// KeptForwardPlaysOn changes the other forwards again and again while
	// players watch the kept one and the origin: neither sees a gap.
	check.Case(t, "KeptForwardPlaysOn", check.Timer, func(c *check.C) {
		stream := streamName(c)
		kept := rtmpURL(d1, "live/"+stream+"-kept")
		x, y := rtmpURL(d2, "live/"+stream+"-x"), rtmpURL(d2, "live/"+stream+"-y")
		scriptForwards(srs, stream, kept)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, []string{kept})
		keptID := ids(forwardsOf(c, srs, streamID))[0]

		players := []*rtmp.Client{playerOf(c, kept), playerOf(c, rtmpURL(srs, "live/"+stream))}
		ans := make([]flv.Analyzer, len(players))
		for i, p := range players {
			c.Must(readUntil(p, &ans[i], playedUntil, forwardWait()), "play")
		}
		for _, urls := range [][]string{{kept, x}, {y, kept}, {x, kept, y}, {kept}} {
			fwds := changeTo(c, srs, streamID, urls...)
			c.Check(slices.Contains(ids(fwds), keptID), "the forwards %v, want the kept %s", fwds, keptID)
		}
		for i, p := range players {
			u := report.Until{VideoFrames: ans[i].Report.Video.Frames + 50}
			c.Must(readUntil(p, &ans[i], u, check.Scaled(4*time.Second)), "play on")
			checkPlayed(c, &ans[i].Report, "h264", "aac")
		}
		c.CheckEqual(len(waitPublishes(c, d1, stream+"-kept", 1)), 1, "publishes of the kept forward")
	})

	// EachListApplied sends a row of lists. After each, the forwards are
	// that list, and a URL that is in two lists in a row keeps its forward.
	check.Case(t, "EachListApplied", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		last := map[string]any{}
		for _, names := range []string{"a", "a b", "b a", "b c", "", "c", "a b c d", "d a", "d a", "b", ""} {
			var urls []string
			for _, n := range strings.Fields(names) {
				urls = append(urls, "rtmp://"+dest.Addr()+"/live/"+stream+"-"+n)
			}
			fwds := changeTo(c, srs, streamID, urls...)
			now := map[string]any{}
			for _, u := range urls {
				now[u] = forwardOf(fwds, u)["id"]
				if id, ok := last[u]; ok {
					c.CheckEqual(now[u], id, "the id of "+u+" in the list "+names)
				}
			}
			last = now

			for _, n := range []string{"a", "b", "c", "d"} {
				want := slices.Contains(strings.Fields(names), n)
				c.Check(until(forwardWait(), func() bool {
					open := 0
					for _, p := range dest.Publications(stream + "-" + n) {
						if p.ClosedAt().IsZero() {
							open++
						}
					}
					return open == map[bool]int{true: 1}[want]
				}), "the destination of %s in the list %q, want published %v", n, names, want)
			}
		}
		playForwarded(c, srs, "live/"+stream)
	})

	// QueryById gets a forward the API added by its id, and no longer once
	// the API removed it.
	check.Case(t, "QueryById", check.Timer, func(c *check.C) {
		stream := streamName(c)
		to := rtmpURL(d1, "live/"+stream)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		id := ids(changeTo(c, srs, streamID, to))[0]
		byID := object(c, apiObject(c, srs, "/api/v1/forwards/"+id), "forward")
		c.CheckEqual(byID["id"], id, "the id")
		c.CheckEqual(byID["stream"], streamID, "the stream")
		c.CheckEqual(byID["state"], "forwarding", "the state")

		changeTo(c, srs, streamID)
		c.CheckEqual(codeOf(apiFetch(c, srs, "/api/v1/forwards/"+id)), 2057, "the code of the removed forward")
	})

	// QueryPages adds 12 forwards: a GET lists 10 unless it has a count, and
	// its pages have each forward once.
	check.Case(t, "QueryPages", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		var urls []string
		for i := range 12 {
			urls = append(urls, rtmpURL(d1, fmt.Sprintf("live/%s-%d", stream, i)))
		}
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, urls...)), 0, "the code of the change")
		q := "?stream=" + streamID
		var all []map[string]any
		c.Check(until(forwardWait(), func() bool {
			all, _ = apiList(c, srs, "forwards", q+"&count=100")
			return forwardsMatch(all, urls, "forwarding")
		}), "forwards %v, want the 12", all)

		p1, total := apiList(c, srs, "forwards", q)
		c.CheckEqual(len(p1), 10, "forwards with no count")
		c.CheckEqual(total, 12, "total")
		p2, total := apiList(c, srs, "forwards", q+"&start=10")
		c.CheckEqual(len(p2), 2, "forwards from 10")
		c.CheckEqual(total, 12, "total from 10")
		got, want := append(ids(p1), ids(p2)...), ids(all)
		slices.Sort(got)
		slices.Sort(want)
		c.CheckEqual(got, want, "the ids of both pages")

		changeTo(c, srs, streamID, urls[11])
		_, total = apiList(c, srs, "forwards", q)
		c.CheckEqual(total, 1, "total after the change to one")
	})

	// TwoStreams changes one stream: the other's forwards stay. Each list is
	// only of its own stream.
	check.Case(t, "TwoStreams", check.Timer, func(c *check.C) {
		s1, s2 := streamName(c), streamName(c)
		a, b := rtmpURL(d1, "live/"+s1+"-a"), rtmpURL(d1, "live/"+s2+"-b")
		scriptForwards(srs, s1, a)
		scriptForwards(srs, s2, b)
		_, id1 := publishForwarded(c, srs, "live/"+s1, media.H264HighAAC, []string{a})
		_, id2 := publishForwarded(c, srs, "live/"+s2, media.H264HighAAC, []string{b})
		before := ids(forwardsOf(c, srs, id2))

		changeTo(c, srs, id1, a, rtmpURL(d2, "live/"+s1+"-c"))
		changeTo(c, srs, id1)
		c.CheckEqual(ids(waitForwards(c, srs, id2, []string{b}, "forwarding", forwardWait())), before, "the other stream's forwards")
		playForwarded(c, d1, "live/"+s2+"-b")
	})

	// MoveToOtherStream moves a destination from one live stream to another:
	// stop it on the first, then start it on the second.
	check.Case(t, "MoveToOtherStream", check.Timer, func(c *check.C) {
		s1, s2 := streamName(c), streamName(c)
		to := rtmpURL(d1, "live/"+s1+"-room")
		scriptForwards(srs, s1, to)
		_, id1 := publishForwarded(c, srs, "live/"+s1, media.H264HighAAC, []string{to})
		_, id2 := publishForwarded(c, srs, "live/"+s2, media.H264HighAAC, nil)

		changeTo(c, srs, id1)
		waitHook(c, d1, "on_unpublish", s1+"-room")
		changeTo(c, srs, id2, to)
		waitPublishes(c, d1, s1+"-room", 2)
		playForwarded(c, d1, "live/"+s1+"-room")
		checkForwardError(c, forwardsOf(c, srs, id2)[0], 0, "Success")
	})

	// OneWrongOfThree sends a list whose second server is down: only that
	// forward has an error. A list with the right URL then fixes it, and the
	// others never stop.
	check.Case(t, "OneWrongOfThree", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b, d := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b"), rtmpURL(d1, "live/"+stream+"-d")
		down := "rtmp://" + server.DownAddr(t) + "/live/" + stream + "-b"
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)

		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, a, down, d)), 0, "the code of the change")
		var fwds []map[string]any
		if !until(forwardWait(), func() bool {
			fwds = forwardsOf(c, srs, streamID)
			return len(fwds) == 3 && forwardOf(fwds, a)["state"] == "forwarding" &&
				forwardOf(fwds, d)["state"] == "forwarding" && forwardOf(fwds, down)["state"] == "retrying"
		}) {
			c.Fatalf("forwards %v, want the one to the server that is down retrying", fwds)
		}
		checkForwardError(c, forwardOf(fwds, down), 1018, "code=1018(")
		checkForwardError(c, forwardOf(fwds, a), 0, "Success")
		checkForwardError(c, forwardOf(fwds, d), 0, "Success")

		fixed := changeTo(c, srs, streamID, a, b, d)
		for _, u := range []string{a, b, d} {
			checkForwardError(c, forwardOf(fixed, u), 0, "Success")
		}
		c.CheckEqual(forwardOf(fixed, a)["id"], forwardOf(fwds, a)["id"], "the id of the first")
		c.CheckEqual(forwardOf(fixed, d)["id"], forwardOf(fwds, d)["id"], "the id of the third")
		playForwarded(c, d2, "live/"+stream+"-b")
	})

	// SameUrlTwice sends a URL three times in a list: it is one forward.
	check.Case(t, "SameUrlTwice", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, a, b, a, a)), 0, "the code of the change")
		waitForwards(c, srs, streamID, []string{a, b}, "forwarding", forwardWait())
		waitHook(c, d1, "on_publish", stream+"-a")
		time.Sleep(forwardNothing)
		c.CheckEqual(len(waitPublishes(c, d1, stream+"-a", 1)), 1, "publishes of the url")
	})

	// PublisherParams publishes with a query: a forward of the callback and
	// one of the API publish with the same params, those of their URL.
	check.Case(t, "PublisherParams", check.Timer, func(c *check.C) {
		stream := streamName(c)
		a, b := rtmpURL(d1, "live/"+stream+"-a?k=v"), rtmpURL(d1, "live/"+stream+"-b?k=v")
		scriptForwards(srs, stream, a)
		_, streamID := publishForwarded(c, srs, "live/"+stream+"?token=own", media.H264HighAAC, []string{a})
		changeTo(c, srs, streamID, a, b)
		pa, pb := waitHook(c, d1, "on_publish", stream+"-a"), waitHook(c, d1, "on_publish", stream+"-b")
		c.Check(strings.Contains(pa.Field("param"), "k=v"), "the param %q, want k=v", pa.Field("param"))
		c.CheckEqual(pb.Field("param"), pa.Field("param"), "the param of the API's forward")
	})

	// Hevc, AudioOnly and VideoOnly add a forward in the middle of a stream
	// of another codec or of one track.
	for _, tc := range []struct {
		name, file    string
		vcodec, audio string
		until         report.Until
	}{
		{"Hevc", media.HEVCAAC, "hevc", "aac", playedUntil},
		{"AudioOnly", media.AACOnly, "", "aac", report.Until{Metadata: true, AudioHeader: true, AudioFrames: 5}},
		{"VideoOnly", media.H264Only, "h264", "", report.Until{Metadata: true, VideoHeader: true, Keyframes: 1, VideoFrames: 5}},
	} {
		check.Case(t, tc.name, check.Timer, func(c *check.C) {
			stream := streamName(c)
			_, streamID := publishForwarded(c, srs, "live/"+stream, tc.file, nil)
			changeTo(c, srs, streamID, rtmpURL(d1, "live/"+stream))
			r := playUntil(c, rtmpURL(d1, "live/"+stream), tc.until)
			if tc.vcodec != "" {
				checkVideo(c, r, tc.vcodec)
			} else {
				c.Check(r.Video == nil, "video in an audio-only stream: %v", r)
			}
			if tc.audio != "" {
				checkAudio(c, r, tc.audio, 1)
			} else {
				c.Check(r.Audio == nil, "audio in a video-only stream: %v", r)
			}
		})
	}

	// HostName forwards to a host name, which most URLs of a platform have.
	check.Case(t, "HostName", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		to := "rtmp://localhost:" + port(d1) + "/live/" + stream
		before := changeTo(c, srs, streamID, to)
		c.CheckEqual(ids(changeTo(c, srs, streamID, to)), ids(before), "the forward after the same list")
		playForwarded(c, d1, "live/"+stream)
	})

	// QueryOnlyUrl forwards to a URL with an empty stream name and all in its
	// query, as some platforms give. The URL the API shows keeps the forward.
	check.Case(t, "QueryOnlyUrl", check.Timer, func(c *check.C) {
		stream := streamName(c)
		_, streamID := publishForwarded(c, srs, "live/"+stream, media.H264HighAAC, nil)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, "rtmp://"+dest.Addr()+"/live-bvc/?streamname="+stream+"&key=k1")), 0, "the code of the change")
		var fwds []map[string]any
		if !until(forwardWait(), func() bool {
			fwds = forwardsOf(c, srs, streamID)
			return len(fwds) == 1 && fwds[0]["state"] == "forwarding"
		}) {
			c.Fatalf("forwards %v, want one forwarding", fwds)
		}

		shown, _ := fwds[0]["url"].(string)
		c.Check(strings.Contains(shown, "streamname="+stream+"&key=k1"), "the url %q, want the query", shown)
		c.CheckEqual(codeOf(forwardChange(c, srs, streamID, shown)), 0, "the code of the shown url")
		c.CheckEqual(ids(forwardsOf(c, srs, streamID)), ids(fwds), "the forwards after the shown url")
	})
}

// TestTimer_Forward_ChangeAuth checks that the change needs the credentials of
// the HTTP API when it has them.
func TestTimer_Forward_ChangeAuth(t *testing.T) {
	t.Parallel()
	d := forwardDest1(t)
	cfg := forwardServerConfig()
	cfg.ForwardBackend = true
	cfg.APIAuth = &server.APIAuth{Type: "basic", Username: authUser, Password: authPassword}
	srs := server.Group(t, server.WithForward(cfg, server.Forward{}))

	check.Case(t, "NeedsCredentials", check.Timer, func(c *check.C) {
		stream := streamName(c)
		scriptForwards(srs, stream)
		startPublisher(c, rtmpURL(srs, "live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		streamID := waitHook(c, srs, "on_forward", stream).Field("stream_id")
		post := func(authorization string) apiReply {
			req, err := http.NewRequest(http.MethodPost, srs.APIURL("/api/v1/forwards/?stream="+streamID),
				strings.NewReader(`{"urls":["`+rtmpURL(d, "live/"+stream)+`"]}`))
			c.Must(err, "request")
			if authorization != "" {
				req.Header.Set("Authorization", authorization)
			}
			return apiDo(c, httpClient, req)
		}

		checkUnauthorized(c, post(""), "Basic", "no credentials")
		checkUnauthorized(c, post(basicOf(authUser, "wrong")), "Basic", "a wrong password")
		checkNoForward(c, d, stream, "a change with no credentials")

		c.Check(until(forwardWait(), func() bool { return codeOf(post(basicOf(authUser, authPassword))) == 0 }), "the change with the credentials fails")
		playForwarded(c, d, "live/"+stream)
	})
}

// TestTimer_Forward_ChangeProtocols changes the forwards of an SRT and a
// WebRTC publisher, whose media SRS converts to RTMP.
func TestTimer_Forward_ChangeProtocols(t *testing.T) {
	t.Parallel()
	d1, d2 := forwardDest1(t), forwardDest2(t)
	cfg := server.WithSRT(server.WithRTC(forwardServerConfig(), server.RTC{RTCToRTMP: true}), server.SRTOptions{})
	cfg.ForwardBackend = true
	srs := server.Group(t, server.WithForward(cfg, server.Forward{}))

	change := func(c *check.C, stream string, publish func()) {
		a, b := rtmpURL(d1, "live/"+stream+"-a"), rtmpURL(d2, "live/"+stream+"-b")
		scriptForwards(srs, stream, a)
		publish()
		streamID := waitHook(c, srs, "on_forward", stream).Field("stream_id")
		c.CheckEqual(streamID, waitHook(c, srs, "on_publish", stream).Field("stream_id"), "the stream_id of on_forward")
		before := waitForwards(c, srs, streamID, []string{a}, "forwarding", forwardWait())

		after := changeTo(c, srs, streamID, a, b)
		c.CheckEqual(forwardOf(after, a)["id"], before[0]["id"], "the id of the first")
		for _, u := range []string{a, b} {
			r := playUntil(c, u, report.Until{VideoHeader: true, AudioHeader: true, Keyframes: 1, VideoFrames: 5})
			c.CheckEqual(r.Video.Codec, "h264", "video codec")
			c.CheckEqual(r.Audio.Codec, "aac", "audio codec")
		}
		changeTo(c, srs, streamID, b)
		waitHook(c, d1, "on_unpublish", stream+"-a")
		changeTo(c, srs, streamID)
		waitHook(c, d2, "on_unpublish", stream+"-b")
		c.CheckEqual(len(srs.Hooks.Requests(mock.Match{Action: "on_unpublish", Stream: stream})), 0, "unpublishes of the stream")
	}

	check.Case(t, "Srt", check.Timer, func(c *check.C) {
		stream := streamName(c)
		change(c, stream, func() {
			startSRTPublisher(c, srs, srt.Options{StreamID: srtID("live/"+stream, "publish")}, media.H264HighAACTS)
		})
	})

	check.Case(t, "Whip", check.Timer, func(c *check.C) {
		stream := streamName(c)
		change(c, stream, func() {
			whipSend(c, whipPublish(c, srs, stream, whipH264Opus), whipH264Opus.samples(c), whipLead)
		})
	})

	// SrtKickAndLists and WhipKickAndLists kick the publisher while lists are on
	// their way: then no forward is left.
	forwardRaceProtocols(t, srs, d1)
}
