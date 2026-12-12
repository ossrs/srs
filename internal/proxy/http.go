// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package proxy

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	stdErrors "errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"strconv"
	"strings"
	stdSync "sync"
	"time"

	"srsx/internal/clock"
	"srsx/internal/edge"
	"srsx/internal/env"
	"srsx/internal/errors"
	"srsx/internal/hooks"
	"srsx/internal/lb"
	"srsx/internal/logger"
	"srsx/internal/sync"
	"srsx/internal/utils"
	"srsx/internal/version"
)

type HTTPStreamProxyServer interface {
	Run(ctx context.Context) error
	Close() error
}

type httpServer interface {
	ListenAndServe() error
	Shutdown(ctx context.Context) error
}

func buildBackendHTTPURL(ip string, port int, path string) string {
	return fmt.Sprintf("http://%v:%v%s", ip, port, path)
}

// The Connection header can name more hop-by-hop fields.
func copyBackendResponseHeaders(dst, src http.Header) {
	hopByHop := map[string]bool{
		"Connection":          true,
		"Proxy-Connection":    true,
		"Keep-Alive":          true,
		"Proxy-Authenticate":  true,
		"Proxy-Authorization": true,
		"Te":                  true,
		"Trailer":             true,
		"Transfer-Encoding":   true,
		"Upgrade":             true,
	}
	for _, value := range src.Values("Connection") {
		for _, name := range strings.Split(value, ",") {
			if name = strings.TrimSpace(name); name != "" {
				hopByHop[http.CanonicalHeaderKey(name)] = true
			}
		}
	}

	for name, values := range src {
		name = http.CanonicalHeaderKey(name)
		if hopByHop[name] {
			continue
		}

		dst.Del(name)
		for _, value := range values {
			dst.Add(name, value)
		}
	}
}

// These headers describe the backend's body, not the rewritten one.
func repairRewrittenResponseHeaders(header http.Header, contentLength int) {
	for _, name := range []string{
		"Accept-Ranges",
		"Content-Digest",
		"Content-Encoding",
		"Content-MD5",
		"Content-Range",
		"Digest",
		"ETag",
		"Repr-Digest",
	} {
		header.Del(name)
	}
	header.Set("Content-Length", strconv.Itoa(contentLength))
}

type httpStreamProxyServer struct {
	environment  env.ProxyEnvironment
	loadBalancer lb.OriginLoadBalancer
	hooks        *hooks.Hooks

	server              httpServer
	gracefulQuitTimeout time.Duration
	wg                  stdSync.WaitGroup

	// The HLS sessions this proxy serves, by spbhid: those it started, and those
	// of other proxies, which the load balancer shares, as an L7 load balancer
	// may send each request of a viewer to another proxy.
	hlsSessions   sync.Map[string, *hlsSession]
	hlsSessionTTL time.Duration
	// Stops the timer that ends idle HLS sessions; set by Run.
	stopTimer context.CancelFunc

	// The RTMP server that owns the edge hubs; Run takes them from it.
	edgeHubsOf RTMPProxyServer
	// Nil with the edge off.
	edgeHubs         *edge.Hubs
	edgeWriteTimeout time.Duration

	// Tests replace these funcs; a fake newServer binds no real port.
	shutdown         func(ctx context.Context) error
	newServer        func(addr string) (httpServer, *http.ServeMux)
	createHLSSession func(ctx context.Context, streamURL, fullURL string) *hlsSession
	newFlvTsConn     func(ctx context.Context) *httpFlvTsConnection
}

