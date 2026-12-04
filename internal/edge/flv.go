// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"encoding/binary"

	"srsx/internal/rtmp"
)

// The FLV header and PreviousTagSize0, see video_file_format_spec_v10_1.pdf.
func FLVHeader(hasAudio, hasVideo bool) []byte {
	var flags byte
	if hasAudio {
		flags |= 0x04
	}
	if hasVideo {
		flags |= 0x01
	}
	return []byte{'F', 'L', 'V', 0x01, flags, 0, 0, 0, 9, 0, 0, 0, 0}
}

// A tag and its PreviousTagSize. The timestamp is 32 bits, the low 24 then the
// extension byte, and the stream ID is always 0. An RTMP message length is 24
// bits, as the tag's data size.
func FLVTag(m *Message) []byte {
	size := len(m.Payload)
	ts := uint32(m.Timestamp)

	b := make([]byte, 11+size+4)
	b[0] = byte(m.Type)
	b[1], b[2], b[3] = byte(size>>16), byte(size>>8), byte(size)
	b[4], b[5], b[6], b[7] = byte(ts>>16), byte(ts>>8), byte(ts), byte(ts>>24)
	copy(b[11:], m.Payload)
	binary.BigEndian.PutUint32(b[11+size:], uint32(11+size))
	return b
}

// The flags follow the media in the cache at join. Before the upstream sends
// any media, both are set, as the C++ server does when it cannot tell.
func FLVHeaderFlags(msgs []*Message) (hasAudio, hasVideo bool) {
	for _, m := range msgs {
		switch m.Type {
		case rtmp.MessageTypeAudio:
			hasAudio = true
		case rtmp.MessageTypeVideo:
			hasVideo = true
		}
	}
	if !hasAudio && !hasVideo {
		return true, true
	}
	return hasAudio, hasVideo
}
