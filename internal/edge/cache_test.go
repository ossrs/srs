// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"testing"

	"srsx/internal/rtmp"
)

func edgeTestMetadata(t *testing.T, ts uint64, title string) *Message {
	t.Helper()
	name, err := rtmp.NewAmf0String("onMetaData").MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	data := rtmp.NewAmf0EcmaArray()
	data.Set("title", rtmp.NewAmf0String(title))
	values, err := data.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	return &Message{Type: rtmp.MessageTypeAMF0Data, Timestamp: ts, Payload: append(name, values...)}
}

func edgeTestVideo(ts uint64, payload ...byte) *Message {
	return &Message{Type: rtmp.MessageTypeVideo, Timestamp: ts, Payload: payload}
}

func edgeTestAudio(ts uint64, payload ...byte) *Message {
	return &Message{Type: rtmp.MessageTypeAudio, Timestamp: ts, Payload: payload}
}

// FLV video tag bytes: frame type and codec ID, then the AVC packet type.
func edgeTestAvcSequenceHeader(ts uint64) *Message {
	return edgeTestVideo(ts, 0x17, 0x00, 0, 0, 0, 0x01, 0x64)
}
func edgeTestAvcKeyframe(ts uint64) *Message { return edgeTestVideo(ts, 0x17, 0x01, 0, 0, 0, 0x65) }
func edgeTestAvcInter(ts uint64) *Message    { return edgeTestVideo(ts, 0x27, 0x01, 0, 0, 0, 0x41) }

// FLV audio tag bytes: sound format 10 (AAC), then the AAC packet type.
func edgeTestAacSequenceHeader(ts uint64) *Message {
	return edgeTestAudio(ts, 0xaf, 0x00, 0x12, 0x10)
}
func edgeTestAacRaw(ts uint64) *Message { return edgeTestAudio(ts, 0xaf, 0x01, 0x21) }

func edgeFeed(c *cache, msgs ...*Message) {
	for _, m := range msgs {
		c.Update(m)
	}
}

func edgeExpectDump(t *testing.T, c *cache, want ...*Message) {
	t.Helper()
	got := c.Dump()
	if len(got) != len(want) {
		t.Fatalf("dump has %v messages, want %v: %v", len(got), len(want), got)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("dump[%v] is %+v, want %+v", i, got[i], want[i])
		}
	}
}

func TestEdgeCache_LateViewerGetsHeadersThenGop(t *testing.T) {
	c := newCache(true)
	// The order an FFmpeg publish reaches a player of the origin.
	meta := edgeTestMetadata(t, 0, "live")
	vsh := edgeTestAvcSequenceHeader(0)
	ash := edgeTestAacSequenceHeader(0)
	key := edgeTestAvcKeyframe(0)
	a1 := edgeTestAacRaw(10)
	p1 := edgeTestAvcInter(40)
	a2 := edgeTestAacRaw(33)
	edgeFeed(c, meta, vsh, ash, key, a1, p1, a2)

	edgeExpectDump(t, c, meta, ash, vsh, key, a1, p1, a2)
}

func TestEdgeCache_EmptyBeforeAnyMessage(t *testing.T) {
	edgeExpectDump(t, newCache(true))
}

func TestEdgeCache_KeyframeResetsGop(t *testing.T) {
	c := newCache(true)
	vsh := edgeTestAvcSequenceHeader(0)
	ash := edgeTestAacSequenceHeader(0)
	edgeFeed(c, vsh, ash, edgeTestAvcKeyframe(0), edgeTestAacRaw(10), edgeTestAvcInter(40))

	key2 := edgeTestAvcKeyframe(2000)
	a := edgeTestAacRaw(2010)
	p := edgeTestAvcInter(2040)
	edgeFeed(c, key2, a, p)

	edgeExpectDump(t, c, ash, vsh, key2, a, p)
}

func TestEdgeCache_NewSequenceHeaderReplacesOld(t *testing.T) {
	c := newCache(true)
	edgeFeed(c, edgeTestMetadata(t, 0, "first"), edgeTestAvcSequenceHeader(0), edgeTestAacSequenceHeader(0))
	edgeFeed(c, edgeTestAvcKeyframe(0), edgeTestAvcInter(40))

	// The publisher restarts its encoder, so the origin sends new headers before the next keyframe.
	meta2 := edgeTestMetadata(t, 5000, "second")
	vsh2 := edgeTestVideo(5000, 0x17, 0x00, 0, 0, 0, 0x01, 0x4d)
	ash2 := edgeTestAudio(5000, 0xaf, 0x00, 0x11, 0x90)
	key2 := edgeTestAvcKeyframe(5000)
	edgeFeed(c, meta2, vsh2, ash2, key2)

	edgeExpectDump(t, c, meta2, ash2, vsh2, key2)
}

