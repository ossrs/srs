// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"strconv"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/report"
	"srs-integ/internal/server"
)

// The proxy edge cases run the Go proxy, srs-proxy, with its edge on
// (PROXY_EDGE=on) between the clients and SRS origins: for each stream it
// pulls once from the origin its load balancer picks and fans the stream out
// to every RTMP and HTTP-FLV viewer, and passes publishers through to the
// origin.

// proxyEdgeLinger is how long the proxy edge keeps a stream's pull after its
// last viewer leaves, its PROXY_EDGE_LINGER, shorter than the default for the
// Timer limit.
const proxyEdgeLinger = 3 * time.Second

// proxyEdgeRetry is how long the proxy edge waits after a failed pull before
// it picks an origin again.
const proxyEdgeRetry = time.Second

// proxyEdgeOriginConfig is an origin of the proxy edge: RTMP, the API, the
// HTTP server with every stream as HTTP-FLV at /[app]/[stream].flv, which the
// edge pulls from with the protocol flv, every hook on its own mock, and the
// lowest play latency.
func proxyEdgeOriginConfig() server.Config {
	cfg := server.PlayConfig(server.Play{})
	cfg.Listeners = append(cfg.Listeners, server.HTTPServer)
	cfg.Env["SRS_VHOST_HTTP_REMUX_ENABLED"] = "on"
	cfg.Env["SRS_VHOST_HTTP_REMUX_MOUNT"] = "[vhost]/[app]/[stream].flv"
	cfg.Hooks = true
	return cfg
}

// startProxyEdge starts a proxy with its edge on and the env, for a group.
func startProxyEdge(t *testing.T, name string, env map[string]string) *proxyServer {
	t.Helper()
	vars := map[string]string{"PROXY_EDGE": "on", "PROXY_EDGE_LINGER": proxyEdgeLinger.String()}
	for k, v := range env {
		vars[k] = v
	}
	return startProxy(t, proxyBinary(t), name, vars)
}

// proxyEdgeGroup starts an origin and a proxy edge with the env, the origin
// registered, for a group.
func proxyEdgeGroup(t *testing.T, env map[string]string) (*server.Server, *proxyServer) {
	t.Helper()
	origin := server.Group(t, proxyEdgeOriginConfig())
	edge := startProxyEdge(t, "edge", env)
	edge.register(t, origin, "origin")
	return origin, edge
}

// proxyEdgePlayed plays a path on the proxy edge over RTMP until it plays,
// and checks it is the H.264/AAC test file.
func proxyEdgePlayed(c *check.C, edge *proxyServer, path string) *report.Report {
	c.Helper()
	r := playUntil(c, edge.rtmpURL(path), playedUntil)
	checkPlayed(c, r, "h264", "aac")
	return r
}

// originPlays is the number of on_play hooks of a stream on an origin: the
// pulls of the proxy edge.
func originPlays(origin *server.Server, stream string) int {
	return len(origin.Hooks.Requests(mock.Match{Action: "on_play", Stream: stream}))
}

// TestProxyEdge_Rtmp checks the proxy edge with one origin, pulling over
// RTMP, the default protocol: each stream a viewer asks the edge for,
// published on the origin, plays on the edge from one pull, and each stream
// published to the edge goes to the origin.
func TestProxyEdge_Rtmp(t *testing.T) {
	t.Parallel()
	origin, edge := proxyEdgeGroup(t, nil)
	proxyEdgePullCases(t, origin, edge, false)
	proxyEdgePushCases(t, origin, edge)
}

// TestProxyEdge_Flv checks the proxy edge pulling from the origin over
// HTTP-FLV (PROXY_EDGE_PROTOCOL=flv), from the origin's HTTP server: the pull
// cases of RTMP.
func TestProxyEdge_Flv(t *testing.T) {
	t.Parallel()
	origin, edge := proxyEdgeGroup(t, map[string]string{"PROXY_EDGE_PROTOCOL": "flv"})
	proxyEdgePullCases(t, origin, edge, true)
}

