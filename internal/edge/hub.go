// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"
	"net"
	"net/url"
	"slices"
	"strings"
	"sync"
	"time"

	"srsx/internal/errors"
	"srsx/internal/lb"
	"srsx/internal/logger"
	"srsx/internal/utils"
)

const hubLinger = 10 * time.Second

const viewerQueueSize = 1024

// After an upstream error the hub picks an origin again and keeps its viewers.
// An upstream that delivered for the min play counts as played. The hub waits
// the replace interval after an upstream that played, the retry interval after
// any other attempt, and closes its viewers when no upstream played for the
// timeout.
const (
	hubRetryInterval   = 1 * time.Second
	hubRetryTimeout    = 30 * time.Second
	hubReplaceInterval = 100 * time.Millisecond
	hubMinPlay         = 1 * time.Second
)

var (
	ErrViewerOverflow = errors.New("edge viewer queue overflow")
	ErrHubsClosed     = errors.New("edge hubs closed")
)

type PlayRequest struct {
	TcUrl      string
	StreamName string
	// The viewer's protocol, rtmp or flv, which the upstream of the hub this
	// viewer starts follows when the hubs follow the client.
	Protocol string
}

func (v *PlayRequest) Key() (string, error) {
	return utils.BuildRTMPStreamURL(v.TcUrl, v.StreamName)
}

func (v *PlayRequest) WithVhost(vhost string) (*PlayRequest, error) {
	if vhost == "" {
		return v, nil
	}

	u, err := url.Parse(v.TcUrl)
	if err != nil {
		return nil, errors.Wrapf(err, "parse tcUrl %v", v.TcUrl)
	}
	if port := u.Port(); port != "" {
		u.Host = net.JoinHostPort(vhost, port)
	} else {
		u.Host = vhost
	}

	// The configured vhost replaces a vhost in the query too, which the key and
	// the origin would take over the host.
	u.RawQuery = withoutVhostParams(u.RawQuery)

	transformed := *v
	transformed.TcUrl = u.String()
	if name, query, ok := strings.Cut(v.StreamName, "?"); ok {
		transformed.StreamName = name
		if query = withoutVhostParams(query); query != "" {
			transformed.StreamName = name + "?" + query
		}
	}
	return &transformed, nil
}

// Removes the vhost and domain parameters and keeps the others as they are.
func withoutVhostParams(query string) string {
	var kept []string
	for _, param := range strings.Split(query, "&") {
		key, _, _ := strings.Cut(param, "=")
		if param != "" && key != "vhost" && key != "domain" {
			kept = append(kept, param)
		}
	}
	return strings.Join(kept, "&")
}

// The hub closes the upstream to stop a blocked Read.
type upstream interface {
	Read(ctx context.Context) (*Message, error)
	Close() error
}

type Config struct {
	GopCache bool
	// The upstream protocol, rtmp, flv or flvs.
	Protocol     string
	FollowClient bool
	// Replaces the vhost of every stream, for the origin and the hub key.
	Vhost string
	// How long a hub keeps its pull after its last viewer leaves.
	Linger time.Duration
}

type Option func(*Hubs)

func WithConfig(config Config) Option {
	return func(v *Hubs) {
		v.config = config
	}
}

func WithRTMPDial(dial RTMPDial) Option {
	return func(v *Hubs) {
		v.rtmpDial = dial
	}
}

func WithQueueSize(n int) Option {
	return func(v *Hubs) {
		v.queueSize = n
	}
}

func WithRetry(interval, timeout time.Duration) Option {
	return func(v *Hubs) {
		v.retryInterval, v.retryTimeout = interval, timeout
	}
}

// Replaces time.AfterFunc for the linger, returning the timer's Stop.
func WithAfterFunc(afterFunc func(d time.Duration, f func()) func() bool) Option {
	return func(v *Hubs) {
		v.afterFunc = afterFunc
	}
}

