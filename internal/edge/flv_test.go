// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bytes"
	"testing"
)

func TestEdgeFLV_HeaderBytes(t *testing.T) {
	for _, c := range []struct {
		hasAudio, hasVideo bool
		flags              byte
	}{{true, true, 0x05}, {true, false, 0x04}, {false, true, 0x01}} {
		want := []byte{'F', 'L', 'V', 0x01, c.flags, 0, 0, 0, 9, 0, 0, 0, 0}
		if got := FLVHeader(c.hasAudio, c.hasVideo); !bytes.Equal(got, want) {
			t.Fatalf("audio=%v video=%v: header %x, want %x", c.hasAudio, c.hasVideo, got, want)
		}
	}
}

func TestEdgeFLV_TagBytes(t *testing.T) {
	// The low 24 bits of the timestamp come first, then the extension byte.
	m := edgeTestVideo(0x12345678, 0x17, 0x01, 0, 0, 0, 0x65)
	want := []byte{
		9, 0, 0, 6, 0x34, 0x56, 0x78, 0x12, 0, 0, 0,
		0x17, 0x01, 0, 0, 0, 0x65,
		0, 0, 0, 17,
	}
	if got := FLVTag(m); !bytes.Equal(got, want) {
		t.Fatalf("tag %x, want %x", got, want)
	}

	audio := edgeTestAacRaw(23)
	want = []byte{8, 0, 0, 3, 0, 0, 23, 0, 0, 0, 0, 0xaf, 0x01, 0x21, 0, 0, 0, 14}
	if got := FLVTag(audio); !bytes.Equal(got, want) {
		t.Fatalf("audio tag %x, want %x", got, want)
	}
}

func TestEdgeFLV_HeaderFlagsFromCache(t *testing.T) {
	metadata := edgeTestMetadata(t, 0, "live")
	for _, c := range []struct {
		name               string
		msgs               []*Message
		hasAudio, hasVideo bool
	}{
		{"empty cache", nil, true, true},
		{"metadata only", []*Message{metadata}, true, true},
		{"audio only", []*Message{metadata, edgeTestAacSequenceHeader(0)}, true, false},
		{"video only", []*Message{metadata, edgeTestAvcSequenceHeader(0), edgeTestAvcKeyframe(0)}, false, true},
		{"audio and video", []*Message{edgeTestAacSequenceHeader(0), edgeTestAvcSequenceHeader(0)}, true, true},
	} {
		hasAudio, hasVideo := FLVHeaderFlags(c.msgs)
		if hasAudio != c.hasAudio || hasVideo != c.hasVideo {
			t.Fatalf("%v: audio=%v video=%v, want audio=%v video=%v", c.name, hasAudio, hasVideo, c.hasAudio, c.hasVideo)
		}
	}
}
