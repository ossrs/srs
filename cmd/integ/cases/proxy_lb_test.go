// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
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
		check.KnownBug(c, "the session stays on the proxy of the offer until PROXY_RTC_SESSION_TTL, so on_unpublish comes late")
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
	}
	origin := server.Group(t, server.CommonConfig())
	bin := proxyBinary(t)
	a, b := startProxy(t, bin, "lbA", env), startProxy(t, bin, "lbB", env)
	a.register(t, origin, "origin")
	return hooks, origin, a, b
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