// proxyEdgePullCases adds the cases of a proxy edge that pulls the streams of
// origin, over HTTP-FLV when flvPull.
func proxyEdgePullCases(t *testing.T, origin *server.Server, edge *proxyServer, flvPull bool) {
	// RtmpPlay plays a stream published on the origin from the edge over
	// RTMP: the viewer gets it as it was published.
	check.Case(t, "RtmpPlay", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		proxyEdgePlayed(c, edge, "live/"+stream)
	})

	// HttpFlvPlay plays it from the edge over HTTP-FLV.
	check.Case(t, "HttpFlvPlay", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		checkPlayed(c, readHTTPFlv(c, proxyFlvPlayer(c, edge, "live/"+stream+".flv"), playedUntil), "h264", "aac")
	})

	// Hevc pulls HEVC over enhanced RTMP: the edge's viewer gets HEVC.
	check.Case(t, "Hevc", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.HEVCAAC)
		r := playUntil(c, edge.rtmpURL("live/"+stream), playedUntil)
		checkPlayed(c, r, "hevc", "aac")
	})

	// LatePlayer plays from the edge, then a second viewer joins while the
	// first plays: the second starts at a keyframe with both sequence
	// headers, from the edge's GOP cache, and the edge pulls the stream from
	// the origin once for both.
	check.Case(t, "LatePlayer", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		first := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(first, &a, playedUntil, 2*time.Second), "the first viewer")

		time.Sleep(200 * time.Millisecond)
		r := proxyEdgePlayed(c, edge, "live/"+stream)
		c.CheckEqual(r.Video.LeadingFrames, 0, "frames before the late viewer's first keyframe")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
	})

	// HttpFlvJoinsRtmpPull plays from the edge over RTMP, then over HTTP-FLV:
	// the HTTP-FLV viewer joins the RTMP viewer's pull, from a keyframe, and
	// the origin has one player.
	check.Case(t, "HttpFlvJoinsRtmpPull", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		first := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(first, &a, playedUntil, 2*time.Second), "the RTMP viewer")

		r := readHTTPFlv(c, proxyFlvPlayer(c, edge, "live/"+stream+".flv"), playedUntil)
		checkPlayed(c, r, "h264", "aac")
		c.CheckEqual(r.Video.LeadingFrames, 0, "frames before the HTTP-FLV viewer's first keyframe")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
	})

	// ParamToOrigin plays with a query: the edge asks the origin for the
	// stream with it, so the origin's on_play has the viewer's param.
	check.Case(t, "ParamToOrigin", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		proxyEdgePlayed(c, edge, "live/"+stream+"?token=abc")
		h := waitHook(c, origin, "on_play", stream)
		c.CheckEqual(h.Field("param"), "?token=abc", "the origin's on_play param")
	})

	// PlayBeforePublish plays from the edge before the stream is published
	// on the origin: the edge's pull waits at the origin, and the viewer
	// gets the stream once it is published.
	check.Case(t, "PlayBeforePublish", check.Normal, func(c *check.C) {
		stream := streamName(c)
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		waitHook(c, origin, "on_play", stream)
		startPublisher(c, rtmpURL(origin, "live/"+stream), media.Path(c, media.H264HighAAC), 0)

		checkPlayedBeforePublish(c, player, flvPull)
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
	})

	// HttpFlvPlayBeforePublish is PlayBeforePublish with an HTTP-FLV viewer
	// of the edge: it starts the edge's pull as an RTMP viewer does. With
	// nothing cached, the edge's FLV header has both the audio and the video
	// flag.
	check.Case(t, "HttpFlvPlayBeforePublish", check.Normal, func(c *check.C) {
		stream := streamName(c)
		p := proxyFlvPlayer(c, edge, "live/"+stream+".flv")
		waitHook(c, origin, "on_play", stream)
		startPublisher(c, rtmpURL(origin, "live/"+stream), media.Path(c, media.H264HighAAC), 0)

		checkPlayedBeforePublish(c, p, flvPull)
		hasAudio, hasVideo, err := p.Header()
		c.Must(err, "the FLV header")
		c.Check(hasAudio && hasVideo, "the FLV header has audio %v and video %v, want both", hasAudio, hasVideo)
	})
}