func NewHTTPStreamProxyServer(environment env.ProxyEnvironment, loadBalancer lb.OriginLoadBalancer, gracefulQuitTimeout time.Duration, opts ...func(*httpStreamProxyServer)) HTTPStreamProxyServer {
	v := &httpStreamProxyServer{
		environment:         environment,
		loadBalancer:        loadBalancer,
		gracefulQuitTimeout: gracefulQuitTimeout,
		hooks:               hooks.NewFromEnv(environment),
		hlsSessions:         sync.NewMap[string, *hlsSession](),
		edgeWriteTimeout:    edgeViewerWriteTimeout,
	}

	// Reads v.server at call time, since Run sets it later.
	v.shutdown = func(ctx context.Context) error {
		return v.server.Shutdown(ctx)
	}
	v.newServer = func(addr string) (httpServer, *http.ServeMux) {
		mux := http.NewServeMux()
		return &http.Server{Addr: addr, Handler: mux}, mux
	}
	v.createHLSSession = func(ctx context.Context, streamURL, fullURL string) *hlsSession {
		return newHLSSession(func(s *hlsSession) {
			s.ctx = ctx
			s.loadBalancer = v.loadBalancer
			s.SRSProxyBackendHLSID = newSPBHID()
			s.StreamURL, s.FullURL = streamURL, fullURL
		})
	}
	v.newFlvTsConn = func(ctx context.Context) *httpFlvTsConnection {
		return newHTTPFlvTsConnection(func(c *httpFlvTsConnection) {
			c.ctx = ctx
			c.loadBalancer = v.loadBalancer
		})
	}

	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *httpStreamProxyServer) Close() error {
	if v.stopTimer != nil {
		v.stopTimer()
	}

	ctx, cancel := context.WithTimeout(context.Background(), v.gracefulQuitTimeout)
	defer cancel()
	v.shutdown(ctx)

	v.wg.Wait()
	return nil
}

