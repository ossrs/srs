// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"strconv"
	"sync/atomic"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/media"
	"srs-integ/internal/mock"
	"srs-integ/internal/rtc"
	"srs-integ/internal/server"
)

// TestProxy_LoadBalanced checks two proxies that share Redis behind an L7
// load balancer, which sends each HTTP request of a client to either proxy.
func TestProxy_LoadBalanced(t *testing.T) {
	t.Parallel()
	hooks, _, a, b := startLoadBalancedProxies(t)

	// FlvOnTheOtherProxy: a stream published through one proxy plays through
	// the other, which picks the same origin from Redis.
	check.Case(t, "FlvOnTheOtherProxy", check.Normal, func(c *check.C) {
		stream := streamName(c)
		startPublisher(c, a.rtmpURL("live/"+stream), media.Path(c, media.H264HighAAC), publishLead)
		waitProxyHook(c, hooks, "on_publish", stream)

		p := proxyFlvPlayer(c, b, "live/"+stream+".flv")
		checkPlayed(c, readHTTPFlv(c, p, playedUntil), "h264", "aac")
		p.Close()

		waitProxyHook(c, hooks, "on_stop", stream)
	})

	// WhipDeleteOnTheOtherProxy: the DELETE that ends a WHIP session reaches
	// the other proxy than its offer. The publisher gets on_unpublish.
	check.Case(t, "WhipDeleteOnTheOtherProxy", check.Normal, func(c *check.C) {
		stream := streamName(c)
		ctx, cancel := context.WithTimeout(context.Background(), check.Scaled(3*time.Second))
		defer cancel()
		pub, err := rtc.Publish(ctx, "http://"+srtLocal(a.ports["PROXY_HTTP_API"])+"/rtc/v1/whip/?app=live&stream="+stream, nil)
		c.Must(err, "WHIP through proxy A")
		c.Cleanup(func() { pub.Close() })
		waitProxyHook(c, hooks, "on_publish", stream)

		location, err := url.Parse(pub.Location)
		c.Must(err, "the WHIP Location")
		location.Host = srtLocal(b.ports["PROXY_HTTP_API"])
		pub.Location = location.String()

		res, err := pub.Delete(ctx)
		c.Must(err, "DELETE through proxy B")
		c.CheckEqual(res.StatusCode, http.StatusOK, "DELETE status")
		waitProxyHookWithin(c, hooks, "on_unpublish", stream, 300*time.Millisecond)
	})

	// WebRTCMediaOnTheOtherProxy: a WHIP publisher and a WHEP player signal
	// through proxy A, and their media goes to proxy B, as a UDP load
	// balancer may send it. Both connect, the player plays, and each gets one
	// start hook, and one end hook after its DELETE through A.
	check.Case(t, "WebRTCMediaOnTheOtherProxy", check.Normal, func(c *check.C) {
		stream := streamName(c)
		udp := newMediaTo(a, b)
		opts := &rtc.Options{Client: &http.Client{Transport: udp}}
		api := "http://" + srtLocal(a.ports["PROXY_HTTP_API"])

		pub := rtcPublisher(c, api+"/rtc/v1/whip/?app=live&stream="+stream, opts)
		player := rtcPlayer(c, api+"/rtc/v1/whep/?app=live&stream="+stream, opts)
		c.CheckEqual(udp.rewritten.Load(), int64(2), "answers with the media on proxy B")

		sendRTC(c, pub, player)
		checkRTCPlayed(c, waitPlayed(c, player, rtcPlayedUntil))

		ctx, cancel := context.WithTimeout(context.Background(), check.Scaled(time.Second))
		defer cancel()
		for _, s := range []*rtc.Session{&player.Session, &pub.Session} {
			res, err := s.Delete(ctx)
			c.Must(err, "DELETE through proxy A")
			c.CheckEqual(res.StatusCode, http.StatusOK, "DELETE status")
		}

		waitProxyHookWithin(c, hooks, "on_stop", stream, 300*time.Millisecond)
		waitProxyHookWithin(c, hooks, "on_unpublish", stream, 300*time.Millisecond)

		for _, action := range []string{"on_publish", "on_play", "on_stop", "on_unpublish"} {
			c.CheckEqual(len(hooks.Requests(mock.Match{Action: action, Stream: stream})), 1, action)
		}
	})
}

