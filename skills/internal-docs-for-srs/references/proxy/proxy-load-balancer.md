# Load Balancer

## Overview

The proxy load balancer distributes client streams across multiple backend origin servers. It provides a pluggable interface with two implementations:

1. **Memory Load Balancer** - For single proxy deployments
2. **Redis Load Balancer** - For multi-proxy deployments with shared state

Both implementations maintain stream-to-server mappings to ensure stream consistency - once a stream is assigned to a backend server, all subsequent requests for that stream route to the same server.

## Core Responsibilities

1. Server Management

**Backend Server Registration**:
- Origin servers register themselves with the proxy via System API
- Servers provide their endpoints for each protocol (RTMP, HTTP, WebRTC, SRT)
- Registration includes server identity (ServerID, ServiceID, PID)
- Heartbeat mechanism maintains server health status

**Server Selection**:
- Pick appropriate backend server for new streams
- Consider server health (last heartbeat time)
- Random selection from healthy servers for load distribution
- Maintain stream-to-server mapping for consistency

2. Stream State Management

**Protocol-Specific State**:

- **WebRTC Sessions**: one per client, by the ufrag (ICE username) of its STUN
  binding requests, which every proxy serves

3. Load Balancing Strategy

**Stream-Level Stickiness**:
- First request for a stream selects a backend server
- All subsequent requests for that stream use the same server
- Ensures session continuity and state consistency on backend
- A pick whose server is past its heartbeat TTL is dropped, so the next request picks again
- `Repick` moves a stream off the failed servers, excluding every one of them; the edge hub and edge publishers use it

**Health-Based Selection**:
- Only consider servers with recent heartbeats (within 300 seconds)
- Fallback to any registered server if no healthy servers available
- Random selection among healthy servers for even distribution

## Architecture

The load balancer uses a clean interface-based architecture:

**Core Interface**: `OriginLoadBalancer`
- Initialization and lifecycle management
- Server registration and updates
- Stream routing (Pick operation)
- Protocol-specific state management (HLS, WebRTC)

**Data Models**:
- `OriginServer`: Backend origin server representation
- `HLSSession`: An HLS viewer's session, as plain data
- `RTCSession`: A WebRTC client's session, as plain data

## Memory Load Balancer

1. Design

**Storage**: In-memory maps for fast access
- Server registry with thread-safe concurrent access
- Stream-to-server mappings
- Protocol-specific session state (HLS, WebRTC)

**Use Case**: Single proxy instance handling moderate stream counts

**Characteristics**:
- Lowest latency (no network operations)
- Simple deployment (no external dependencies)
- State limited to single proxy instance
- Best for deployments where proxy isn't the bottleneck

2. Configuration

```bash
PROXY_LOAD_BALANCER_TYPE=memory
```

## Redis Load Balancer

1. Design

**Storage**: Shared Redis instance for distributed state
- All proxies read/write to same Redis
- TTL-based expiration for automatic cleanup
- JSON serialization for cross-process communication

**Use Case**: Multiple proxy instances sharing load

**Characteristics**:
- Enables horizontal scaling of proxies
- Higher latency (network + serialization overhead)
- Requires Redis infrastructure
- Best for large deployments with many streams

2. Configuration

```bash
PROXY_LOAD_BALANCER_TYPE=redis
PROXY_REDIS_HOST=127.0.0.1
PROXY_REDIS_PORT=6379
PROXY_REDIS_PASSWORD=
PROXY_REDIS_DB=0
```

3. Redis Key Design

`PROXY_REDIS_KEY_PREFIX` optionally namespaces every Redis key. It is empty by
default, preserving the key names below. When set to `xxx`, keys use the form
`xxx:srs-proxy-...`. Every proxy in the same logical cluster must use the same
prefix.

**Server Keys**:
- `srs-proxy-server:{serverID}` - Server registration (`PROXY_ORIGIN_SERVER_TTL`, default 300s)
- `srs-proxy-all-servers` - Server list index (no expiration)

**Stream Mapping Keys**:
- `srs-proxy-url:{streamURL}` - Stream-to-server mapping (no expiration)

**Session State Keys**:
- `srs-proxy-ufrag:{ufrag}` - WebRTC session (twice `PROXY_RTC_SESSION_TTL`, default 120s)
- `srs-proxy-ufrag-ended:{ufrag}` - An ended WebRTC session, so one proxy sends its end hook (twice `PROXY_RTC_SESSION_TTL`)

## Expiration and Cleanup

**Server Heartbeat**: `PROXY_ORIGIN_SERVER_TTL` (default 300 seconds)
- Servers must send updates every 30 seconds (recommended)
- Considered dead if no update within the configured lifetime
- Memory LB: filtered during selection
- Redis LB: automatic TTL expiration

The configured lifetime must be longer than the origin heartbeat interval, with
enough margin for transient delays. It accepts Go duration syntax such as `45s`
or `2m` and must be positive.

**Session State**: WebRTC `PROXY_RTC_SESSION_TTL` (default 120 seconds)
- WebRTC sessions expire after `PROXY_RTC_SESSION_TTL`, a positive Go duration
  such as `30s`; the proxy refuses to start with another value
- HLS sessions are in the load balancer, so every proxy serves each viewer;
  the proxy that started a session ends it after `PROXY_HLS_SESSION_TTL` with
  no playlist request on any proxy
- Automatic cleanup via TTL (Redis) or garbage collection (Memory)
- WebRTC sessions are in the load balancer too, so every proxy serves each
  client: a session ends on a DELETE through any proxy, after
  `PROXY_RTC_SESSION_TTL` with no client packet on any proxy, or when a proxy
  that holds it stops, and the first proxy that ends it sends the end hook
- A WebRTC TTL shorter than a client's STUN consent interval (a few seconds,
  RFC 7675) ends live sessions
- Sessions renewed on each request

**Stream Mappings**: No expiration
- Stream-to-server mappings persist indefinitely
- Ensures consistent routing for long-running streams
- Only reset when backend server dies or mapping explicitly cleared

## Comparison: Memory vs Redis

| Aspect | Memory Load Balancer | Redis Load Balancer |
|--------|---------------------|---------------------|
| **Deployment** | Single proxy | Multiple proxies |
| **State Storage** | Local memory | Shared Redis |
| **Latency** | Lowest (in-process) | Network + serialization |
| **Scalability** | Single instance | Horizontal scaling |
| **Dependencies** | None | Redis required |
| **Complexity** | Simple | Moderate |
| **Fault Tolerance** | Single point of failure | Multiple proxies |
| **Best For** | Moderate traffic | High traffic, high availability |
