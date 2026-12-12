// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
	"errors"
	"io"
	"net/http"
	"os"
	"strconv"
	"strings"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/flv"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/rtc"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
	"srs-integ/internal/srt"
)

// proxyHLSSessionTTL is the proxy's PROXY_HLS_SESSION_TTL of the hook cases:
// an HLS viewer that fetches nothing for it ends with on_stop.
const proxyHLSSessionTTL = 2 * time.Second

// TestProxyHooks checks the proxy's own hooks, PROXY_HOOKS_ON_*, on a mock of
// its own, for a client of every protocol, passed through to the origin or on
// the edge: on_publish or on_play before the client reaches the origin, which
// may refuse it, and on_unpublish or on_stop once it ends.
func TestProxyHooks(t *testing.T) {
	t.Parallel()
	hooks, origin, proxy, edge := startProxyHooks(t)

	// RtmpPublish publishes through the proxy with a token: on_publish has
	// the client's own stream and param, and on_unpublish comes when it
	// leaves.
	check.Case(t, "RtmpPublish", check.Normal, func(c *check.C) {
		stream := streamName(c)
		pub := startPublisher(c, proxy.rtmpURL("live/"+stream+"?token=abc"), media.Path(c, media.H264HighAAC), publishLead)
		h := waitProxyHook(c, hooks, "on_publish", stream)
		c.CheckEqual(h.Field("type"), "fmle-publish", "on_publish type")
		c.CheckEqual(h.Field("app"), "live", "on_publish app")
		c.CheckEqual(h.Field("param"), "?token=abc", "on_publish param")
		waitHook(c, origin, "on_publish", stream)

		pub.Close()
		h = waitProxyHook(c, hooks, "on_unpublish", stream)
		c.CheckEqual(h.Field("client_id"), waitProxyHook(c, hooks, "on_publish", stream).Field("client_id"), "on_unpublish client_id")
	})

	// RtmpPlay and the HTTP-FLV, HTTP-TS and edge viewers play through the
	// proxy: on_play has the viewer's type, and on_stop comes when it leaves.
	for _, viewer := range []struct {
		name, typ string
		play      func(c *check.C, stream string)
	}{
		{"RtmpPlay", "rtmp-play", func(c *check.C, stream string) {
			checkPlayed(c, playUntil(c, proxy.rtmpURL("live/"+stream+"?token=abc"), playedUntil), "h264", "aac")
		}},
		{"HttpFlvPlay", "flv-play", func(c *check.C, stream string) {
			p := proxyFlvPlayer(c, proxy, "live/"+stream+".flv?token=abc")
			checkPlayed(c, readHTTPFlv(c, p, playedUntil), "h264", "aac")
			p.Close()
		}},
		{"HttpTsPlay", "ts-play", func(c *check.C, stream string) {
			// The origin mounts no HTTP-TS, so the viewer ends at once.
			res, err := httpClient.Get(proxy.flvURL("live/" + stream + ".ts?token=abc"))
			c.Must(err, "get the HTTP-TS stream")
			io.Copy(io.Discard, res.Body)
			res.Body.Close()
		}},
		{"EdgeRtmpPlay", "rtmp-play", func(c *check.C, stream string) {
			checkPlayed(c, playUntil(c, edge.rtmpURL("live/"+stream+"?token=abc"), playedUntil), "h264", "aac")
		}},
		{"EdgeHttpFlvPlay", "flv-play", func(c *check.C, stream string) {
			p := proxyFlvPlayer(c, edge, "live/"+stream+".flv?token=abc")
			checkPlayed(c, readHTTPFlv(c, p, playedUntil), "h264", "aac")
			p.Close()
		}},
	} {
		check.Case(t, viewer.name, check.Normal, func(c *check.C) {
			stream := streamName(c)
			publishRTMP(c, origin, stream, media.H264HighAAC)
			viewer.play(c, stream)

			h := waitProxyHook(c, hooks, "on_play", stream)
			c.CheckEqual(h.Field("type"), viewer.typ, "on_play type")
			c.CheckEqual(h.Field("param"), "?token=abc", "on_play param")

			waitProxyHook(c, hooks, "on_stop", stream)
			c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_play", Stream: stream})), 1, "on_play of the viewer")
		})
	}

	// RefusedRtmp: on_publish and on_play refuse an RTMP publisher and a
	// viewer, which never reach the origin, and get no end hook.
	check.Case(t, "RefusedRtmp", check.Normal, func(c *check.C) {
		stream := streamName(c)
		hooks.Script(mock.Match{Action: "on_publish", Stream: stream}, mock.Reject(403))
		hooks.Script(mock.Match{Action: "on_play", Stream: stream}, mock.Reject(403))

		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		pub := dialRTMP(c, proxy.rtmpURL("live/"+stream), nil)
		_, err := pub.Publish(ctx, rtmp.FMLE)
		if err == nil {
			pub.SetDeadline(time.Now().Add(time.Second))
			_, err = pub.ReadTag()
		}
		c.Check(err != nil, "the publisher published, want refused")

		_, err = flv.PlayRTMP(ctx, proxy.rtmpURL("live/"+stream), nil, playedUntil)
		c.Check(err != nil, "the viewer played, want refused")

		waitProxyHook(c, hooks, "on_play", stream)
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Stream: stream})), 0, "the origin's hooks of the stream")
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_unpublish", Stream: stream})), 0, "on_unpublish of a refused publisher")
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_stop", Stream: stream})), 0, "on_stop of a refused viewer")
	})

	// RefusedHttp: on_play refuses the HTTP-FLV, HTTP-TS and HLS viewers with
	// 403.
	check.Case(t, "RefusedHttp", check.Normal, func(c *check.C) {
		stream := streamName(c)
		hooks.Script(mock.Match{Action: "on_play", Stream: stream}, mock.Reject(403))

		for _, ext := range []string{"flv", "ts", "m3u8"} {
			res, err := httpClient.Get(proxy.flvURL("live/" + stream + "." + ext))
			c.Must(err, "get "+ext)
			res.Body.Close()
			c.CheckEqual(res.StatusCode, http.StatusForbidden, ext+" status")
		}

		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_play", Stream: stream})), 3, "on_play of the viewers")
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Stream: stream})), 0, "the origin's hooks of the stream")
	})

	// RefusedWebRTC: on_publish refuses a WHIP publisher, and on_play a WHEP
	// player, with 403, before the offer reaches the origin.
	check.Case(t, "RefusedWebRTC", check.Normal, func(c *check.C) {
		stream := streamName(c)
		hooks.Script(mock.Match{Action: "on_publish", Stream: stream}, mock.Reject(403))
		hooks.Script(mock.Match{Action: "on_play", Stream: stream}, mock.Reject(403))
		api := "http://" + srtLocal(proxy.ports["PROXY_HTTP_API"])

		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		_, err := rtc.Publish(ctx, api+"/rtc/v1/whip/?app=live&stream="+stream, nil)
		checkStatus(c, err, http.StatusForbidden, "WHIP")

		_, err = rtc.Play(ctx, api+"/rtc/v1/whep/?app=live&stream="+stream, nil)
		checkStatus(c, err, http.StatusForbidden, "WHEP")

		c.CheckEqual(waitProxyHook(c, hooks, "on_publish", stream).Field("type"), "rtc-publish", "on_publish type")
		c.CheckEqual(waitProxyHook(c, hooks, "on_play", stream).Field("type"), "rtc-play", "on_play type")
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Stream: stream})), 0, "the origin's hooks of the stream")
	})

	// SrtPublish publishes over SRT through the proxy: on_publish has the
	// keys of the stream ID, and on_unpublish comes when the publisher
	// closes. A refused caller is rejected in the handshake.
	check.Case(t, "SrtPublish", check.Normal, func(c *check.C) {
		stream := streamName(c)
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		conn, err := srt.Dial(ctx, proxy.srtAddr(), srt.Options{StreamID: srtID("live/"+stream, "publish") + ",token=abc"})
		c.Must(err, "dial SRT")

		f, err := os.Open(media.Path(c, media.H264HighAACTS))
		c.Must(err, "open the media")
		defer f.Close()
		srt.NewSender(f).SendThrough(conn, srtLead)

		h := waitProxyHook(c, hooks, "on_publish", stream)
		c.CheckEqual(h.Field("type"), "srt-publish", "on_publish type")
		c.CheckEqual(h.Field("param"), "?token=abc", "on_publish param")
		waitHook(c, origin, "on_publish", stream)

		conn.Close()
		waitProxyHook(c, hooks, "on_unpublish", stream)
	})

	check.Case(t, "RefusedSrt", check.Normal, func(c *check.C) {
		stream := streamName(c)
		hooks.Script(mock.Match{Action: "on_publish", Stream: stream}, mock.Reject(403))

		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		conn, err := srt.Dial(ctx, proxy.srtAddr(), srt.Options{StreamID: srtID("live/"+stream, "publish")})
		if err == nil {
			conn.Close()
		}

		c.Check(err != nil, "the SRT caller connected, want rejected")
		waitProxyHook(c, hooks, "on_publish", stream)
		c.CheckEqual(len(origin.Hooks.Requests(mock.Match{Stream: stream})), 0, "the origin's hooks of the stream")
	})
}