// TestTimer_Proxy_LoadBalanced checks the HLS sessions of two proxies behind
// an L7 load balancer, which end after PROXY_HLS_SESSION_TTL.
func TestTimer_Proxy_LoadBalanced(t *testing.T) {
	t.Parallel()
	hooks, origin, a, b := startLoadBalancedProxies(t)

	// HlsRoundRobin: every request of an HLS viewer, the playlists and the
	// segments, goes to the other proxy than the one before. The viewer plays,
	// with one on_play, and one on_stop once it stops fetching.
	check.Case(t, "HlsRoundRobin", check.Timer, func(c *check.C) {
		stream := streamName(c)
		publishThrough(c, origin, "live/"+stream, media.H264HighAAC, 10*time.Second)

		lb := newRoundRobin(a, b)
		r := playHLS(c, &http.Client{Transport: lb}, a.flvURL("live/"+stream+".m3u8?token=abc"), segmentUntil)
		checkPlayed(c, r, "h264", "aac")
		c.Check(lb.served[0].Load() >= 2 && lb.served[1].Load() >= 2, "proxies served %v and %v requests, want at least 2 each",
			lb.served[0].Load(), lb.served[1].Load())

		h := waitProxyHook(c, hooks, "on_play", stream)
		c.CheckEqual(h.Field("type"), "hls-play", "on_play type")
		c.CheckEqual(h.Field("param"), "?token=abc", "on_play param")

		waitProxyHookWithin(c, hooks, "on_stop", stream, proxyHLSSessionTTL+3*time.Second)
		time.Sleep(check.Scaled(proxyHLSSessionTTL))
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_play", Stream: stream})), 1, "on_play of the viewer")
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_stop", Stream: stream})), 1, "on_stop of the viewer")
	})

	// WhipMediaOutlivesTheTTL: a WHIP publisher signals through proxy A and
	// sends its media to proxy B for longer than PROXY_RTC_SESSION_TTL: no
	// proxy ends it while it sends. It leaves without a DELETE, and gets one
	// on_unpublish after the TTL.
	check.Case(t, "WhipMediaOutlivesTheTTL", check.Timer, func(c *check.C) {
		stream := streamName(c)
		udp := newMediaTo(a, b)
		api := "http://" + srtLocal(a.ports["PROXY_HTTP_API"])
		pub := rtcPublisher(c, api+"/rtc/v1/whip/?app=live&stream="+stream, &rtc.Options{Client: &http.Client{Transport: udp}})
		c.CheckEqual(udp.rewritten.Load(), int64(1), "an answer with the media on proxy B")

		waitProxyHook(c, hooks, "on_publish", stream)
		stop := sendRTC(c, pub)

		time.Sleep(check.Scaled(2 * proxyRTCSessionTTL))
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_unpublish", Stream: stream})), 0, "on_unpublish while it sends")

		stop()
		pub.Close()
		waitProxyHookWithin(c, hooks, "on_unpublish", stream, 2*proxyRTCSessionTTL)
		time.Sleep(check.Scaled(proxyRTCSessionTTL))
		c.CheckEqual(len(hooks.Requests(mock.Match{Action: "on_unpublish", Stream: stream})), 1, "on_unpublish of the publisher")
	})
}