// checkPlayedBeforePublish checks that a viewer of the edge that played
// before the publish gets the H.264/AAC test file from a keyframe. A pull
// over HTTP-FLV gets the video alone: the origin guesses the header of its
// HTTP-FLV response from the first messages it sends (guess_has_av), which
// for a stream that starts after the request are video frames with no audio
// frame yet, so it leaves the audio out, as the C++ edge's FLV pull did.
func checkPlayedBeforePublish(c *check.C, player tagPlayer, flvPull bool) {
	c.Helper()
	var a flv.Analyzer
	if flvPull {
		c.Must(readUntil(player, &a, report.Until{VideoHeader: true, Keyframes: 1, VideoFrames: 5}, 2*time.Second), "play")
		checkVideo(c, &a.Report, "h264")
	} else {
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")
		checkPlayed(c, &a.Report, "h264", "aac")
	}
	c.CheckEqual(a.Report.Video.LeadingFrames, 0, "video frames before the first keyframe")
}

// proxyEdgePushCases adds the cases of a publish to the proxy edge, which
// passes it through to the origin its load balancer picks for the stream, the
// origin the edge's viewers of the stream pull from.
func proxyEdgePushCases(t *testing.T, origin *server.Server, edge *proxyServer) {
	// PublishToOrigin publishes to the edge: the origin's viewer gets the
	// stream as it was published.
	check.Case(t, "PublishToOrigin", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		r := playUntil(c, rtmpURL(origin, "live/"+stream), playedUntil)
		checkPlayed(c, r, "h264", "aac")
	})

	// PublishPlayOnEdge publishes to the edge and plays from it: the viewer
	// gets the stream from the edge's pull of the origin, the origin's only
	// player. The C++ edge played its own publisher, with no pull; the proxy
	// edge keeps no local publisher.
	check.Case(t, "PublishPlayOnEdge", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		proxyEdgePlayed(c, edge, "live/"+stream)
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
	})

	// PublisherFeedsWaitingPull publishes to the edge while an edge viewer
	// waits for the stream, which the edge pulls from the origin: the pull
	// gets the publish at the origin, so the viewer plays it and the pull
	// never stops. The C++ edge stopped its pull and played its publisher.
	check.Case(t, "PublisherFeedsWaitingPull", check.Normal, func(c *check.C) {
		stream := streamName(c)
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		waitHook(c, origin, "on_play", stream)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)

		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")
		checkPlayed(c, &a.Report, "h264", "aac")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Action: "on_stop", Stream: stream})), 0, "the origin's on_stop of the stream")
	})

	// RepublishKeepsPlayer closes the edge's publisher while an edge viewer
	// plays its stream, then publishes it again: the origin holds the edge's
	// pull over the unpublish, so the viewer plays the new publish from the
	// same pull. The C++ edge pulled from the origin again.
	check.Case(t, "RepublishKeepsPlayer", check.Normal, func(c *check.C) {
		stream := streamName(c)
		pub := startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")

		pub.Close()
		waitHook(c, origin, "on_unpublish", stream)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHookCount(c, origin, mock.Match{Action: "on_publish", Stream: stream}, 2)

		var again flv.Analyzer
		c.Must(readUntil(player, &again, report.Until{VideoHeader: true, AudioHeader: true, Keyframes: 1, VideoFrames: 5}, 2*time.Second), "play the new publish")
		checkPlayed(c, &again.Report, "h264", "aac")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
	})

	// PublishParamToOrigin publishes with a query: the origin's on_publish
	// has it.
	check.Case(t, "PublishParamToOrigin", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, edge.rtmpURL("live/"+stream+"?token=abc"), media.Path(c, media.H264HighAAC), publishLead)
		h := waitHook(c, origin, "on_publish", stream)
		c.CheckEqual(h.Field("param"), "?token=abc", "the origin's on_publish param")
	})

	// SecondPublisherRejected publishes the stream to the edge again while
	// it is published: the origin refuses the second publisher, and the edge
	// closes it.
	check.Case(t, "SecondPublisherRejected", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		r := tryRTMP(c, edge.rtmpURL("live/"+stream), nil, true, hookWait())
		checkRefused(c, r, "")
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Action: "on_publish", Stream: stream})), 1, "the origin's publishes of the stream")
	})

	// UnpublishReachesOrigin closes the edge's publisher: the origin's
	// stream is unpublished.
	check.Case(t, "UnpublishReachesOrigin", check.Normal, func(c *check.C) {
		stream := streamName(c)
		pub := startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		pub.Close()
		waitHook(c, origin, "on_unpublish", stream)
	})
}