func (v *httpStreamProxyServer) Run(ctx context.Context) error {
	addr := v.environment.HttpServer()
	if !strings.Contains(addr, ":") {
		addr = ":" + addr
	}

	hlsSessionTTL, err := lb.ParseHLSSessionTTL(v.environment.HLSSessionTTL())
	if err != nil {
		return err
	}
	v.hlsSessionTTL = hlsSessionTTL

	server, mux := v.newServer(addr)
	v.server = server
	logger.Debug(ctx, "HTTP Stream server listen at %v", addr)

	if rtmpServer, ok := v.edgeHubsOf.(*rtmpProxyServer); ok && rtmpServer.edgeHubs != nil {
		v.edgeHubs = rtmpServer.edgeHubs
		logger.Debug(ctx, "HTTP-FLV edge on, sharing the RTMP edge hubs")
	}

	// HTTP has no end of an HLS viewer, which only stops fetching.
	timerCtx, stopTimer := context.WithCancel(ctx)
	v.stopTimer = stopTimer
	v.wg.Add(1)
	go func() {
		defer v.wg.Done()
		ctx := timerCtx

		ticker := time.NewTicker(min(hlsIdleCheckInterval, v.hlsSessionTTL/4))
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				v.expireHLSSessions(time.Time{})
				return
			case now := <-ticker.C:
				v.expireHLSSessions(now)
			}
		}
	}()

	go func() {
		ctxParent := ctx
		<-ctxParent.Done()

		ctx, cancel := context.WithTimeout(context.Background(), v.gracefulQuitTimeout)
		defer cancel()

		v.shutdown(ctx)
	}()

	// Also used as a health check.
	logger.Debug(ctx, "Handle /api/v1/versions by %v", addr)
	mux.HandleFunc("/api/v1/versions", func(w http.ResponseWriter, r *http.Request) {
		type Response struct {
			Code int    `json:"code"`
			PID  string `json:"pid"`
			Data struct {
				Major    int    `json:"major"`
				Minor    int    `json:"minor"`
				Revision int    `json:"revision"`
				Version  string `json:"version"`
			} `json:"data"`
		}

		res := Response{Code: 0, PID: fmt.Sprintf("%v", os.Getpid())}
		res.Data.Major = version.VersionMajor()
		res.Data.Minor = version.VersionMinor()
		res.Data.Revision = version.VersionRevision()
		res.Data.Version = version.Version()

		utils.ApiResponse(ctx, w, r, &res)
	})

	var staticServer http.Handler
	if staticFiles := v.environment.StaticFiles(); staticFiles != "" {
		if _, err := os.Stat(staticFiles); err != nil {
			return errors.Wrapf(err, "invalid static files %v", staticFiles)
		}

		staticServer = http.FileServer(http.Dir(staticFiles))
		logger.Debug(ctx, "Handle static files at %v", staticFiles)
	}

	logger.Debug(ctx, "Handle / by %v", addr)
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".m3u8") ||
			strings.HasSuffix(r.URL.Path, ".flv") ||
			strings.HasSuffix(r.URL.Path, ".ts") {
			if byPath, byQuery := streamOfPathAndQuery(r); byPath != byQuery {
				http.Error(w, fmt.Sprintf("query names %v, not %v", byQuery, byPath), http.StatusBadRequest)
				return
			}
		}

		if strings.HasSuffix(r.URL.Path, ".m3u8") {
			v.serveHLSPlaylist(ctx, w, r)
			return
		}

		if strings.HasSuffix(r.URL.Path, ".flv") ||
			strings.HasSuffix(r.URL.Path, ".ts") {
			// Only the playlists the proxy rewrites give ts URLs a spbhid.
			if spbhid := r.URL.Query().Get("spbhid"); spbhid != "" {
				v.serveHLSSegment(ctx, w, r, spbhid)
				return
			}

			playerCtx := logger.WithContext(ctx)
			hookType := "ts-play"
			if strings.HasSuffix(r.URL.Path, ".flv") {
				hookType = "flv-play"
			}

			hookClient, ok := v.onHTTPPlay(playerCtx, w, r, hookType)
			if !ok {
				return
			}
			defer v.hooks.OnStop(playerCtx, hookClient)

			// HTTP-TS keeps the pass-through with the edge on.
			if v.edgeHubs != nil && strings.HasSuffix(r.URL.Path, ".flv") {
				v.serveEdgeFLV(playerCtx, w, r)
				return
			}

			v.newFlvTsConn(playerCtx).ServeHTTP(w, r)
			return
		}

		if staticServer != nil {
			staticServer.ServeHTTP(w, r)
			return
		}

		http.NotFound(w, r)
	})

	v.wg.Add(1)
	go func() {
		defer v.wg.Done()

		err := v.server.ListenAndServe()
		if err != nil {
			if err == http.ErrServerClosed {
				logger.Debug(ctx, "HTTP Stream server done")
			} else if ctx.Err() != nil {
				logger.Debug(ctx, "HTTP Stream server done with context canceled")
			} else {
				// TODO: If HTTP Stream server closed unexpectedly, we should notice the main loop to quit.
				logger.Warn(ctx, "HTTP Stream accept err %+v", err)
			}
		}
	}()

	return nil
}

// How often the HTTP server looks for HLS sessions past their TTL.
const hlsIdleCheckInterval = 10 * time.Second

// Calls on_play for an HTTP player, and refuses it with 403. Returns the hook
// client of a player it allows, or nil for a CORS preflight, which plays nothing.
func (v *httpStreamProxyServer) onHTTPPlay(ctx context.Context, w http.ResponseWriter, r *http.Request, hookType string) (*hooks.Client, bool) {
	if r.Method == http.MethodOptions {
		return nil, true
	}

	client, err := newHTTPHookClient(ctx, r, hookType)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return nil, false
	}

	if err := v.hooks.OnPlay(ctx, client); err != nil {
		logger.Warn(ctx, "HTTP player %v refused by hook, %+v", r.URL.Path, err)
		http.Error(w, "refused by hook", http.StatusForbidden)
		return nil, false
	}
	return client, true
}

