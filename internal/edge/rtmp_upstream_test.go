// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bytes"
	"context"
	"encoding/binary"
	"testing"

	"srsx/internal/rtmp"
)

// One RTMP chunk of format 0 on chunk stream 4, so the payload must fit the
// default chunk size of 128 bytes.
func edgeTestChunk(typ rtmp.MessageType, ts uint32, payload []byte) []byte {
	b := []byte{0x04, byte(ts >> 16), byte(ts >> 8), byte(ts),
		byte(len(payload) >> 16), byte(len(payload) >> 8), byte(len(payload)), byte(typ)}
	b = binary.LittleEndian.AppendUint32(b, 1)
	return append(b, payload...)
}

type edgeTestConn struct {
	*bytes.Reader
	closed bool
}

func (v *edgeTestConn) Write(p []byte) (int, error) { return len(p), nil }
func (v *edgeTestConn) Close() error {
	v.closed = true
	return nil
}

type edgeTestRTMPPlay struct {
	rtmp.Protocol
	conn *edgeTestConn
}

func (v *edgeTestRTMPPlay) Close() error {
	return v.conn.Close()
}

func TestEdgeRTMPUpstream_ReadsMediaOnly(t *testing.T) {
	metadata := edgeTestMetadata(t, 0, "live")
	var wire []byte
	wire = append(wire, edgeTestChunk(rtmp.MessageTypeAMF0Command, 0, []byte{0x02, 0x00, 0x08, 'o', 'n', 'S', 't', 'a', 't', 'u', 's'})...)
	wire = append(wire, edgeTestChunk(rtmp.MessageTypeAMF0Data, 0, metadata.Payload)...)
	wire = append(wire, edgeTestChunk(rtmp.MessageTypeUserControl, 0, []byte{0x00, 0x00, 0x00, 0x00, 0x00, 0x01})...)
	wire = append(wire, edgeTestChunk(rtmp.MessageTypeAudio, 23, []byte{0xaf, 0x01, 0x21})...)
	wire = append(wire, edgeTestChunk(rtmp.MessageTypeVideo, 40, []byte{0x17, 0x01, 0x00})...)

	conn := &edgeTestConn{Reader: bytes.NewReader(wire)}
	up := &rtmpUpstream{play: &edgeTestRTMPPlay{Protocol: rtmp.NewProtocol(conn), conn: conn}}

	want := []*Message{
		{Type: rtmp.MessageTypeAMF0Data, Timestamp: 0, Payload: metadata.Payload},
		{Type: rtmp.MessageTypeAudio, Timestamp: 23, Payload: []byte{0xaf, 0x01, 0x21}},
		{Type: rtmp.MessageTypeVideo, Timestamp: 40, Payload: []byte{0x17, 0x01, 0x00}},
	}
	for i, w := range want {
		m, err := up.Read(context.Background())
		if err != nil {
			t.Fatalf("read %v: %+v", i, err)
		}
		if m.Type != w.Type || m.Timestamp != w.Timestamp || !bytes.Equal(m.Payload, w.Payload) {
			t.Fatalf("message %v got %+v, want %+v", i, m, w)
		}
	}
	if _, err := up.Read(context.Background()); err == nil {
		t.Fatal("read past the end succeeded")
	}

	up.Close()
	if !conn.closed {
		t.Fatal("close left the origin connection open")
	}
}
