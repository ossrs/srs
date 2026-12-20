// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
	"fmt"
	"net"
	"net/http"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/bluenviron/gortsplib/v5/pkg/base"

	"srs-integ/internal/check"
	"srs-integ/internal/media"
	"srs-integ/internal/rtc"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/rtsp"
	"srs-integ/internal/server"
	"srs-integ/internal/srt"
)

// envListListeners are the listeners of TestEnv_Lists, each on two ports.
var envListListeners = []server.Listener{
	server.RTMP, server.RTMPS, server.HTTPAPI, server.HTTPSAPI, server.HTTPServer, server.HTTPSServer,
	server.RTCUDP, server.RTCTCP, server.SRT, server.RTSP,
}

// TestEnv_Lists tests a listen variable that holds several ports, such as
// SRS_RTMP_LISTEN="1935 1936", for every listener that takes a list. The ports
// have a newline and spaces between and after them, as a YAML block or the
// output of a command has.
func TestEnv_Lists(t *testing.T) {
	t.Parallel()
	second := map[server.Listener]int{}
	more := map[server.Listener]string{}
	for _, l := range envListListeners {
		second[l] = server.ReservePort(t)
		more[l] = fmt.Sprintf(" \n  %d ", second[l])
	}
	srs := server.Group(t, server.WithSRT(server.WithRTC(server.Config{
		Listeners:  envListListeners,
		ListenMore: more,
		Env: map[string]string{
			"SRS_VHOST_MIN_LATENCY":        "on",
			"SRS_VHOST_PLAY_MW_LATENCY":    "0",
			"SRS_VHOST_RTSP_ENABLED":       "on",
			"SRS_VHOST_HTTP_REMUX_ENABLED": "on",
			"SRS_VHOST_HTTP_REMUX_MOUNT":   "[vhost]/[app]/[stream].flv",
		},
	}, server.RTC{}), server.SRTOptions{}))
	addrs := func(l server.Listener) []string {
		return []string{srs.Addr(l), net.JoinHostPort("127.0.0.1", strconv.Itoa(second[l]))}
	}

	// A stream published on one port plays on the other: one server has both.
	check.Case(t, "Rtmp", check.Normal, func(c *check.C) {
		a, stream := addrs(server.RTMP), "/live/"+streamName(c)
		startPublisher(c, "rtmp://"+a[1]+stream, media.Path(c, media.H264HighAAC), publishLead)
		_, r := playRTMPClient(c, "rtmp://"+a[0]+stream, nil)
		checkPlayed(c, r, "h264", "aac")
	})

	check.Case(t, "Rtmps", check.Normal, func(c *check.C) {
		a, stream := addrs(server.RTMPS), "/live/"+streamName(c)
		startPublisherWith(c, "rtmps://"+a[1]+stream, media.Path(c, media.H264HighAAC), publishLead, tlsOpts(c), rtmp.FMLE)
		_, r := playRTMPClient(c, "rtmps://"+a[0]+stream, tlsOpts(c))
		checkPlayed(c, r, "h264", "aac")
	})

	// The HTTP server plays a live stream over HTTP-FLV.
	for _, tc := range []struct {
		name, scheme, path string
		listener           server.Listener
	}{
		{"HttpApi", "http://", "/api/v1/versions", server.HTTPAPI},
		{"HttpsApi", "https://", "/api/v1/versions", server.HTTPSAPI},
		{"HttpServer", "http://", "", server.HTTPServer},
		{"HttpsServer", "https://", "", server.HTTPSServer},
	} {
		check.Case(t, tc.name, check.Normal, func(c *check.C) {
			cfg, err := server.ClientTLS()
			c.Must(err, "the client TLS config")
			tr := &http.Transport{TLSClientConfig: cfg}
			c.Cleanup(tr.CloseIdleConnections)
			client := &http.Client{Transport: tr, Timeout: time.Second}

			path := tc.path
			if path == "" {
				stream := "live/" + streamName(c)
				startPublisher(c, rtmpURL(srs, stream), media.Path(c, media.H264HighAAC), publishLead)
				path = "/" + stream + ".flv"
			}

			for _, addr := range addrs(tc.listener) {
				res, err := client.Get(tc.scheme + addr + path)
				c.Must(err, "GET "+path+" at "+addr)
				res.Body.Close()
				c.CheckEqual(res.StatusCode, http.StatusOK, "status at "+addr)
			}
		})
	}

	// The answer has only the first port, so each client dials the address the
	// case gives it.
	for _, tc := range []struct {
		name     string
		listener server.Listener
		tcp      bool
	}{{"RtcUdp", server.RTCUDP, false}, {"RtcTcp", server.RTCTCP, true}} {
		check.Case(t, tc.name, check.Normal, func(c *check.C) {
			for _, addr := range addrs(tc.listener) {
				s := rtcAnswered(c, whipURL(srs, "live", streamName(c)), rtcOffer(c, true, []string{"H264"}, []string{"opus"}))
				_, port, _ := net.SplitHostPort(addr)
				first := fmt.Sprintf(" 127.0.0.1 %d typ host", srs.Ports[tc.listener])
				answer := strings.ReplaceAll(s.Answer, first, " 127.0.0.1 "+port+" typ host")
				_, err := rtcBind(c, s.Offer, answer, &rtc.Options{TCP: tc.tcp}, 200*time.Millisecond)
				c.CheckNoError(err, "bind at "+addr)
			}
		})
	}

	check.Case(t, "Srt", check.Normal, func(c *check.C) {
		for _, addr := range addrs(server.SRT) {
			dialSRTAt(c, srt.GoSRT, addr, srt.Options{StreamID: srtID("live/"+streamName(c), "publish")})
		}
	})

	check.Case(t, "Rtsp", check.Normal, func(c *check.C) {
		for _, addr := range addrs(server.RTSP) {
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			conn, err := rtsp.Dial(ctx, addr)
			cancel()
			c.Must(err, "dial RTSP at "+addr)
			c.Cleanup(func() { conn.Close() })
			res, err := conn.Do(base.Options, "rtsp://"+addr+"/live/livestream", nil, time.Second)
			c.Must(err, "OPTIONS at "+addr)
			c.CheckEqual(res.StatusCode, base.StatusOK, "status at "+addr)
		}
	})
}

