# Features

A catalog of what the proxy server (`cmd/proxy`) does today. The proxy is a
**stateless media-streaming reverse proxy with built-in load balancing**: it
accepts client connections, parses just enough of each protocol to extract the
stream URL, picks a backend origin via the load balancer, and forwards bytes. It
does not transcode media — the origin servers do the real work. Only its edge
mode (`PROXY_EDGE=on`) caches streams, for RTMP and HTTP-FLV viewers.

This document tracks implemented capabilities. For the *why* behind the design,
see [proxy-design.md](proxy-design.md); for usage, see [proxy-usage.md](proxy-usage.md).

## Protocol Proxying

The proxy runs six servers in parallel, started by `internal/bootstrap`. Each
parses the minimum needed to route, then proxies traffic to the chosen backend.

**RTMP proxy** (`internal/proxy/rtmp.go`)

- TCP listener with a simple RTMP handshake (C0/C1/C2) on both the client and
  backend side.
- Parses `connect` (tcUrl), `createStream`, and `publish`/`play` to identify the
  client as a publisher or viewer and extract the stream name.
- Connects to the backend, replays the publish/play handshake, then copies RTMP
  messages bidirectionally between client and backend.
- Fully stateless — all routing state lives in the client request, so no
  cross-proxy synchronization is needed.
