// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"fmt"
	"net/http"
	"net/url"
	"path"
	"sync"
	"time"

	"srsx/internal/edge"
	"srsx/internal/errors"
	"srsx/internal/logger"
	"srsx/internal/utils"
)

// The RTMP play request of an HTTP-FLV request, so RTMP and HTTP-FLV viewers of a
// stream share a hub. Like SRS, the tcUrl is of the vhost of the HTTP request,
// and the query goes to the origin with the stream name, as an RTMP player
// sends it.
func edgePlayRequestOfHTTP(r *http.Request) (*edge.PlayRequest, error) {
	unifiedURL, fullURL := utils.ConvertURLToStreamURL(r)
	u, err := url.Parse(unifiedURL)
	if err != nil {
		return nil, errors.Wrapf(err, "parse %v", fullURL)
	}

	app, streamName := path.Dir(u.Path), path.Base(u.Path)
	if app == "/" || app == "." || streamName == "/" || streamName == "." {
		return nil, errors.Errorf("no app or stream in %v", fullURL)
	}

	if r.URL.RawQuery != "" {
		streamName = fmt.Sprintf("%v?%v", streamName, r.URL.RawQuery)
	}
	return &edge.PlayRequest{TcUrl: fmt.Sprintf("rtmp://%v%v", u.Host, app), StreamName: streamName, Protocol: "flv"}, nil
}

// The RTMP server owns the edge hubs and makes them in its Run, so the HTTP
// stream server takes them in its own Run, which must come after.
func WithEdgeHubsOf(rtmpServer RTMPProxyServer) func(*httpStreamProxyServer) {
	return func(v *httpStreamProxyServer) {
		v.edgeHubsOf = rtmpServer
	}
}

func (v *httpStreamProxyServer) serveEdgeFLV(ctx context.Context, w http.ResponseWriter, r *http.Request) {
	defer r.Body.Close()

	if ok := utils.ApiCORS(ctx, w, r); ok {
		return
	}

	req, err := edgePlayRequestOfHTTP(r)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	logger.Debug(ctx, "HTTP-FLV edge viewer from %v for %v/%v", r.RemoteAddr, req.TcUrl, req.StreamName)

	viewer, err := v.edgeHubs.Join(ctx, req)
	if err != nil {
		utils.ApiError(ctx, w, r, errors.Wrapf(err, "join edge hub, tcUrl=%v, stream=%v", req.TcUrl, req.StreamName))
		return
	}
	defer viewer.Leave()

	// After the status line, an error only ends the response.
	if err := v.writeEdgeFLV(ctx, w, r, viewer); err != nil {
		logger.Warn(ctx, "HTTP-FLV edge viewer err %+v", err)
	} else {
		logger.Debug(ctx, "HTTP-FLV edge viewer disconnected")
	}
}

func (v *httpStreamProxyServer) writeEdgeFLV(ctx context.Context, w http.ResponseWriter, r *http.Request, viewer *edge.Viewer) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	stop := context.AfterFunc(r.Context(), cancel)
	defer stop()

	// A deadline in the past ends a write blocked on a stalled client, once the
	// hub closes the viewer. A writer that does not support deadlines, such as
	// a test recorder, has no timeout.
	rc := http.NewResponseController(w)
	var lock sync.Mutex
	var closed bool
	deadline := func() {
		lock.Lock()
		defer lock.Unlock()
		if closed {
			rc.SetWriteDeadline(time.Unix(1, 0))
		} else {
			rc.SetWriteDeadline(time.Now().Add(v.edgeWriteTimeout))
		}
	}
	go func() {
		select {
		case <-viewer.Done():
			lock.Lock()
			defer lock.Unlock()
			closed = true
			rc.SetWriteDeadline(time.Unix(1, 0))
		case <-ctx.Done():
		}
	}()

	write := func(b []byte) error {
		deadline()
		if _, err := w.Write(b); err != nil {
			return err
		}
		return rc.Flush()
	}

	w.Header().Set("Content-Type", "video/x-flv")
	w.WriteHeader(http.StatusOK)

	hasAudio, hasVideo := edge.FLVHeaderFlags(viewer.Pending())
	if err := write(edge.FLVHeader(hasAudio, hasVideo)); err != nil {
		return v.edgeFLVError(ctx, viewer, errors.Wrapf(err, "write FLV header"))
	}
	logger.Debug(ctx, "HTTP-FLV edge viewer starts, audio=%v, video=%v", hasAudio, hasVideo)

	for {
		m, err := viewer.Read(ctx)
		if err != nil {
			return v.edgeFLVError(ctx, viewer, errors.Wrapf(err, "read edge hub"))
		}
		if err := write(edge.FLVTag(m)); err != nil {
			return v.edgeFLVError(ctx, viewer, errors.Wrapf(err, "write FLV tag"))
		}
	}
}

// The hub's reason wins over the write error it caused; a client that left
// is no error.
func (v *httpStreamProxyServer) edgeFLVError(ctx context.Context, viewer *edge.Viewer, err error) error {
	select {
	case <-viewer.Done():
		return errors.Wrapf(viewer.Err(), "edge viewer")
	default:
	}
	if ctx.Err() != nil || utils.IsClosedNetworkError(err) || utils.IsPeerClosedError(err) {
		return nil
	}
	return err
}
