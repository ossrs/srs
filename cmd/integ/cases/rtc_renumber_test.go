// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT

package cases

import (
	"context"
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

// rtcShortPublish is the media of each publish of a republish case: fewer
// packets of a track than the 128 that SRS takes as a late packet, not a new stream.
const rtcShortPublish = time.Second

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
