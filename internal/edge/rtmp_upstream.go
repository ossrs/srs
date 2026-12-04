// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"

	"srsx/internal/errors"
	"srsx/internal/lb"
	"srsx/internal/rtmp"
)

// An RTMP play of a stream on an origin, after the handshake and the play
// command.
type RTMPPlay interface {
	ReadMessage(ctx context.Context) (rtmp.Message, error)
	Close() error
}

// Dials the origin over RTMP and plays the stream. Closing the play stops a
// blocked ReadMessage.
type RTMPDial func(ctx context.Context, origin *lb.OriginServer, req *PlayRequest) (RTMPPlay, error)

type rtmpUpstream struct {
	play RTMPPlay
}

func dialRTMPUpstream(ctx context.Context, dial RTMPDial, origin *lb.OriginServer, req *PlayRequest) (upstream, error) {
	if dial == nil {
		return nil, errors.Errorf("no rtmp dial for %v/%v", req.TcUrl, req.StreamName)
	}

	play, err := dial(ctx, origin, req)
	if err != nil {
		return nil, errors.Wrapf(err, "connect origin %v/%v", req.TcUrl, req.StreamName)
	}
	return &rtmpUpstream{play: play}, nil
}

func (v *rtmpUpstream) Read(ctx context.Context) (*Message, error) {
	for {
		m, err := v.play.ReadMessage(ctx)
		if err != nil {
			return nil, errors.Wrapf(err, "read origin message")
		}

		switch m.MessageType() {
		case rtmp.MessageTypeAudio, rtmp.MessageTypeVideo, rtmp.MessageTypeAMF0Data:
			return &Message{Type: m.MessageType(), Timestamp: m.Timestamp(), Payload: m.Payload()}, nil
		}
	}
}

func (v *rtmpUpstream) Close() error {
	return v.play.Close()
}