// TestProxyEdge_Cluster checks the proxy edge with two origins: the C++
// origin cluster redirected an edge's player to the origin that published
// the stream; the proxy's load balancer instead picks one origin for each
// stream, so a publisher and the edge's pull of the stream, both through the
// proxy, meet on it, and the other origin never sees the stream.
func TestProxyEdge_Cluster(t *testing.T) {
	t.Parallel()
	a, b := server.Group(t, proxyEdgeOriginConfig()), server.Group(t, proxyEdgeOriginConfig())
	edge := startProxyEdge(t, "edge", nil)
	edge.register(t, a, "originA")
	edge.register(t, b, "originB")

	for _, viewer := range []string{"Rtmp", "HttpFlv"} {
		// PlayFollowsPublisher publishes a stream to the edge, then plays it
		// from the edge: the pull goes to the origin of the publisher.
		check.Case(t, viewer+"PlayFollowsPublisher", check.Normal, func(c *check.C) {
			stream := streamName(c)
			startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
			origin, other := proxyOriginOf(c, "on_publish", stream, a, b)
			var r *report.Report
			if viewer == "Rtmp" {
				r = playUntil(c, edge.rtmpURL("live/"+stream), playedUntil)
			} else {
				r = readHTTPFlv(c, proxyFlvPlayer(c, edge, "live/"+stream+".flv"), playedUntil)
			}
			checkPlayed(c, r, "h264", "aac")
			c.CheckEqual(originPlays(origin, stream), 1, "the publisher's origin's players of the stream, the edge's pull")
			c.CheckEqual(len(other.Hooks.Requests(mock.Match{Stream: stream})), 0, "hooks of the stream on the other origin")
		})
	}
}

// TestTimer_ProxyEdge_Linger checks how the proxy edge ends a pull: it keeps
// the pull for proxyEdgeLinger after the last viewer leaves, so a viewer
// that comes back meanwhile reuses it, then stops it, and the origin gets its
// on_stop.
func TestTimer_ProxyEdge_Linger(t *testing.T) {
	t.Parallel()
	origin, edge := proxyEdgeGroup(t, nil)

	// LastPlayerStopsPull closes the edge's only viewer: the edge stops
	// pulling the stream after the linger, and the origin gets its on_stop.
	check.Case(t, "LastPlayerStopsPull", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")
		player.Close()
		checkPullStopsAfterLinger(c, origin, stream, time.Now())
	})

	// HttpFlvLastPlayerStopsPull is LastPlayerStopsPull with an HTTP-FLV
	// viewer of the edge.
	check.Case(t, "HttpFlvLastPlayerStopsPull", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		p := proxyFlvPlayer(c, edge, "live/"+stream+".flv")
		var a flv.Analyzer
		c.Must(readUntil(p, &a, playedUntil, 2*time.Second), "play")
		p.Close()
		checkPullStopsAfterLinger(c, origin, stream, time.Now())
	})

	// PlayerInLingerReusesPull closes the edge's only viewer and plays again
	// within the linger: the new viewer gets the stream from the same pull,
	// so the origin has one player and no on_stop.
	check.Case(t, "PlayerInLingerReusesPull", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")
		player.Close()

		time.Sleep(proxyEdgeLinger / 2)
		proxyEdgePlayed(c, edge, "live/"+stream)
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the edge's pull")
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Action: "on_stop", Stream: stream})), 0, "the origin's on_stop of the stream")
	})
}