// startProxyHooks starts an origin, a proxy and an edge proxy, both with
// their hooks on a mock of their own, for a group.
func startProxyHooks(t *testing.T) (*mock.Server, *server.Server, *proxyServer, *proxyServer) {
	t.Helper()
	hooks, err := mock.Start("127.0.0.1:" + strconv.Itoa(server.ReservePort(t)))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { hooks.Close() })

	env := map[string]string{
		"PROXY_HOOKS_ON_PUBLISH":   hooks.URL("/api/v1/streams"),
		"PROXY_HOOKS_ON_UNPUBLISH": hooks.URL("/api/v1/streams"),
		"PROXY_HOOKS_ON_PLAY":      hooks.URL("/api/v1/sessions"),
		"PROXY_HOOKS_ON_STOP":      hooks.URL("/api/v1/sessions"),
		"PROXY_HLS_SESSION_TTL":    proxyHLSSessionTTL.String(),
	}

	origin := server.Group(t, server.CommonConfig())
	proxy := startProxy(t, proxyBinary(t), "proxy", env)
	proxy.register(t, origin, "origin")

	edgeEnv := map[string]string{"PROXY_EDGE": "on"}
	for k, v := range env {
		edgeEnv[k] = v
	}
	edge := startProxy(t, proxyBinary(t), "edge", edgeEnv)
	edge.register(t, origin, "origin")

	return hooks, origin, proxy, edge
}

