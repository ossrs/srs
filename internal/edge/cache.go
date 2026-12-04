// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"srsx/internal/rtmp"
)

// The default gop_cache_max_frames of the C++ server.
const maxGopMessages = 2500

// A media message of the hub. RTMP message types and FLV tag types share the
// values 8 (audio), 9 (video) and 18 (script data), so both upstreams and both
// viewer kinds use it.
type Message struct {
	Type      rtmp.MessageType
	Timestamp uint64
	Payload   []byte
}

func (v *Message) isMetadata() bool {
	if v.Type != rtmp.MessageTypeAMF0Data {
		return false
	}
	name := rtmp.NewAmf0String("")
	if err := name.UnmarshalBinary(v.Payload); err != nil {
		return false
	}
	return name.String() == "onMetaData"
}

// See rtmp_specification_1.0.pdf and https://github.com/veovera/enhanced-rtmp: bit 7
// marks the enhanced header, whose low 4 bits are the packet type. Legacy codec ID 7
// is AVC and 12 is HEVC, as SRS and FFmpeg use it.
func (v *Message) isVideoSequenceHeader() bool {
	if v.Type != rtmp.MessageTypeVideo || len(v.Payload) < 2 {
		return false
	}
	b := v.Payload[0]
	if b&0x80 != 0 {
		return (b>>4)&0x07 == 1 && b&0x0f == 0
	}
	codecID := b & 0x0f
	return b>>4 == 1 && (codecID == 7 || codecID == 12) && v.Payload[1] == 0
}

func (v *Message) isVideoKeyframe() bool {
	if v.Type != rtmp.MessageTypeVideo || len(v.Payload) < 1 {
		return false
	}
	return (v.Payload[0]&0x7f)>>4 == 1
}

// Sound format 10 is AAC, whose second byte 0 marks the sequence header.
func (v *Message) isAudioSequenceHeader() bool {
	if v.Type != rtmp.MessageTypeAudio || len(v.Payload) < 2 {
		return false
	}
	return v.Payload[0]>>4 == 10 && v.Payload[1] == 0
}

// The cache of a hub, so a late viewer can decode from its first frame. The hub
// serializes Update and Dump.
type cache struct {
	gopCache       bool
	maxGopMessages int

	metadata    *Message
	audioHeader *Message
	videoHeader *Message
	gop         []*Message
}

func newCache(gopCache bool) *cache {
	return &cache{gopCache: gopCache, maxGopMessages: maxGopMessages}
}

func (v *cache) Update(m *Message) {
	if m.isMetadata() {
		v.metadata = m
		return
	}
	if m.isAudioSequenceHeader() {
		v.audioHeader = m
		return
	}
	if m.isVideoSequenceHeader() {
		v.videoHeader = m
		return
	}

	if !v.gopCache {
		return
	}
	if m.isVideoKeyframe() {
		v.gop = nil
	} else if len(v.gop) == 0 {
		return
	}

	v.gop = append(v.gop, m)
	if len(v.gop) > v.maxGopMessages {
		v.gop = nil
	}
}

func (v *cache) Dump() []*Message {
	var msgs []*Message
	for _, m := range []*Message{v.metadata, v.audioHeader, v.videoHeader} {
		if m != nil {
			msgs = append(msgs, m)
		}
	}
	return append(msgs, v.gop...)
}