// checkPullStopsAfterLinger checks that the origin got the on_stop of the
// edge's pull of a stream about proxyEdgeLinger after its last viewer left:
// not before.
func checkPullStopsAfterLinger(c *check.C, origin *server.Server, stream string, left time.Time) {
	c.Helper()
	h := waitHookWithin(c, origin, "on_stop", stream, proxyEdgeLinger+check.Scaled(time.Second))
	after := h.Time.Sub(left)
	c.Check(after >= proxyEdgeLinger-100*time.Millisecond, "the pull stopped %v after the last viewer left, want after the %v linger", after, proxyEdgeLinger)
}

// TestTimer_ProxyEdge_Failover checks the proxy edge with two origins, one
// down, which its load balancer picks first for each stream: the pull and
// the publish each fail there and go to the other. The live origin
// registers once, and is stale past the short origin TTL, so the load
// balancer prefers the down origin, which each case registers again; it
// takes a stale origin only when no other is left.
func TestTimer_ProxyEdge_Failover(t *testing.T) {
	t.Parallel()
	const ttl = time.Second
	origin := server.Group(t, proxyEdgeOriginConfig())
	edge := startProxyEdge(t, "edge", map[string]string{"PROXY_ORIGIN_SERVER_TTL": ttl.String()})
	edge.register(t, origin, "origin")
	down := server.ReservePort(t)
	registerDown := func(c *check.C) {
		edge.registerPorts(c, "down", 1, map[string]int{"rtmp": down, "http": down})
	}
	time.Sleep(ttl)

	// PlayFailover plays from the edge: its first pull fails at the down
	// origin, and after the retry wait the viewer gets the stream from the
	// other.
	check.Case(t, "PlayFailover", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		registerDown(c)
		start := time.Now()
		player := playerOf(c, edge.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 5*time.Second), "play")
		checkPlayed(c, &a.Report, "h264", "aac")
		h := waitHook(c, origin, "on_play", stream)
		c.Check(h.Time.Sub(start) >= proxyEdgeRetry-100*time.Millisecond, "the origin got the pull %v after the play, want after the %v retry wait", h.Time.Sub(start), proxyEdgeRetry)
	})

	// PublishFailover publishes to the edge: its publish fails at the down
	// origin, and the edge publishes the stream to the other at once, whose
	// viewer gets it.
	check.Case(t, "PublishFailover", check.Timer, func(c *check.C) {
		stream := streamName(c)
		registerDown(c)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		r := playUntil(c, rtmpURL(origin, "live/"+stream), playedUntil)
		checkPlayed(c, r, "h264", "aac")
	})

	// RepublishFailover publishes to the edge, stops and publishes the stream
	// again: each publish starts at the down origin, which the load balancer
	// prefers, and goes to the other.
	check.Case(t, "RepublishFailover", check.Timer, func(c *check.C) {
		stream := streamName(c)
		registerDown(c)
		pub := startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		pub.Close()
		waitHook(c, origin, "on_unpublish", stream)
		registerDown(c)
		startPublisher(c, edge.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHookCount(c, origin, mock.Match{Action: "on_publish", Stream: stream}, 2)
	})
}