// The stream URLs of an HTTP stream request without and with its app and stream
// queries, which SRS ignores for HTTP-FLV, HTTP-TS and HLS.
func streamOfPathAndQuery(r *http.Request) (byPath, byQuery string) {
	query := r.URL.Query()
	query.Del("app")
	query.Del("stream")

	pathURL := *r.URL
	pathURL.RawQuery = query.Encode()
	byPath, _ = utils.ConvertURLToStreamURL(&http.Request{URL: &pathURL, Host: r.Host, TLS: r.TLS})
	byQuery, _ = utils.ConvertURLToStreamURL(r)
	return
}

// The hook client of an HTTP request, such as a WHIP, WHEP, HTTP-FLV or HLS
// request, without the spbhid that the proxy adds to the query.
func newHTTPHookClient(ctx context.Context, r *http.Request, hookType string) (*hooks.Client, error) {
	unifiedURL, _ := utils.ConvertURLToStreamURL(r)
	streamURL, err := utils.BuildStreamURL(unifiedURL)
	if err != nil {
		return nil, errors.Wrapf(err, "build stream url %v", unifiedURL)
	}

	query := r.URL.Query()
	query.Del("spbhid")
	tcUrl := unifiedURL[:strings.LastIndex(unifiedURL, "/")]
	return hooks.NewClient(ctx, r.RemoteAddr, hookType, streamURL, tcUrl, query.Encode())
}

// Serves the playlist of a viewer's HLS session. A request without a session
// starts one, as SRS starts one for a request without hls_ctx: the start hook,
// then a redirect to the same playlist with the session's spbhid, which the
// player keeps for its refreshes and the proxy adds to the ts URLs.
func (v *httpStreamProxyServer) serveHLSPlaylist(ctx context.Context, w http.ResponseWriter, r *http.Request) {
	unifiedURL, fullURL := utils.ConvertURLToStreamURL(r)
	streamURL, err := utils.BuildStreamURL(unifiedURL)
	if err != nil {
		http.Error(w, fmt.Sprintf("build stream url by %v from %v", unifiedURL, fullURL), http.StatusBadRequest)
		return
	}

	if utils.ApiCORS(ctx, w, r) {
		return
	}

	spbhid := r.URL.Query().Get("spbhid")
	session, err := v.loadHLSSession(ctx, spbhid)
	if err != nil {
		http.Error(w, fmt.Sprintf("load HLS session %v", spbhid), http.StatusInternalServerError)
		return
	}

	// A session of another stream starts a new one, as in SRS.
	if session != nil && session.StreamURL == streamURL {
		if session.servePlaylist(w, r) {
			return
		}
		if v.hlsSessions.CompareAndDelete(spbhid, session) {
			v.hooks.OnStop(session.ctx, session.hookClient)
		}
	}

	sessionCtx := logger.WithContext(ctx)
	hookClient, ok := v.onHTTPPlay(sessionCtx, w, r, "hls-play")
	if !ok {
		return
	}

	session = v.createHLSSession(sessionCtx, streamURL, fullURL)
	session.hookClient = hookClient

	if err := v.loadBalancer.CreateHLS(sessionCtx, session.stored()); err != nil {
		logger.Warn(sessionCtx, "HLS session %v of %v not stored, %+v", session.SRSProxyBackendHLSID, streamURL, err)
		v.hooks.OnStop(sessionCtx, hookClient)
		http.Error(w, fmt.Sprintf("store HLS session of %v", streamURL), http.StatusInternalServerError)
		return
	}

	v.hlsSessions.Store(session.SRSProxyBackendHLSID, session)
	logger.Debug(sessionCtx, "HLS session %v starts for %v from %v", session.SRSProxyBackendHLSID, streamURL, r.RemoteAddr)

	query := r.URL.Query()
	query.Set("spbhid", session.SRSProxyBackendHLSID)
	location := *r.URL
	location.RawQuery = query.Encode()
	http.Redirect(w, r, location.RequestURI(), http.StatusFound)
}