// The registry of hubs, keyed by stream URL. It only owns the map: a hub owns its
// own state, and leaves the map once it closes. A join never gets a closed hub,
// as Join replaces one that has not left yet.
type Hubs struct {
	ctx    context.Context
	cancel context.CancelFunc
	wg     sync.WaitGroup

	loadBalancer lb.OriginLoadBalancer

	config          Config
	rtmpDial        RTMPDial
	queueSize       int
	retryInterval   time.Duration
	retryTimeout    time.Duration
	replaceInterval time.Duration
	minPlay         time.Duration
	afterFunc       func(d time.Duration, f func()) func() bool
	// Tests replace this func.
	dial func(ctx context.Context, req *PlayRequest, origin *lb.OriginServer) (upstream, error)

	lock   sync.Mutex
	closed bool
	hubs   map[string]*hub
}

func NewHubs(ctx context.Context, loadBalancer lb.OriginLoadBalancer, opts ...Option) *Hubs {
	v := &Hubs{
		loadBalancer: loadBalancer,
		config:       Config{GopCache: true, Protocol: "rtmp", Linger: hubLinger}, queueSize: viewerQueueSize,
		retryInterval: hubRetryInterval, retryTimeout: hubRetryTimeout,
		replaceInterval: hubReplaceInterval, minPlay: hubMinPlay,
		hubs: make(map[string]*hub),
	}
	v.ctx, v.cancel = context.WithCancel(ctx)

	flvClient := newFLVClient()
	v.dial = func(ctx context.Context, req *PlayRequest, origin *lb.OriginServer) (upstream, error) {
		protocol := v.config.Protocol
		if v.config.FollowClient && req.Protocol != "" {
			protocol = req.Protocol
		}

		switch protocol {
		case "flv":
			return dialFLVUpstream(ctx, flvClient, origin, req, "http")
		case "flvs":
			return dialFLVUpstream(ctx, flvClient, origin, req, "https")
		}
		return dialRTMPUpstream(ctx, v.rtmpDial, origin, req)
	}
	v.afterFunc = func(d time.Duration, f func()) func() bool {
		return time.AfterFunc(d, f).Stop
	}

	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *Hubs) Config() Config {
	return v.config
}

func (v *Hubs) Close() error {
	v.lock.Lock()
	v.closed = true
	v.lock.Unlock()

	v.cancel()
	v.wg.Wait()
	return nil
}

func (v *Hubs) Count() (hubs, viewers int) {
	v.lock.Lock()
	all := make([]*hub, 0, len(v.hubs))
	for _, hub := range v.hubs {
		all = append(all, hub)
	}
	v.lock.Unlock()

	for _, hub := range all {
		viewers += hub.viewerCount()
	}
	return len(all), viewers
}

func (v *Hubs) Join(ctx context.Context, clientReq *PlayRequest) (*Viewer, error) {
	req, err := clientReq.WithVhost(v.config.Vhost)
	if err != nil {
		return nil, errors.Wrapf(err, "edge stream %v/%v", clientReq.TcUrl, clientReq.StreamName)
	}

	key, err := req.Key()
	if err != nil {
		return nil, errors.Wrapf(err, "edge stream %v/%v", req.TcUrl, req.StreamName)
	}

	for {
		h, created, err := v.hubOf(key)
		if err != nil {
			return nil, err
		}

		viewer, ok := h.join(req)
		if !ok {
			// The hub closed before this join, and has not left the map yet, or
			// a new hub lingered out before its first viewer joined.
			if created {
				v.wg.Done()
			}
			v.remove(h)
			continue
		}

		if created {
			logger.Debug(ctx, "Edge hub %v starts for %v/%v, client %v", key, req.TcUrl, req.StreamName, clientReq.TcUrl)
			go func() {
				defer v.wg.Done()
				h.pull(h.ctx, req)
			}()
		}
		return viewer, nil
	}
}

// The hub of the stream, or a new one, which the caller starts. The pull of a
// new hub is counted here, so Close waits for it.
func (v *Hubs) hubOf(key string) (h *hub, created bool, err error) {
	v.lock.Lock()
	defer v.lock.Unlock()

	if v.closed {
		return nil, false, ErrHubsClosed
	}
	if h, ok := v.hubs[key]; ok {
		return h, false, nil
	}

	h = newHub(v, key)
	v.hubs[key] = h
	v.wg.Add(1)
	return h, true, nil
}

