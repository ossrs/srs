// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"io"
	"net"
	"sync"
	"time"

	"srsx/internal/edge"
	"srsx/internal/errors"
	"srsx/internal/lb"
	"srsx/internal/logger"
	"srsx/internal/rtmp"
	"srsx/internal/utils"
)

const edgeViewerChunkSize = 60000

const edgeViewerWriteTimeout = 30 * time.Second

func dialEdgeRTMPOrigin(ctx context.Context, origin *lb.OriginServer, req *edge.PlayRequest) (edge.RTMPPlay, error) {
	backend := newRTMPClientToBackend(func(c *rtmpClientToBackend) {
		c.typ = RTMPClientTypeViewer
	})

	// The handshake and play ignore ctx, so closing the connection is what stops
	// a hub whose origin accepts but never answers.
	stopClosingConn := func() bool { return false }
	defer func() { stopClosingConn() }()

	dial := backend.dial
	backend.dial = func(ctx context.Context, ip string, port int) (io.ReadWriteCloser, error) {
		c, err := dial(ctx, ip, port)
		if err == nil {
			stopClosingConn = context.AfterFunc(ctx, func() { c.Close() })
		}
		return c, err
	}

	if err := backend.ConnectTo(ctx, origin, req.TcUrl, req.StreamName); err != nil {
		backend.Close()
		return nil, err
	}
	return backend, nil
}

func (v *rtmpConnection) serveEdgeViewer(ctx context.Context, conn net.Conn, client rtmp.Protocol, tcUrl, streamName string, streamID int) error {
	viewer, err := v.edgeHubs.Join(ctx, &edge.PlayRequest{TcUrl: tcUrl, StreamName: streamName, Protocol: "rtmp"})
	if err != nil {
		return errors.Wrapf(err, "join edge hub, tcUrl=%v, stream=%v", tcUrl, streamName)
	}
	defer viewer.Leave()

	ctx, cancel := context.WithCancel(ctx)
	defer cancel()

	// A viewer the hub closes may be blocked in a write to a stalled client.
	go func() {
		select {
		case <-viewer.Done():
			conn.Close()
		case <-ctx.Done():
		}
	}()

	var wg sync.WaitGroup
	var readErr error
	wg.Add(1)
	go func() {
		defer wg.Done()
		defer cancel()
		for {
			if _, err := client.ReadMessage(ctx); err != nil {
				readErr = err
				return
			}
		}
	}()

	writeErr := v.writeEdgeViewer(ctx, conn, client, viewer, streamID)
	clientEnded := ctx.Err() != nil
	cancel()
	conn.Close()
	wg.Wait()

	select {
	case <-viewer.Done():
		return errors.Wrapf(viewer.Err(), "edge viewer")
	default:
	}

	err = writeErr
	if clientEnded {
		err = readErr
	}
	if err == nil || utils.IsClosedNetworkError(err) || utils.IsPeerClosedError(err) {
		logger.Debug(ctx, "RTMP edge viewer disconnected")
		return nil
	}
	return errors.Wrapf(err, "edge viewer")
}

func (v *rtmpConnection) writeEdgeViewer(ctx context.Context, conn net.Conn, client rtmp.Protocol, viewer *edge.Viewer, streamID int) error {
	deadline := func() {
		conn.SetWriteDeadline(time.Now().Add(v.edgeWriteTimeout))
	}

	deadline()
	if err := client.WritePacket(ctx, newPlayStartPacket(), streamID); err != nil {
		return errors.Wrapf(err, "start play")
	}

	chunk := rtmp.NewSetChunkSize()
	chunk.ChunkSize = edgeViewerChunkSize
	deadline()
	if err := client.WritePacket(ctx, chunk, 0); err != nil {
		return errors.Wrapf(err, "write set chunk size")
	}
	logger.Debug(ctx, "RTMP edge viewer starts, stream id=%v", streamID)

	for {
		m, err := viewer.Read(ctx)
		if err != nil {
			return errors.Wrapf(err, "read edge hub")
		}

		deadline()
		if err := client.WriteMessage(ctx, rtmp.NewMediaMessage(streamID, m.Type, m.Timestamp, m.Payload)); err != nil {
			return errors.Wrapf(err, "write message")
		}
	}
}