// Serves a segment of a viewer's HLS session, which must be in a playlist the
// session served, on this proxy or another.
func (v *httpStreamProxyServer) serveHLSSegment(ctx context.Context, w http.ResponseWriter, r *http.Request, spbhid string) {
	session, err := v.loadHLSSession(ctx, spbhid)
	if err == nil && session != nil && r.Method != http.MethodOptions && !session.hasSegment(r.URL.Path) {
		session, err = v.reloadHLSSession(ctx, session)
	}

	if err != nil {
		http.Error(w, fmt.Sprintf("load HLS session %v", spbhid), http.StatusInternalServerError)
	} else if session == nil {
		http.Error(w, fmt.Sprintf("no HLS session %v", spbhid), http.StatusNotFound)
	} else if r.Method != http.MethodOptions && !session.hasSegment(r.URL.Path) {
		http.Error(w, fmt.Sprintf("no %v in HLS session %v", r.URL.Path, spbhid), http.StatusForbidden)
	} else {
		session.ServeHTTP(w, r)
	}
}

// The HLS session of a spbhid on this proxy, else the one another proxy
// started, from the load balancer. Nil when no proxy has it.
func (v *httpStreamProxyServer) loadHLSSession(ctx context.Context, spbhid string) (*hlsSession, error) {
	if spbhid == "" {
		return nil, nil
	}
	if session, ok := v.hlsSessions.Load(spbhid); ok {
		return session, nil
	}

	stored, err := v.loadBalancer.LoadHLS(ctx, spbhid)
	if err != nil || stored == nil {
		return nil, err
	}

	session := v.createHLSSession(logger.WithContext(ctx), stored.StreamURL, stored.FullURL)
	session.SRSProxyBackendHLSID = stored.SPBHID
	session.takeSegments(stored)

	actual, _ := v.hlsSessions.LoadOrStore(spbhid, session)
	return actual, nil
}

// Takes the segments of a session from the load balancer, as another proxy
// may have served its last playlist. Nil when the session has ended.
func (v *httpStreamProxyServer) reloadHLSSession(ctx context.Context, session *hlsSession) (*hlsSession, error) {
	stored, err := v.loadBalancer.LoadHLS(ctx, session.SRSProxyBackendHLSID)
	if err != nil {
		return nil, err
	}
	if stored == nil {
		if v.hlsSessions.CompareAndDelete(session.SRSProxyBackendHLSID, session) {
			v.hooks.OnStop(session.ctx, session.hookClient)
		}
		return nil, nil
	}

	session.takeSegments(stored)
	return session, nil
}

// Ends the HLS sessions with no request for the TTL, or every session at the
// zero time, when the server stops. Only the proxy that started a session
// ends it, with on_stop, and only when no proxy served it for the TTL; the
// others forget it.
func (v *httpStreamProxyServer) expireHLSSessions(now time.Time) {
	v.hlsSessions.Range(func(spbhid string, session *hlsSession) bool {
		if !now.IsZero() && session.idleSince(now) < v.hlsSessionTTL {
			return true
		}

		if session.hookClient == nil {
			v.hlsSessions.CompareAndDelete(spbhid, session)
			return true
		}

		if !now.IsZero() {
			stored, err := v.loadBalancer.LoadHLS(session.ctx, spbhid)
			if err != nil {
				logger.Warn(session.ctx, "load HLS session %v failed, %+v", spbhid, err)
			} else if stored != nil && now.Sub(stored.UpdatedAt) < v.hlsSessionTTL {
				return true
			}
		}

		if v.hlsSessions.CompareAndDelete(spbhid, session) {
			logger.Debug(session.ctx, "HLS session %v of %v ends", spbhid, session.StreamURL)
			if err := v.loadBalancer.DeleteHLS(session.ctx, spbhid); err != nil {
				logger.Warn(session.ctx, "delete HLS session %v failed, %+v", spbhid, err)
			}
			v.hooks.OnStop(session.ctx, session.hookClient)
		}
		return true
	})
}