// startLoadBalancedProxies starts an origin and two proxies that share Redis,
// with their hooks on a mock of their own. It runs with the Redis of
// TestTimer_Srt_Proxy, and skips the group without it.
func startLoadBalancedProxies(t *testing.T) (*mock.Server, *server.Server, *proxyServer, *proxyServer) {
	t.Helper()
	redisAddr, prefix := os.Getenv(srtProxyRedisEnv), os.Getenv(srtProxyPrefixEnv)
	if redisAddr == "" || prefix == "" {
		t.Skip("the load balanced cases run with " + srtProxyRedisEnv + " and " + srtProxyPrefixEnv)
	}

	host, port, err := net.SplitHostPort(redisAddr)
	if err != nil {
		t.Fatalf("%v=%v: %v", srtProxyRedisEnv, redisAddr, err)
	}

	hooks, err := mock.Start("127.0.0.1:" + strconv.Itoa(server.ReservePort(t)))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { hooks.Close() })

	env := map[string]string{
		"PROXY_LOAD_BALANCER_TYPE": "redis",
		"PROXY_REDIS_HOST":         host,
		"PROXY_REDIS_PORT":         port,
		"PROXY_REDIS_DB":           "0",
		"PROXY_REDIS_KEY_PREFIX":   prefix + "-" + t.Name() + "-" + strconv.Itoa(os.Getpid()),
		"PROXY_HOOKS_ON_PUBLISH":   hooks.URL("/api/v1/streams"),
		"PROXY_HOOKS_ON_UNPUBLISH": hooks.URL("/api/v1/streams"),
		"PROXY_HOOKS_ON_PLAY":      hooks.URL("/api/v1/sessions"),
		"PROXY_HOOKS_ON_STOP":      hooks.URL("/api/v1/sessions"),
		"PROXY_HLS_SESSION_TTL":    proxyHLSSessionTTL.String(),
		"PROXY_RTC_SESSION_TTL":    proxyRTCSessionTTL.String(),
	}

	origin := server.Group(t, server.CommonConfig())
	bin := proxyBinary(t)
	a, b := startProxy(t, bin, "lbA", env), startProxy(t, bin, "lbB", env)
	a.register(t, origin, "origin")
	return hooks, origin, a, b
}

// proxyRTCSessionTTL is the PROXY_RTC_SESSION_TTL of the load balanced proxies.
const proxyRTCSessionTTL = 2 * time.Second

// An HTTP transport whose WebRTC answers name the UDP port of proxy to, in
// place of from's, so the client's media goes to the other proxy than its
// signaling, as a UDP load balancer may send it.
type mediaTo struct {
	from, to  *proxyServer
	rewritten atomic.Int64
}

func newMediaTo(from, to *proxyServer) *mediaTo {
	return &mediaTo{from: from, to: to}
}

func (v *mediaTo) RoundTrip(r *http.Request) (*http.Response, error) {
	res, err := httpClient.Transport.RoundTrip(r)
	if err != nil || r.Method == http.MethodDelete {
		return res, err
	}

	b, err := io.ReadAll(res.Body)
	res.Body.Close()
	if err != nil {
		return nil, err
	}

	from := []byte(fmt.Sprintf(" %d typ host", v.from.ports["PROXY_WEBRTC_SERVER"]))
	if bytes.Contains(b, from) {
		b = bytes.ReplaceAll(b, from, []byte(fmt.Sprintf(" %d typ host", v.to.ports["PROXY_WEBRTC_SERVER"])))
		v.rewritten.Add(1)
	}

	res.Body = io.NopCloser(bytes.NewReader(b))
	res.ContentLength = int64(len(b))
	res.Header.Set("Content-Length", strconv.Itoa(len(b)))
	return res, nil
}

// An L7 load balancer that sends each request to the next proxy in turn.
type roundRobin struct {
	proxies []*proxyServer
	next    atomic.Int64
	served  []atomic.Int64
}

func newRoundRobin(proxies ...*proxyServer) *roundRobin {
	return &roundRobin{proxies: proxies, served: make([]atomic.Int64, len(proxies))}
}

func (v *roundRobin) RoundTrip(r *http.Request) (*http.Response, error) {
	i := int(v.next.Add(1)-1) % len(v.proxies)
	v.served[i].Add(1)

	r = r.Clone(r.Context())
	r.URL.Host = srtLocal(v.proxies[i].ports["PROXY_HTTP_SERVER"])
	r.Host = r.URL.Host
	return http.DefaultTransport.RoundTrip(r)
}