// Picks the stream's origin, or, after the unreachable ones, another one. With
// no other origin, such as the single default backend, it picks the stream
// again, which may give an unreachable origin back once it restarts.
func (v *Hubs) pickOrigin(ctx context.Context, streamURL string, unreachable []*lb.OriginServer) (*lb.OriginServer, error) {
	if len(unreachable) > 0 {
		origin, err := v.loadBalancer.Repick(ctx, streamURL, unreachable)
		if err == nil {
			return origin, nil
		}
		logger.Debug(ctx, "Edge hub %v keeps the pick, %v", streamURL, err)
	}

	origin, err := v.loadBalancer.Pick(ctx, streamURL)
	if err != nil {
		return nil, errors.Wrapf(err, "pick origin for %v", streamURL)
	}
	return origin, nil
}

// Removes the hub from the map, unless a new hub for its stream replaced it.
func (v *Hubs) remove(h *hub) {
	v.lock.Lock()
	defer v.lock.Unlock()

	if v.hubs[h.key] == h {
		delete(v.hubs, h.key)
	}
}

type hub struct {
	hubs *Hubs
	key  string
	// Canceled when the hub closes, or the hubs close.
	ctx    context.Context
	cancel context.CancelFunc

	lock    sync.Mutex
	closed  bool
	cache   *cache
	viewers map[*Viewer]struct{}
	// A linger that fires after a later join or leave finds another one here,
	// or none, and does nothing.
	linger *linger

	// Only the pull touches it.
	jitter jitter
}

type linger struct {
	stop func() bool
}

func newHub(hubs *Hubs, key string) *hub {
	ctx, cancel := context.WithCancel(logger.WithContext(hubs.ctx))
	return &hub{
		hubs: hubs, key: key, ctx: ctx, cancel: cancel,
		cache:   newCache(hubs.config.GopCache),
		viewers: make(map[*Viewer]struct{}),
	}
}

// Adds a viewer, or reports false when the hub is closed.
func (v *hub) join(req *PlayRequest) (*Viewer, bool) {
	v.lock.Lock()
	defer v.lock.Unlock()

	if v.closed {
		return nil, false
	}

	viewer := &Viewer{
		hub:     v,
		pending: v.cache.Dump(),
		queue:   make(chan *Message, v.hubs.queueSize),
		done:    make(chan struct{}),
	}
	v.viewers[viewer] = struct{}{}

	if v.linger != nil {
		v.linger.stop()
		v.linger = nil
	}
	return viewer, true
}

func (v *hub) viewerCount() int {
	v.lock.Lock()
	defer v.lock.Unlock()
	return len(v.viewers)
}

// Closes the hub and its viewers, and leaves the registry.
func (v *hub) fail(err error) {
	v.lock.Lock()
	closed := v.closeLocked()
	for viewer := range v.viewers {
		viewer.close(err)
	}
	v.viewers = nil
	v.lock.Unlock()

	if closed {
		v.hubs.remove(v)
	}
}

// Closes the hub when no viewer joined since the linger started, and leaves the
// registry.
func (v *hub) expire(l *linger) {
	v.lock.Lock()
	closed := len(v.viewers) == 0 && v.linger == l && v.closeLocked()
	v.lock.Unlock()

	if closed {
		logger.Debug(v.hubs.ctx, "Edge hub %v stops, no viewer", v.key)
		v.hubs.remove(v)
	}
}

// Marks the hub closed and stops its pull. False when it was closed already.
// Called with the hub lock held.
func (v *hub) closeLocked() bool {
	if v.closed {
		return false
	}
	v.closed = true
	v.cancel()
	return true
}

func (v *hub) leave(viewer *Viewer) {
	v.lock.Lock()
	defer v.lock.Unlock()

	if _, ok := v.viewers[viewer]; !ok {
		return
	}
	delete(v.viewers, viewer)
	v.startLingerIfEmpty()
}

// Called with the hub lock held.
func (v *hub) startLingerIfEmpty() {
	if v.closed || len(v.viewers) > 0 || v.linger != nil {
		return
	}

	l := &linger{}
	l.stop = v.hubs.afterFunc(v.hubs.config.Linger, func() {
		v.expire(l)
	})
	v.linger = l
}