// A spbhid, unique among the sessions of every proxy that shares the load
// balancer.
func newSPBHID() string {
	b := make([]byte, 8)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

// The request holds all the state, so unlike HLS, nothing is shared between proxy servers.
type httpFlvTsConnection struct {
	ctx          context.Context
	loadBalancer lb.OriginLoadBalancer
	// Tests replace it.
	buildBackendURL func(ip string, port int, path string) string
}

func newHTTPFlvTsConnection(opts ...func(*httpFlvTsConnection)) *httpFlvTsConnection {
	v := &httpFlvTsConnection{
		buildBackendURL: buildBackendHTTPURL,
	}
	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *httpFlvTsConnection) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	defer r.Body.Close()
	ctx := v.ctx

	if err := v.serve(ctx, w, r); err != nil {
		utils.ApiError(ctx, w, r, err)
	} else {
		logger.Debug(ctx, "HTTP client done")
	}
}

func (v *httpFlvTsConnection) serve(ctx context.Context, w http.ResponseWriter, r *http.Request) error {
	if ok := utils.ApiCORS(ctx, w, r); ok {
		return nil
	}

	unifiedURL, fullURL := utils.ConvertURLToStreamURL(r)
	logger.Debug(ctx, "Got HTTP client from %v for %v", r.RemoteAddr, fullURL)

	streamURL, err := utils.BuildStreamURL(unifiedURL)
	if err != nil {
		return errors.Wrapf(err, "build stream url %v", unifiedURL)
	}

	backend, err := v.loadBalancer.Pick(ctx, streamURL)
	if err != nil {
		return errors.Wrapf(err, "pick backend for %v", streamURL)
	}

	if err = v.serveByBackend(ctx, w, r, backend); err != nil {
		return errors.Wrapf(err, "serve %v with %v by backend %+v", fullURL, streamURL, backend)
	}

	return nil
}

func (v *httpFlvTsConnection) serveByBackend(ctx context.Context, w http.ResponseWriter, r *http.Request, backend *lb.OriginServer) error {
	if len(backend.HTTP) == 0 {
		return errors.Errorf("no http stream server")
	}

	var httpPort int
	if iv, err := strconv.ParseInt(backend.HTTP[0], 10, 64); err != nil {
		return errors.Wrapf(err, "parse http port %v", backend.HTTP[0])
	} else {
		httpPort = int(iv)
	}

	backendURL := v.buildBackendURL(backend.IP, httpPort, r.URL.Path)
	req, err := http.NewRequestWithContext(ctx, r.Method, backendURL, nil)
	if err != nil {
		return errors.Wrapf(err, "create request to %v", backendURL)
	}

	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		return errors.Wrapf(err, "do request to %v", backendURL)
	}
	defer resp.Body.Close()

	// An origin error, such as a 404 for a stream that is not published, is
	// relayed with its status, like a stream.
	if resp.StatusCode != http.StatusOK {
		logger.Warn(ctx, "proxy stream to %v answered status=%v", backendURL, resp.Status)
	}

	// net/http does not send headers changed after WriteHeader.
	copyBackendResponseHeaders(w.Header(), resp.Header)
	w.WriteHeader(resp.StatusCode)

	logger.Debug(ctx, "HTTP start streaming")

	if _, err := io.Copy(w, resp.Body); err != nil {
		return errors.Wrapf(err, "copy stream to client, backend=%v", backendURL)
	}

	return nil
}