// proxyEdgeTwoLevel starts an origin, a first-level edge that pulls from it,
// and a second-level edge that pulls from the first, over protocol at both
// levels. A proxy sends no heartbeat, so the second edge reaches the first as
// its default backend. The first edge's play hooks go to a mock, where each
// pull of the second edge is one on_play.
func proxyEdgeTwoLevel(t *testing.T, protocol string) (*server.Server, *proxyServer, *proxyServer, *mock.Server) {
	t.Helper()
	hooks, err := mock.Start("127.0.0.1:" + strconv.Itoa(server.ReservePort(t)))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { hooks.Close() })

	origin := server.Group(t, proxyEdgeOriginConfig())
	edge1 := startProxyEdge(t, "edge1", map[string]string{
		"PROXY_EDGE_PROTOCOL": protocol,
		"PROXY_HOOKS_ON_PLAY": hooks.URL("/api/v1/sessions"),
		"PROXY_HOOKS_ON_STOP": hooks.URL("/api/v1/sessions"),
	})
	edge1.register(t, origin, "origin")

	edge2 := startProxyEdge(t, "edge2", map[string]string{
		"PROXY_EDGE_PROTOCOL":           protocol,
		"PROXY_DEFAULT_BACKEND_ENABLED": "on",
		"PROXY_DEFAULT_BACKEND_IP":      "127.0.0.1",
		"PROXY_DEFAULT_BACKEND_RTMP":    strconv.Itoa(edge1.ports["PROXY_RTMP_SERVER"]),
		"PROXY_DEFAULT_BACKEND_HTTP":    strconv.Itoa(edge1.ports["PROXY_HTTP_SERVER"]),
	})
	return origin, edge1, edge2, hooks
}

// edgePulls is the number of on_play hooks of a stream on an edge's mock: the
// pulls of the edge below it, and its own viewers.
func edgePulls(hooks *mock.Server, stream string) int {
	return len(hooks.Requests(mock.Match{Action: "on_play", Stream: stream}))
}

// TestProxyEdge_TwoLevel checks two levels of proxy edges, pulling over RTMP:
// the viewers of the second edge play the origin's stream through the first,
// each level pulls the stream once, and a publish to the second edge reaches
// the origin through the first.
func TestProxyEdge_TwoLevel(t *testing.T) {
	t.Parallel()
	origin, edge1, edge2, hooks := proxyEdgeTwoLevel(t, "rtmp")
	proxyEdgeTwoLevelCases(t, origin, edge1, edge2, hooks)
}

// TestProxyEdge_TwoLevelFlv is TestProxyEdge_TwoLevel with both edges pulling
// over HTTP-FLV.
func TestProxyEdge_TwoLevelFlv(t *testing.T) {
	t.Parallel()
	origin, edge1, edge2, hooks := proxyEdgeTwoLevel(t, "flv")
	proxyEdgeTwoLevelCases(t, origin, edge1, edge2, hooks)
}

func proxyEdgeTwoLevelCases(t *testing.T, origin *server.Server, edge1, edge2 *proxyServer, hooks *mock.Server) {
	// RtmpPlay plays a stream published on the origin from the second edge
	// over RTMP.
	check.Case(t, "RtmpPlay", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		proxyEdgePlayed(c, edge2, "live/"+stream)
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the first edge's pull")
		c.CheckEqual(edgePulls(hooks, stream), 1, "the first edge's players of the stream, the second edge's pull")
	})

	// HttpFlvPlay plays it from the second edge over HTTP-FLV.
	check.Case(t, "HttpFlvPlay", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		checkPlayed(c, readHTTPFlv(c, proxyFlvPlayer(c, edge2, "live/"+stream+".flv"), playedUntil), "h264", "aac")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the first edge's pull")
		c.CheckEqual(edgePulls(hooks, stream), 1, "the first edge's players of the stream, the second edge's pull")
	})

	// OnePullPerLevel plays from the second edge over RTMP and HTTP-FLV:
	// the second edge pulls once from the first, and the first once from the
	// origin.
	check.Case(t, "OnePullPerLevel", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		first := playerOf(c, edge2.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(first, &a, playedUntil, 2*time.Second), "the RTMP viewer")

		r := readHTTPFlv(c, proxyFlvPlayer(c, edge2, "live/"+stream+".flv"), playedUntil)
		checkPlayed(c, r, "h264", "aac")
		c.CheckEqual(r.Video.LeadingFrames, 0, "frames before the HTTP-FLV viewer's first keyframe")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the first edge's pull")
		c.CheckEqual(edgePulls(hooks, stream), 1, "the first edge's players of the stream, the second edge's pull")
	})

	// ViewersOnBothLevels plays from the first edge, then from the second
	// over HTTP-FLV: the second edge's pull joins the first edge's pull of
	// the origin.
	check.Case(t, "ViewersOnBothLevels", check.Normal, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		first := playerOf(c, edge1.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(first, &a, playedUntil, 2*time.Second), "the first edge's viewer")

		checkPlayed(c, readHTTPFlv(c, proxyFlvPlayer(c, edge2, "live/"+stream+".flv"), playedUntil), "h264", "aac")
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the first edge's pull")
	})

	// PublishThroughTwoEdges publishes to the second edge: the stream reaches
	// the origin through the first edge, and the second edge's viewer plays
	// it back through both pulls.
	check.Case(t, "PublishThroughTwoEdges", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, edge2.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitHook(c, origin, "on_publish", stream)
		proxyEdgePlayed(c, edge2, "live/"+stream)
		c.CheckEqual(originPlays(origin, stream), 1, "the origin's players of the stream, the first edge's pull")
		c.CheckEqual(edgePulls(hooks, stream), 1, "the first edge's players of the stream, the second edge's pull")
	})
}