func TestEdgeCache_GopOffKeepsHeadersOnly(t *testing.T) {
	c := newCache(false)
	meta := edgeTestMetadata(t, 0, "live")
	vsh := edgeTestAvcSequenceHeader(0)
	ash := edgeTestAacSequenceHeader(0)
	edgeFeed(c, meta, vsh, ash, edgeTestAvcKeyframe(0), edgeTestAacRaw(10), edgeTestAvcInter(40))

	edgeExpectDump(t, c, meta, ash, vsh)
}

func TestEdgeCache_NoGopBeforeFirstKeyframe(t *testing.T) {
	c := newCache(true)
	vsh := edgeTestAvcSequenceHeader(0)
	ash := edgeTestAacSequenceHeader(0)
	// A pull that starts in the middle of a GOP, such as after an origin republish.
	edgeFeed(c, vsh, ash, edgeTestAacRaw(10), edgeTestAvcInter(40))
	edgeExpectDump(t, c, ash, vsh)

	key := edgeTestAvcKeyframe(2000)
	edgeFeed(c, key)
	edgeExpectDump(t, c, ash, vsh, key)
}

func TestEdgeCache_AudioOnlyStreamKeepsHeadersOnly(t *testing.T) {
	c := newCache(true)
	meta := edgeTestMetadata(t, 0, "radio")
	ash := edgeTestAacSequenceHeader(0)
	edgeFeed(c, meta, ash, edgeTestAacRaw(0), edgeTestAacRaw(23), edgeTestAacRaw(46))

	edgeExpectDump(t, c, meta, ash)
}

func TestEdgeCache_OverlongGopDroppedUntilNextKeyframe(t *testing.T) {
	c := newCache(true)
	c.maxGopMessages = 3
	vsh := edgeTestAvcSequenceHeader(0)
	edgeFeed(c, vsh, edgeTestAvcKeyframe(0), edgeTestAvcInter(40), edgeTestAvcInter(80))
	if got := len(c.Dump()); got != 4 {
		t.Fatalf("dump has %v messages, want 4 at the limit", got)
	}

	edgeFeed(c, edgeTestAvcInter(120))
	edgeExpectDump(t, c, vsh)

	edgeFeed(c, edgeTestAvcInter(160))
	edgeExpectDump(t, c, vsh)

	key := edgeTestAvcKeyframe(200)
	edgeFeed(c, key)
	edgeExpectDump(t, c, vsh, key)
}

func TestEdgeCache_VideoCodecs(t *testing.T) {
	cases := []struct {
		name  string
		sh    []byte
		key   []byte
		inter []byte
	}{
		// Codec ID 12 is the HEVC ID that SRS and FFmpeg use in legacy FLV.
		{"legacy HEVC", []byte{0x1c, 0x00, 0, 0, 0, 0x01}, []byte{0x1c, 0x01, 0, 0, 0, 0x26}, []byte{0x2c, 0x01, 0, 0, 0, 0x02}},
		// Enhanced RTMP: bit 7 set, frame type in bits 4-6, packet type in bits 0-3, then the FourCC.
		{"enhanced HEVC", []byte{0x90, 'h', 'v', 'c', '1', 0x01}, []byte{0x91, 'h', 'v', 'c', '1', 0, 0, 0, 0x26}, []byte{0xa1, 'h', 'v', 'c', '1', 0, 0, 0, 0x02}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			c := newCache(true)
			vsh := edgeTestVideo(0, tc.sh...)
			edgeFeed(c, vsh, edgeTestVideo(0, tc.key...), edgeTestVideo(40, tc.inter...))

			key := edgeTestVideo(2000, tc.key...)
			inter := edgeTestVideo(2040, tc.inter...)
			edgeFeed(c, key, inter)

			edgeExpectDump(t, c, vsh, key, inter)
		})
	}
}

func TestEdgeCache_EmptyMediaMessages(t *testing.T) {
	c := newCache(true)
	vsh := edgeTestAvcSequenceHeader(0)
	ash := edgeTestAacSequenceHeader(0)
	key := edgeTestAvcKeyframe(0)
	edgeFeed(c, vsh, ash, key)

	// A truncated upstream message is not a header or keyframe; it stays in the GOP.
	emptyVideo := edgeTestVideo(40)
	emptyAudio := edgeTestAudio(50)
	emptyData := &Message{Type: rtmp.MessageTypeAMF0Data, Timestamp: 60}
	edgeFeed(c, emptyVideo, emptyAudio, emptyData)

	edgeExpectDump(t, c, ash, vsh, key, emptyVideo, emptyAudio, emptyData)
}