// Plays the stream to the viewers, with the request of the viewer that started
// the hub, such as its token, for every origin. After an upstream error it picks
// the stream again, excluding every origin that could not be reached since an
// upstream last delivered, and keeps its viewers, until no upstream played for
// the retry timeout.
func (v *hub) pull(ctx context.Context, req *PlayRequest) {
	var unreachable []*lb.OriginServer
	var failingSince time.Time
	for {
		origin, err := v.hubs.pickOrigin(ctx, v.key, unreachable)
		played := false
		if err == nil {
			start := time.Now()
			var delivered bool
			delivered, err = v.play(ctx, req, origin)
			if delivered {
				unreachable = nil
			}
			played = delivered && time.Since(start) >= v.hubs.minPlay

			isUnreachable := errors.Is(err, lb.ErrOriginUnreachable)
			if isUnreachable && !slices.ContainsFunc(unreachable, func(server *lb.OriginServer) bool { return server.ID() == origin.ID() }) {
				unreachable = append(unreachable, origin)
			}
		}
		if ctx.Err() != nil {
			v.fail(errors.Wrapf(err, "edge hub %v upstream", v.key))
			return
		}

		now := time.Now()
		if played || failingSince.IsZero() {
			failingSince = now
		}
		if now.Sub(failingSince) >= v.hubs.retryTimeout {
			logger.Warn(ctx, "Edge hub %v gives up, no upstream for %v, err %+v", v.key, now.Sub(failingSince), err)
			v.fail(errors.Wrapf(err, "edge hub %v upstream", v.key))
			return
		}
		logger.Warn(ctx, "Edge hub %v upstream err %+v, picks an origin again", v.key, err)

		wait := v.hubs.retryInterval
		if played {
			wait = v.hubs.replaceInterval
		}
		select {
		case <-ctx.Done():
		case <-time.After(wait):
		}
	}
}

// Plays the stream from the origin into the hub until the upstream fails, and
// reports whether it delivered a message.
func (v *hub) play(ctx context.Context, req *PlayRequest, origin *lb.OriginServer) (bool, error) {
	up, err := v.hubs.dial(ctx, req, origin)
	if err != nil {
		return false, errors.Wrapf(err, "dial origin %v", origin)
	}
	defer up.Close()
	stop := context.AfterFunc(ctx, func() { up.Close() })
	defer stop()

	// The cache of a failed origin does not mix with the media of the new one.
	v.resetCache()
	v.jitter.newUpstream()
	logger.Debug(ctx, "Edge hub %v plays origin %v", v.key, origin)

	delivered := false
	for {
		m, err := up.Read(ctx)
		if err != nil {
			return delivered, errors.Wrapf(err, "read origin %v", origin)
		}
		delivered = true

		v.jitter.correct(m)
		v.fanOut(m)
	}
}

func (v *hub) resetCache() {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.cache = newCache(v.hubs.config.GopCache)
}

func (v *hub) fanOut(m *Message) {
	v.lock.Lock()
	defer v.lock.Unlock()

	v.cache.Update(m)
	for viewer := range v.viewers {
		select {
		case viewer.queue <- m:
		default:
			delete(v.viewers, viewer)
			viewer.close(ErrViewerOverflow)
		}
	}
	v.startLingerIfEmpty()
}

type Viewer struct {
	hub *hub
	// The cache at join. Only the viewer's reader touches it.
	pending []*Message
	queue   chan *Message
	done    chan struct{}
	// Set before done is closed.
	err error
}

// Called with the hub lock held.
func (v *Viewer) close(err error) {
	v.err = err
	close(v.done)
}

func (v *Viewer) Read(ctx context.Context) (*Message, error) {
	if len(v.pending) > 0 {
		m := v.pending[0]
		v.pending = v.pending[1:]
		return m, nil
	}

	select {
	case <-v.done:
		return nil, v.err
	default:
	}

	select {
	case m := <-v.queue:
		return m, nil
	case <-v.done:
		return nil, v.err
	case <-ctx.Done():
		return nil, ctx.Err()
	}
}

func (v *Viewer) Leave() {
	v.hub.leave(v)
}

// The cached messages the viewer has not read yet, which Read returns first.
func (v *Viewer) Pending() []*Message {
	return v.pending
}

// Closed when the hub closes the viewer, such as on overflow or when the hub
// gives up its upstream.
func (v *Viewer) Done() <-chan struct{} {
	return v.done
}

// Why the hub closed the viewer, set once Done is closed.
func (v *Viewer) Err() error {
	return v.err
}
