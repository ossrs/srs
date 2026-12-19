// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
	"math"
	"slices"
	"testing"
	"time"

	"srs-integ/internal/check"
	"srs-integ/internal/media"
	"srs-integ/internal/report"
	"srs-integ/internal/rtc"
	"srs-integ/internal/rtmp"
	"srs-integ/internal/server"
)

const opusMime = "audio/opus"

const (
	// rtcShortPublish is the media of each publish of a republish case: fewer
	// packets of a track than the default seq_jitter_window of 128.
	rtcShortPublish = time.Second
	// rtcLateBurst is how many packets a publisher sends after a lost one
	// before it sends that one again: more than the default window.
	rtcLateBurst = 200
)

// whepRepublish adds to TestConvert_TsMount the case of an RTMP stream
// published again to a WHEP player that stays.
func whepRepublish(t *testing.T, srs *server.Server) {
	// RtmpToWhep_ShortRepublish publishes a second of a stream, stops, and
	// publishes it again. SRS numbers the packets it converts from 0 on each
	// publish, and a WebRTC client drops a packet whose sequence number it
	// has already got, so the player must get new numbers for all of the
	// second publish.
	check.Case(t, "RtmpToWhep_ShortRepublish", check.Normal, func(c *check.C) {
		name := streamName(c)
		player := rtcPlayer(c, whepURL(srs, "live", name), nil)
		tags := readTags(c, media.H264BaselineAAC, 0, rtcShortPublish)
		publish := func() *rtmp.Client {
			pub := rtmpSource.publisher(c, srs, "live/"+name)
			publishTagsOn(c, srs, pub, tags)
			return pub
		}

		pub := publish()
		waitPlayed(c, player, report.Until{VideoHeader: true, Keyframes: 1, VideoFrames: 20, AudioFrames: 20})
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		_, err := pub.Unpublish(ctx)
		c.Must(err, "unpublish")
		waitHook(c, srs, "on_unpublish", name)
		first := player.Recorder.Record()
		video, audio := first.Received(h264Mime).Packets, first.Received(opusMime).Packets

		publish()
		rec, err := player.Recorder.Until(ctx, func(rec *rtc.Record) bool {
			return rec.Received(h264Mime).Packets >= 2*video && rec.Received(opusMime).Packets >= 2*audio
		})
		v, a := rec.Received(h264Mime), rec.Received(opusMime)
		c.Check(err == nil, "packets of the second publish: video %v of %v, audio %v of %v", v.Packets-video, video, a.Packets-audio, audio)
		c.CheckEqual(len(v.Repeated), 0, "video sequence numbers that came again")
		c.CheckEqual(len(a.Repeated), 0, "audio sequence numbers that came again")
	})
}

// TestRtc_SeqJitterWindow tests a seq_jitter_window of 1000. It shares the
// Fmp4Keys server, whose HLS and DASH settings don't touch WebRTC sessions.
func TestRtc_SeqJitterWindow(t *testing.T) {
	t.Parallel()
	srs := server.Shared(t, "Fmp4Keys", sharedFmp4Keys())

	// LateResendFillsHole loses a packet of a publisher of a high bitrate, and
	// its resends until the player has got rtcLateBurst more packets: the
	// player gets the resend where it belongs, and nothing else is missing.
	check.Case(t, "LateResendFillsHole", check.Normal, func(c *check.C) {
		d := &rtc.Dropper{}
		pub, player := rtcConnectBoth(c, srs, streamName(c), &rtc.Options{Dropper: d}, nil)
		samples := rtcVideoSamples(c)
		lead := 0
		for samples[lead].DTS < rtcLead {
			lead++
		}
		stop := sendRTCSamples(c, samples[:lead], pub, player)
		waitPlayed(c, player, report.Until{VideoHeader: true, Keyframes: 1, VideoFrames: 5})
		stop()

		ssrc, before := pub.Recorder.Record().Sent(h264Mime).SSRC, pub.Recorder.Record().Sent(h264Mime).Packets
		free := srs.Burst(c)
		defer free()
		d.Drop(ssrc, 1, math.MaxInt)
		for _, s := range samples[lead:] {
			c.Must(pub.Write(s), "send the burst")
			if pub.Recorder.Record().Sent(h264Mime).Packets-len(d.Dropped(ssrc)) > before+rtcLateBurst {
				break
			}
		}

		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		_, err := player.Recorder.Until(ctx, func(rec *rtc.Record) bool {
			return rec.Received(h264Mime).Packets >= before+rtcLateBurst
		})
		c.Must(err, "get the burst")
		d.Drop(ssrc, 0, 0)

		rec := waitPlayerLate(c, player, 1)
		v := rec.Received(h264Mime)
		c.Check(len(v.Missed) == 1 && slices.Equal(v.Late, v.Missed), "missed %v, late %v, want the lost packet late", v.Missed, v.Late)
		c.CheckEqual(len(v.Repeated), 0, "sequence numbers that came again")
	})
}