// TestTimer_ProxyEdge_TwoLevel checks how two levels of proxy edges end their
// pulls and fail over.
func TestTimer_ProxyEdge_TwoLevel(t *testing.T) {
	t.Parallel()
	origin, _, edge2, hooks := proxyEdgeTwoLevel(t, "rtmp")

	// LastViewerStopsBothPulls closes the second edge's only viewer: the
	// second edge stops its pull of the first after the linger, and the first
	// stops its pull of the origin after its own linger.
	check.Case(t, "LastViewerStopsBothPulls", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		player := playerOf(c, edge2.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")
		player.Close()
		left := time.Now()

		h := waitProxyHookWithin(c, hooks, "on_stop", stream, proxyEdgeLinger+time.Second)
		c.Check(h.Time.Sub(left) >= proxyEdgeLinger-100*time.Millisecond, "the second edge's pull stopped %v after its last viewer left, want after the %v linger", h.Time.Sub(left), proxyEdgeLinger)
		checkPullStopsAfterLinger(c, origin, stream, h.Time)
	})
}

// TestTimer_ProxyEdge_TwoLevelFailover checks a failover under two levels of
// proxy edges: the first edge pulls from one of two origins, which both have
// the stream, and that origin stops. The first edge pulls from the other and
// keeps the second edge's pull, so the second edge's viewer keeps playing on
// one timeline.
func TestTimer_ProxyEdge_TwoLevelFailover(t *testing.T) {
	t.Parallel()
	origin, edge1, edge2, hooks := proxyEdgeTwoLevel(t, "rtmp")
	other := server.Group(t, proxyEdgeOriginConfig())
	edge1.register(t, other, "other")

	check.Case(t, "ViewerKeepsPlaying", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishRTMP(c, origin, stream, media.H264HighAAC)
		publishRTMP(c, other, stream, media.H264HighAAC)
		player := playerOf(c, edge2.rtmpURL("live/"+stream))
		var a flv.Analyzer
		c.Must(readUntil(player, &a, playedUntil, 2*time.Second), "play")

		pulled, next := proxyOriginOf(c, "on_play", stream, origin, other)
		if pulled == nil {
			c.Fatalf("no origin got the first edge's pull")
		}
		c.Must(pulled.Stop(), "stop the origin of the pull")

		u := playedUntil
		u.Keyframes, u.VideoFrames = a.Report.Video.Keyframes+2, a.Report.Video.Frames+25
		c.Must(readUntil(player, &a, u, 5*time.Second), "play after the origin stopped")
		waitHook(c, next, "on_play", stream)
		c.CheckEqual(a.Report.Video.Backwards, 0, "video frames that step back")
		c.CheckEqual(a.Report.Audio.Backwards, 0, "audio frames that step back")
		c.CheckEqual(edgePulls(hooks, stream), 1, "the first edge's players of the stream, the second edge's pull")
	})
}