// rtcCandidatesConfig is a server with WebRTC over UDP and TCP whose
// SRS_RTC_SERVER_CANDIDATE is value.
func rtcCandidatesConfig(value string) server.Config {
	cfg := server.WithRTC(server.Config{
		Listeners: []server.Listener{server.RTMP, server.HTTPAPI, server.RTCUDP, server.RTCTCP},
		Env:       map[string]string{"SRS_VHOST_MIN_LATENCY": "on", "SRS_VHOST_PLAY_MW_LATENCY": "0"},
	}, server.RTC{})
	cfg.Env["SRS_RTC_SERVER_CANDIDATE"] = value
	return cfg
}

// rtcCandidates is the candidates of an answer that has these addresses, in
// order, each on the UDP and the TCP port.
func rtcCandidates(srs *server.Server, hosts ...string) string {
	var out []string
	for _, h := range hosts {
		out = append(out, "udp "+net.JoinHostPort(h, strconv.Itoa(srs.Ports[server.RTCUDP])),
			"tcp "+net.JoinHostPort(h, strconv.Itoa(srs.Ports[server.RTCTCP]))+" passive")
	}
	return fmt.Sprint(out)
}

// TestRtc_CandidateList tests several addresses in SRS_RTC_SERVER_CANDIDATE.
// Only 127.0.0.1 reaches the server. The addresses are not in sorted order,
// one is there twice, and 0.0.0.0 is not an address to connect to.
func TestRtc_CandidateList(t *testing.T) {
	t.Parallel()
	srs := server.Group(t, rtcCandidatesConfig("127.0.0.1 10.255.255.1  [2001:db8::2]\n0.0.0.0 127.0.0.1 "))
	list := []string{"127.0.0.1", "10.255.255.1", "2001:db8::2"}

	// FFmpeg's WHIP muxer only tries the first candidate, so the answer keeps
	// the order of the operator.
	check.Case(t, "WhipAnswerInOrder", check.Normal, func(c *check.C) {
		s := rtcAnswered(c, whipURL(srs, "live", streamName(c)), rtcOffer(c, true, []string{"H264"}, []string{"opus"}))
		c.CheckEqual(fmt.Sprint(candidateList(s.Answer)), rtcCandidates(srs, list...), "candidates")
	})

	check.Case(t, "WhepAnswerInOrder", check.Normal, func(c *check.C) {
		stream := streamName(c)
		rtcPublisher(c, whipURL(srs, "live", stream), nil)
		s := rtcAnswered(c, whepURL(srs, "live", stream), rtcOffer(c, false, []string{"H264"}, []string{"opus"}))
		c.CheckEqual(fmt.Sprint(candidateList(s.Answer)), rtcCandidates(srs, list...), "candidates")
	})

	// The address the client asks for is the first one, and the host of the
	// API request the last.
	check.Case(t, "EipFirst", check.Normal, func(c *check.C) {
		s := rtcAnswered(c, whipURL(srs, "live", streamName(c))+"&eip=192.0.2.20", rtcOffer(c, true, []string{"H264"}, []string{"opus"}))
		c.CheckEqual(fmt.Sprint(candidateList(s.Answer)), rtcCandidates(srs, append([]string{"192.0.2.20"}, list...)...), "candidates")
	})

	check.Case(t, "ApiHostLast", check.Normal, func(c *check.C) {
		s := rtcAnsweredAt(c, srs, "1.0.0.10", streamName(c))
		c.CheckEqual(fmt.Sprint(candidateList(s.Answer)), rtcCandidates(srs, append(append([]string{}, list...), "1.0.0.10")...), "candidates")
	})

	check.Case(t, "PublishPlays", check.Normal, func(c *check.C) {
		stream := streamName(c)
		pub := rtcPublisher(c, whipURL(srs, "live", stream), nil)
		player := rtcPlayer(c, whepURL(srs, "live", stream), nil)
		sendRTC(c, pub, player)
		checkRTCPlayed(c, waitPlayed(c, player, rtcPlayedUntil))
	})
}