// One per HLS viewer. A player fetches the m3u8 and the ts files over separate
// HTTP connections, so their URLs carry the spbhid to find the session again.
type hlsSession struct {
	ctx          context.Context
	loadBalancer lb.OriginLoadBalancer

	// The SRS Proxy Backend HLS ID.
	SRSProxyBackendHLSID string
	StreamURL            string
	FullURL              string
	// The viewer that on_play allowed, which gets on_stop when the session ends;
	// nil on the other proxies that serve the session.
	hookClient *hooks.Client

	lock          stdSync.Mutex
	lastRequestAt time.Time
	// The paths of the segments in the last two playlists the session served.
	segments, lastSegments map[string]bool

	// Tests replace it.
	buildBackendURL func(ip string, port int, path string) string
}

func newHLSSession(opts ...func(*hlsSession)) *hlsSession {
	v := &hlsSession{
		buildBackendURL: buildBackendHTTPURL,
		lastRequestAt:   clock.Now(),
	}
	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *hlsSession) idleSince(now time.Time) time.Duration {
	v.lock.Lock()
	defer v.lock.Unlock()
	return now.Sub(v.lastRequestAt)
}

// Keeps the paths of the segments in a playlist, and those of the previous
// one, which a player may still be fetching.
func (v *hlsSession) keepSegments(playlistPath, m3u8 string) {
	base := &url.URL{Path: playlistPath}
	segments := make(map[string]bool)
	for _, line := range strings.Split(m3u8, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if u, err := url.Parse(line); err == nil {
			segments[base.ResolveReference(u).Path] = true
		}
	}

	v.lock.Lock()
	defer v.lock.Unlock()
	v.segments, v.lastSegments = segments, v.segments
}

func (v *hlsSession) hasSegment(path string) bool {
	v.lock.Lock()
	defer v.lock.Unlock()
	return v.segments[path] || v.lastSegments[path]
}

// The session as the load balancer stores it, served now.
func (v *hlsSession) stored() *lb.HLSSession {
	v.lock.Lock()
	defer v.lock.Unlock()
	return &lb.HLSSession{
		SPBHID: v.SRSProxyBackendHLSID, StreamURL: v.StreamURL, FullURL: v.FullURL,
		Segments: segmentList(v.segments), LastSegments: segmentList(v.lastSegments),
		UpdatedAt: clock.Now(),
	}
}

// Takes the segments of the stored session, whose last playlist another proxy
// may have served.
func (v *hlsSession) takeSegments(stored *lb.HLSSession) {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.segments, v.lastSegments = segmentSet(stored.Segments), segmentSet(stored.LastSegments)
}

func segmentList(segments map[string]bool) []string {
	var paths []string
	for path := range segments {
		paths = append(paths, path)
	}
	return paths
}

func segmentSet(paths []string) map[string]bool {
	segments := make(map[string]bool)
	for _, path := range paths {
		segments[path] = true
	}
	return segments
}

func (v *hlsSession) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	v.done(r, w, v.serveRequest(w, r))
}

// Serves a playlist, or returns false, having written nothing, when the
// session has ended, on another proxy.
func (v *hlsSession) servePlaylist(w http.ResponseWriter, r *http.Request) bool {
	err := v.serveRequest(w, r)
	if stdErrors.Is(err, lb.ErrNoHLSSession) {
		return false
	}
	v.done(r, w, err)
	return true
}

func (v *hlsSession) serveRequest(w http.ResponseWriter, r *http.Request) error {
	defer r.Body.Close()

	v.lock.Lock()
	v.lastRequestAt = clock.Now()
	v.lock.Unlock()

	return v.serve(v.ctx, w, r)
}

func (v *hlsSession) done(r *http.Request, w http.ResponseWriter, err error) {
	if err != nil {
		utils.ApiError(v.ctx, w, r, err)
	} else {
		logger.Debug(v.ctx, "HLS client %v for %v with %v done",
			v.SRSProxyBackendHLSID, v.StreamURL, r.URL.Path)
	}
}