// TestTimer_ProxyHooks_HlsSession checks the end of an HLS session, after
// PROXY_HLS_SESSION_TTL.
func TestTimer_ProxyHooks_HlsSession(t *testing.T) {
	t.Parallel()
	hooks, _, proxy, _ := startProxyHooks(t)

	// HlsSession: an HLS viewer is one session, however many times it
	// fetches the playlist: one on_play, then on_stop once it stops fetching
	// for PROXY_HLS_SESSION_TTL.
	check.Case(t, "HlsSession", check.Timer, func(c *check.C) {
		stream := streamName(c)
		noRedirect := &http.Client{CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}

		res, err := noRedirect.Get(proxy.flvURL("live/" + stream + ".m3u8?token=abc"))
		c.Must(err, "get the playlist")
		res.Body.Close()
		c.CheckEqual(res.StatusCode, http.StatusFound, "the first playlist's status")
		location := res.Header.Get("Location")
		c.Check(strings.Contains(location, "spbhid=") && strings.Contains(location, "token=abc"), "Location %v, want the session and the token", location)

		for i := 0; i < 3; i++ {
			res, err := noRedirect.Get(proxy.flvURL(strings.TrimPrefix(location, "/")))
			c.Must(err, "refresh the playlist")
			res.Body.Close()
			c.Check(res.StatusCode != http.StatusFound, "a refresh started a new session")
		}

		h := waitProxyHook(c, hooks, "on_play", stream)
		c.CheckEqual(h.Field("type"), "hls-play", "on_play type")
		c.CheckEqual(h.Field("param"), "?token=abc", "on_play param")

		start := time.Now()
		waitProxyHookWithin(c, hooks, "on_stop", stream, proxyHLSSessionTTL+2*time.Second)
		c.Check(time.Since(start) >= proxyHLSSessionTTL/2, "on_stop after %v, want about %v", time.Since(start), proxyHLSSessionTTL)
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_play", Stream: stream})), 1, "on_play of the session")
	})
}

// waitProxyHook waits for a hook of a stream on the proxy's mock.
func waitProxyHook(c *check.C, hooks *mock.Server, action, stream string) mock.Request {
	c.Helper()
	return waitProxyHookWithin(c, hooks, action, stream, time.Second)
}

func waitProxyHookWithin(c *check.C, hooks *mock.Server, action, stream string, d time.Duration) mock.Request {
	c.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), check.Scaled(d))
	defer cancel()
	h, err := hooks.Wait(ctx, mock.Match{Action: action, Stream: stream})
	c.Must(err, action)
	return h
}

// checkStatus checks that a WHIP or WHEP request was answered with status.
func checkStatus(c *check.C, err error, status int, what string) {
	c.Helper()
	var se *rtc.StatusError
	if c.Check(errors.As(err, &se), "%v: %v, want status %v", what, err, status) {
		c.CheckEqual(se.Code, status, what+" status")
	}
}
