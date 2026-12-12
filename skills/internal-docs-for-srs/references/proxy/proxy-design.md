# Design

## Overview

**proxy** is a stateless media streaming proxy with built-in load balancing that enables building scalable origin clusters. The proxy itself acts as the load balancer, routing streams from clients to backend origin servers.

```
Client → Proxy (with Load Balancer) → Backend Origin Servers
```

Since the proxy is stateless, you can deploy multiple proxies behind a load balancer (like AWS NLB) for horizontal scaling:

```
Client → AWS NLB → Proxy Servers → Backend Origin Servers
```

## Deployment Modes

### Single Proxy Mode

**Use case**: Moderate amount of streams requiring multiple origin servers (each stream has few viewers). The total stream count is manageable by a single proxy server. Uses memory-based load balancing (no Redis needed).

**Architecture**:

```
                                       +--------------------+
                               +-------+ Origin Server A    +
                               +       +--------------------+
                               +
+-----------------------+      +       +--------------------+
+   Proxy Server        +------+-------+ Origin Server B    +
+ (Memory LB)           +      +       +--------------------+
+-----------------------+      +
                               +       +--------------------+
                               +-------+ Origin Server C    +
                                       +--------------------+
```

### Multi-Proxy Mode (Scalable)

**Use case**: When a single proxy becomes a bottleneck. Supports a large number of streams across many origin servers, with limited viewers per stream. Redis is required for state synchronization between proxies.

**Architecture**:

```
                         +-----------------------+
                     +---+ Proxy Server A        +------+
+-----------------+  |   +-----------+-----------+      +
|    AWS NLB      +--+               |                  +
+-----------------+  |          (Redis Sync)            + Origin Servers
                     |   +-----------+-----------+      +
                     +---+ Proxy Server B        +------+
                         +-----------------------+
```

### Complete Cluster (Edge + Proxy + Origins)

**Use case**: Very large deployments with both numerous streams AND numerous viewers. Edge servers aggregate upstream connections - fetching one stream from upstream to serve multiple viewers, dramatically reducing load on proxy and origin servers.

**Architecture**:

```
Edge Servers → Proxy Servers → Origin Servers
(Proxy + Cache)   (Proxy)      (SRS/Media)
```

The edge is the proxy with `PROXY_EDGE=on`: the same binary serves both roles. The edge cache aggregates viewer connections, so thousands of viewers can watch the same stream while only requesting it once from upstream. See [Edge Mode](#edge-mode).

## Edge Mode

With `PROXY_EDGE=on`, RTMP and HTTP-FLV viewers of a stream share one pull from the origin, instead of each opening its own backend connection:

```
RTMP viewers ----+
                 +--> Hub (one per stream, with a GOP cache) --> one pull --> Origin
FLV viewers -----+
```

- **Hub** — the first viewer of a stream starts a hub, which picks the origin by the load balancer and pulls the stream over RTMP, HTTP-FLV or HTTPS-FLV. Later viewers join it and start from its cache. It stops shortly after its last viewer leaves.
- **Failover** — when the origin fails, the hub re-picks another origin and keeps its viewers.
- **Slow viewers** — each viewer has its own queue, so a slow viewer never stalls the others.
- **Not fanned out** — publishers, HLS, HTTP-TS, WebRTC and SRT keep the per-client pass-through to the origin.

The edge is configured by the `PROXY_EDGE*` env, and replaces the C++ edge (`cluster.mode remote`), which SRS removed.

## HTTP Hooks

With `PROXY_HOOKS_ON_*`, the proxy calls HTTP hooks like those of SRS for every client it serves, of any protocol:

```
Client --> Proxy --on_publish / on_play--> Hook server   (may refuse the client)
             |
             +--> Origin
             |
           (client ends) --on_unpublish / on_stop--> Hook server
```

- **Start** — `on_publish` or `on_play` comes before the client reaches the origin, and a refusal stops it there.
- **End** — every allowed client gets one `on_unpublish` or `on_stop`, when it closes or, for the protocols without a close, WebRTC, SRT and HLS, when it goes silent.
- **HLS sessions** — each HLS viewer is a session of its own, named by the `spbhid` the proxy adds to its URLs, as SRS names one by `hls_ctx`.