func (v *hlsSession) serve(ctx context.Context, w http.ResponseWriter, r *http.Request) error {
	ctx, streamURL, fullURL := v.ctx, v.StreamURL, v.FullURL

	if ok := utils.ApiCORS(ctx, w, r); ok {
		return nil
	}

	backend, err := v.loadBalancer.Pick(ctx, streamURL)
	if err != nil {
		return errors.Wrapf(err, "pick backend for %v", streamURL)
	}

	if err = v.serveByBackend(ctx, w, r, backend); err != nil {
		return errors.Wrapf(err, "serve %v with %v by backend %+v", fullURL, streamURL, backend)
	}

	return nil
}

func (v *hlsSession) serveByBackend(ctx context.Context, w http.ResponseWriter, r *http.Request, backend *lb.OriginServer) error {
	if len(backend.HTTP) == 0 {
		return errors.Errorf("no http server")
	}

	var httpPort int
	if iv, err := strconv.ParseInt(backend.HTTP[0], 10, 64); err != nil {
		return errors.Wrapf(err, "parse http port %v", backend.HTTP[0])
	} else {
		httpPort = int(iv)
	}

	backendURL := v.buildBackendURL(backend.IP, httpPort, r.URL.Path)
	if r.URL.RawQuery != "" {
		backendURL += "?" + r.URL.RawQuery
	}

	req, err := http.NewRequestWithContext(ctx, r.Method, backendURL, nil)
	if err != nil {
		return errors.Wrapf(err, "create request to %v", backendURL)
	}

	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		return errors.Errorf("do request to %v EOF", backendURL)
	}
	defer resp.Body.Close()

	// An origin error, such as a 404 for a playlist SRS has not written yet, is
	// relayed with its status, so a player can tell a stream that is not ready
	// from a broken proxy.
	if resp.StatusCode != http.StatusOK {
		logger.Warn(ctx, "proxy stream to %v answered status=%v", backendURL, resp.Status)
	}

	if resp.StatusCode != http.StatusOK || !strings.HasSuffix(r.URL.Path, ".m3u8") {
		copyBackendResponseHeaders(w.Header(), resp.Header)
		w.WriteHeader(resp.StatusCode)

		if _, err := io.Copy(w, resp.Body); err != nil {
			return errors.Wrapf(err, "copy stream to client, backend=%v", backendURL)
		}

		return nil
	}

	b, err := io.ReadAll(resp.Body)
	if err != nil {
		return errors.Wrapf(err, "read stream from %v", backendURL)
	}
	backendM3U8 := string(b)

	stored, err := v.loadBalancer.LoadHLS(ctx, v.SRSProxyBackendHLSID)
	if err != nil {
		return errors.Wrapf(err, "load HLS session %v", v.SRSProxyBackendHLSID)
	}
	if stored == nil {
		return lb.ErrNoHLSSession
	}

	v.takeSegments(stored)
	v.keepSegments(r.URL.Path, backendM3U8)
	if err := v.loadBalancer.UpdateHLS(ctx, v.stored()); err != nil {
		return errors.Wrapf(err, "update HLS session %v", v.SRSProxyBackendHLSID)
	}

	m3u8 := backendM3U8
	if strings.Contains(m3u8, ".ts?") {
		m3u8 = strings.ReplaceAll(m3u8, ".ts?", fmt.Sprintf(".ts?spbhid=%v&", v.SRSProxyBackendHLSID))
	} else {
		m3u8 = strings.ReplaceAll(m3u8, ".ts", fmt.Sprintf(".ts?spbhid=%v", v.SRSProxyBackendHLSID))
	}

	copyBackendResponseHeaders(w.Header(), resp.Header)
	if m3u8 != backendM3U8 {
		repairRewrittenResponseHeaders(w.Header(), len(m3u8))
	}
	w.WriteHeader(resp.StatusCode)

	if _, err := io.Copy(w, strings.NewReader(m3u8)); err != nil {
		return errors.Wrapf(err, "proxy m3u8 client to %v", backendURL)
	}

	return nil
}