- With edge mode on, viewers read the stream's edge hub instead; see
  [Edge Mode](#edge-mode).

**HTTP-FLV / HTTP-TS proxy** (`internal/proxy/http.go`)

- Serves `.flv` and `.ts` pseudo-streaming requests by reverse-proxying to the
  backend's HTTP port and streaming the response body to the client.
- Stateless; CORS is always allowed.
- With edge mode on, `.flv` viewers read the stream's edge hub instead; `.ts`
  stays on the pass-through.

**Edge mode** (`internal/edge`, `internal/proxy/edge*.go`, `PROXY_EDGE=on`)

- One hub per stream pulls once from the origin and fans out to every RTMP and
  HTTP-FLV viewer on the proxy, with a metadata, sequence-header and GOP cache
  and a bounded queue per viewer.
- Pulls over RTMP, HTTP-FLV or HTTPS-FLV, re-picks another origin on an upstream
  error without dropping the viewers, and can follow the viewer's protocol or
  transform the vhost.
- Off by default. The design is in
  [proxy-design.md](proxy-design.md#edge-mode), the env in
  [edge.md](../cpp-docs/doc/edge.md).

**HLS proxy** (`internal/proxy/http.go`)

- One session per viewer: the first `.m3u8` request starts it and is redirected
  to the playlist with its `spbhid` query parameter (SRS Proxy Backend HLS ID),
  as SRS does with `hls_ctx`.
- Serves the playlists of a session by proxying to the backend, then rewriting
  TS segment URLs to carry its `spbhid`, so its segment requests find it again.
- A session is in the load balancer, so with Redis every proxy serves it, as an
  L7 load balancer may send each request of a viewer to another proxy. The
  proxy that started it ends it, with `on_stop`, once `PROXY_HLS_SESSION_TTL`
  (default `120s`) passes with no playlist request on any proxy.
- Sessions are always on, with or without hooks. Unlike SRS, the proxy has no
  mode like `hls_ctx off` and `hls_ts_ctx off` that serves plain playlist and
  segment URLs, so a cache such as NGINX in front of the proxy misses every
  segment. The proxy itself caches nothing: each request goes to the origin.

**Static file server** (`internal/proxy/http.go`)

- Optionally serves a static web directory (`PROXY_STATIC_FILES`, default
  `./trunk/research`) for player pages, falling through to `404` when unset.

**WebRTC WHIP/WHEP proxy** (`internal/proxy/rtc.go`)

- Two-phase: (1) signaling — forwards the WHIP/WHEP SDP exchange to the backend's
  HTTP API and rewrites the backend's WebRTC UDP port in the SDP answer to the
  proxy's own port; (2) media — relays UDP packets bidirectionally.
- Identifies a session by the ICE ufrag of the client's STUN binding requests.
  The load balancer holds each session as plain data, so a proxy serves a
  client whose media reaches it, or whose DELETE does, though another proxy
  answered its WHIP or WHEP request; each proxy caches its sessions locally.
- Backward compatible with the legacy SRS `/rtc/v1/publish/` and `/rtc/v1/play/`
  APIs, including unwrapping the `{"sdp":"..."}` JSON envelope before parsing ICE
  attributes.

**SRT proxy** (`internal/proxy/srt.go`)

- Intercepts the SRT 4-step handshake locally: answers induction (handshake 0→1),
  parses the stream ID from the conclusion (handshake 2), then replays the full
  handshake against the backend and relays the result back to the client.
- Parses the SRT stream ID (e.g. `#!::r=app/stream,m=publish|request`) to build
  the stream URL and pick a backend: `h=` (optional vhost, defaults to
  `localhost`) and `r=` (app/stream) are used for routing; `m=` is ignored.
- Relays UDP bidirectionally per connection, keyed by SRT socket ID. Does **not**
  support client address migration (unlike WebRTC).

## HTTP Hooks

(`internal/hooks`, `PROXY_HOOKS_ON_PUBLISH`, `PROXY_HOOKS_ON_UNPUBLISH`,
`PROXY_HOOKS_ON_PLAY`, `PROXY_HOOKS_ON_STOP`)

- Checks every client of every protocol with the body and reply of the SRS
  `http_hooks`: `on_publish` or `on_play` before it reaches the origin, which
  may refuse it, and one `on_unpublish` or `on_stop` when it ends.
- `Hooks.OnPublish` and `Hooks.OnPlay` ask the start hook, and each server keeps
  the allowed client and calls `Hooks.OnUnpublish` or `Hooks.OnStop` when it
  ends: an RTMP or HTTP connection closes, a WebRTC session ends, an SRT
  connection gets its shutdown or goes silent for 30s, or an HLS session ends.
- The env is in [origin-cluster.md](../cpp-docs/doc/origin-cluster.md#http-hooks).

## HTTP APIs

**HTTP API server** (`internal/proxy/api.go`, default port 11985)

- `/api/v1/versions` — version / health check.
- `/rtc/v1/whip/`, `/rtc/v1/whep/` — WebRTC signaling, delegated to the WebRTC
  proxy server.
- `/rtc/v1/publish/`, `/rtc/v1/play/` — legacy SRS WebRTC signaling aliases (used
  by srs-bench), delegated to the same handlers.

**System API server** (`internal/proxy/api.go`, default port 12025)

- `/api/v1/srs/register` — backend origin servers register themselves here so the
  load balancer learns their per-protocol listen endpoints.
- `/api/v1/versions` — version / health check.

## Load Balancing

(`internal/lb` — interface in `lb.go`, implementations in `mem.go` / `redis.go`)

- **Pluggable interface** (`OriginLoadBalancer`) selected at startup by
  `PROXY_LOAD_BALANCER_TYPE`.
- **Memory load balancer** — in-memory `sync.Map` state for single-proxy
  deployments; lowest latency, no external dependencies.
- **Redis load balancer** — shared state with TTL-based expiration for
  multi-proxy deployments scaling horizontally behind a network load balancer.
- **Redis key namespaces** — optional `PROXY_REDIS_KEY_PREFIX`; empty by default
  for backward compatibility, or set to isolate independent proxy clusters that
  share one Redis database.
- **Stream-level stickiness** — the first request for a stream URL picks a
  backend; every later request for that stream routes to the same backend
  while that backend is healthy, or none is. A mapping to a backend past its
  TTL is dropped, and `Repick` moves a stream off a failed backend.
- **Health-based selection** — servers with a heartbeat within
  `PROXY_ORIGIN_SERVER_TTL` (default `300s`) are preferred; selection among them
  is random for even distribution. The memory LB falls back to all registered
  servers when none are healthy; the Redis LB expires dead servers using the
  configured TTL instead.
- **WebRTC session state** — one entry per session, by ICE ufrag, which every
  proxy serves. A session ends on the client's DELETE through any proxy, after
  `PROXY_RTC_SESSION_TTL` (default `120s`) with no packet on any proxy, or when
  a proxy that holds it stops; of the proxies that end it, the first sends the
  end hook.

## Backend Registration

(`internal/proxy/api.go`, `internal/lb/debug.go`; see [proxy-protocol.md](proxy-protocol.md))

- **Automatic registration** — SRS 5.0+ origins self-register and heartbeat via
  the heartbeat feature pointed at the System API (recommended for production).
- **Manual registration** — any media server (or a custom script) can POST to
  `/api/v1/srs/register` with its identity and listen endpoints.
- **Default backend** — for development/testing, the proxy can fabricate a single
  backend from `PROXY_DEFAULT_BACKEND_*` env vars when
  `PROXY_DEFAULT_BACKEND_ENABLED=on`, re-registering it every 30s to keep it
  alive.
- Each origin advertises per-protocol endpoints (RTMP mandatory; HTTP, HTTPS,
  API, SRT, RTC optional) plus identity fields (`ip`, `server`, `service`,
  `pid` mandatory; `device_id` optional). Endpoints accept `port`, `proto://ip:port`, or
  `proto://:port`.

## Deployment Modes

(see [proxy-design.md](proxy-design.md))

- **Single-proxy** — one proxy with the memory load balancer in front of multiple
  origins; for moderate stream counts.
- **Multi-proxy** — multiple stateless proxies sharing a Redis load balancer
  behind an NLB, for horizontal scaling.
- **Complete cluster** — edge proxies (`PROXY_EDGE=on`) aggregate viewer
  connections in front of the proxy/origin tiers.

## Configuration

(`internal/env/env.go`)

- **Entirely environment-variable driven** — no config file. Sensible defaults are
  filled in for every setting at startup.
- **Built-in `.env` parser** — no third-party dependency; supports comments, the
  `export` prefix, quoted values (escape sequences in double quotes, raw literals
  in single quotes), and inline comments. Existing process env vars are never
  overwritten.
- Default ports: RTMP `11935`, HTTP API `11985`, HTTP Stream `18080`, WebRTC
  `18000` (UDP), SRT `20080` (UDP), System API `12025`.

## Operations & Lifecycle

- **Graceful shutdown** (`internal/bootstrap`, `internal/signal`) — SIGINT/SIGTERM
  cancels the root context; each server closes in turn. A grace timeout
  (`PROXY_GRACE_QUIT_TIMEOUT`, default 20s) bounds HTTP server drain.
- **Force-quit safety net** — a force timer (`PROXY_FORCE_QUIT_TIMEOUT`, default
  30s) guarantees the process exits even if a graceful shutdown hangs.
- **Structured logging** (`internal/logger`) — JSON via `log/slog`, with `pid`,
  `version`, and a per-connection 7-char hex context ID (`cid`) for correlation.
- **Profiling** (`internal/debug`) — optional `net/http/pprof` server enabled by
  the `GO_PPROF` env var.
- **Version / health endpoints** — `/api/v1/versions` is exposed on the HTTP API,
  System API, and HTTP Stream servers and doubles as a health check.

## Notes

- The proxy forwards bytes only; transmuxing between protocols (e.g. playing an
  RTMP-published stream as HLS/HTTP-FLV/WebRTC) is performed by the **backend
  origin**, not the proxy. The proxy's job is to route each protocol's request to
  an origin that can serve it. The one exception is the edge mode, whose hub
  serves an RTMP or FLV pull to both RTMP and HTTP-FLV viewers.
- Current version: SRS `8.0.x` (Go proxy server, signature `SRSX`).
