---
title: Edge Cluster
sidebar_label: Edge Cluster
hide_title: false
hide_table_of_contents: false
---

# Edge Cluster

An edge serves many viewers of a few streams. It pulls each stream once from an origin and sends it to every viewer of that stream on the edge.

Since SRS 8, the edge is a mode of the Go proxy, `srs-proxy` with `PROXY_EDGE=on`. The C++ edge, `cluster.mode remote` of an SRS vhost, is removed: SRS refuses to start with that config, and points you to this page. See [Migrate from mode remote](#migrate-from-mode-remote).

![](/img/doc-main-concepts-edge-001.png)

Use an edge when:

* Many viewers watch the same streams, such as a CDN, and the origin should carry only one connection per stream for each edge.
* The origin is costly, such as a BGP server, and the edges near the viewers are cheap.
* The viewers are far from the origin: an edge near them pulls once over the long link.

Use [Forward](./forward.md) instead only when every stream must be copied to other servers, whether or not someone plays it.

## Concepts

The proxy edge works like this:

* **Pull on play** — the first RTMP or HTTP-FLV viewer of a stream starts one pull from the origin. Later viewers of the stream, over either protocol, share that pull, so the origin sees one play per stream.
* **Cache** — the edge keeps the stream's metadata, its audio and video sequence headers, and the GOP since the last keyframe. A viewer that joins late gets them first, so its first frame decodes at once.
* **Per-viewer queue** — each viewer has its own queue of about 10 seconds of media. A slow viewer whose queue overflows, or whose write blocks for 30 seconds, is closed, and the others keep playing.
* **Stop after the last viewer** — when the last viewer leaves, the edge keeps the pull for 10 seconds, `PROXY_EDGE_LINGER`, so a player that reconnects reuses it. Then the pull stops.
* **Failover** — when the pull breaks, the edge pulls from another origin and keeps its viewers. See [Failover](#failover).
* **Publish** — a publisher on the edge goes to the origin, and the viewers of that stream on the edge play it through the pull. See [Publish Through the Edge](#publish-through-the-edge).

## Topology

The viewers connect to the edge, and the edge pulls from the origins:

```text
                                             +--------------------+
RTMP viewers -----+                     +----+ SRS Origin Server  +
                  |   +-------------+   |    +--------------------+
                  +---+ srs-proxy   +---+
                  |   | PROXY_EDGE  |   |    +--------------------+
HTTP-FLV viewers -+   +-------------+   +----+ SRS Origin Server  +
                                             +--------------------+
```

* **Origins** — SRS servers that register with the proxy by heartbeat. The proxy's load balancer picks the origin of each stream, so a stream comes from the same origin while that origin is alive. See [Origins](#origins).
* **Edges** — one or more proxies with `PROXY_EDGE=on`. Each proxy has its own pulls: with three edge proxies, the origin sees up to three plays of a stream.
* **Origin cluster** — the same proxy is also the [Origin Cluster](./origin-cluster.md): with several origins, it spreads the streams over them.

## Quick Start

Build the proxy, which needs Go 1.25+, and get `bin/srs-proxy`:

```bash
git clone https://github.com/ossrs/srs.git
cd srs && make bin/srs-proxy
```

Start the proxy as an edge:

```bash
env PROXY_EDGE=on PROXY_RTMP_SERVER=1935 PROXY_HTTP_SERVER=8080 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory \
    ./bin/srs-proxy
```

Start an origin, which registers with the proxy on port `12025`:

```bash
docker run --rm -it --net=host \
  --env SRS_RTMP_LISTEN=19351 --env SRS_HTTP_API_ENABLED=on --env SRS_HTTP_API_LISTEN=19851 \
  --env SRS_HTTP_SERVER_ENABLED=on --env SRS_HTTP_SERVER_LISTEN=8081 \
  --env SRS_VHOST_HTTP_REMUX_ENABLED=on \
  --env SRS_HEARTBEAT_ENABLED=on --env SRS_HEARTBEAT_INTERVAL=9 --env SRS_HEARTBEAT_DEVICE_ID=origin1 \
  --env SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register --env SRS_HEARTBEAT_PORTS=on \
  ossrs/srs:8 ./objs/srs -e
```

> Note: `--net=host` works on Linux. The origin reports its IP in the heartbeat, and the proxy must reach the origin at that IP.

Publish a stream through the edge:

```bash
ffmpeg -re -i ./trunk/doc/source.flv -c copy -f flv rtmp://localhost/live/livestream
```

Play it from the edge, with several players at once:

```bash
ffplay rtmp://localhost/live/livestream
ffplay http://localhost:8080/live/livestream.flv
```

Check the origin: it has one publisher and one play, the pull of the edge, however many players watch:

```bash
curl -s http://localhost:19851/api/v1/clients
```

## Config

The proxy is configured by env, not by a config file. The edge env applies to every stream and vhost of the proxy:

| Env | Values | Default | Meaning |
|---|---|---|---|
| `PROXY_EDGE` | `on`, `off` | `off` | Turn on the edge. Off, each viewer gets its own connection to the origin. |
| `PROXY_EDGE_PROTOCOL` | `rtmp`, `flv`, `flvs` | `rtmp` | How the edge pulls from the origin: RTMP, HTTP-FLV or HTTPS-FLV. See [FLV Upstream](#flv-upstream). |
| `PROXY_EDGE_FOLLOW_CLIENT` | `on`, `off` | `off` | Pull with the protocol of the viewer that starts the pull. See [Follow Client](#follow-client). |
| `PROXY_EDGE_VHOST` | a host name | empty | Pull from this vhost of the origin, whatever vhost the viewer uses. Empty keeps the viewer's vhost. See [Transform Vhost](#transform-vhost). |
| `PROXY_EDGE_GOP_CACHE` | `on`, `off` | `on` | Keep the GOP for late viewers. Off, a late viewer gets the metadata and sequence headers, then waits for the next keyframe. |
| `PROXY_EDGE_LINGER` | a Go duration, such as `10s` or `500ms` | `10s` | How long the edge keeps a stream's pull after its last viewer leaves, so a player that reconnects reuses it. |

The proxy refuses to start on any other value, even with `PROXY_EDGE=off`:

* The switches take only lower-case `on` or `off`.
* `PROXY_EDGE_PROTOCOL` takes only `rtmp`, `flv` or `flvs`.
* `PROXY_EDGE_VHOST` is a host name alone, without a port, path or query.
* `PROXY_EDGE_LINGER` is a positive duration with a unit.

For the other env of the proxy, such as the ports and the Redis load balancer, see [Origin Cluster](./origin-cluster.md#config).

## Origins

The edge pulls a stream from the origin the proxy's load balancer picks for it. Tell the proxy about the origins in one of two ways:

* **Heartbeat** — each SRS origin registers itself, with `SRS_HEARTBEAT_ENABLED=on`, `SRS_HEARTBEAT_PORTS=on` and `SRS_HEARTBEAT_URL` set to the proxy's `http://<proxy>:12025/api/v1/srs/register`. Use this for several origins, with failover.
* **Default backend** — one fixed origin, with no heartbeat, such as another RTMP server:
  * `PROXY_DEFAULT_BACKEND_ENABLED=on`
  * `PROXY_DEFAULT_BACKEND_IP` and `PROXY_DEFAULT_BACKEND_RTMP`, its IP and RTMP port.
  * `PROXY_DEFAULT_BACKEND_HTTP`, its HTTP port, for an HTTP-FLV pull.
  * `PROXY_DEFAULT_BACKEND_HTTPS`, its HTTPS port, for an HTTPS-FLV pull.

The heartbeat reports the origin's ports:

* `rtmp`, for an RTMP pull.
* `http`, the HTTP server, for an HTTP-FLV pull.
* `https`, the HTTPS server, when `SRS_HTTP_SERVER_HTTPS_ENABLED=on`, for an HTTPS-FLV pull.

With several proxies, use the Redis load balancer, so every proxy picks the same origin for a stream. See [Origin Cluster](./origin-cluster.md).

## Failover

When the pull breaks, the edge pulls the stream from another origin and keeps its viewers connected:

* **What fails** — the origin cannot be reached, or the connection to it breaks.
* **Next origin** — when the connection broke, the edge pulls the stream's origin again, which its publisher may still use. When the origin cannot be reached, the edge asks the load balancer for another origin of the stream, without the ones it could not reach. With only one origin, such as the default backend, it tries that origin again, which works once the origin restarts.
* **Retry** — a pull that played for 1 second or more is replaced after 100 milliseconds. After a failed try, or a pull that broke within its first second, such as on an origin that restarts in a loop, the edge waits 1 second.
* **Give up** — when the pulls keep failing for 30 seconds, with no pull that played for 1 second, the edge closes the viewers of the stream, so the players can reconnect or report an error. The C++ edge retried forever.
* **New stream state** — the edge drops its cache when the new pull starts. Every viewer, and every viewer that joins later, gets the new origin's metadata, sequence headers and GOP.
* **Timestamps** — the new pull continues the timeline the viewers got: the edge shifts the new origin's timestamps so its first message follows the last timestamp they got, so a viewer sees no jump back to zero or ahead at a failover.

The new origin must have the stream:

* When the encoder publishes through the edge, it reconnects when its origin goes down, and reaches the origin that the pull moved to.
* When the same stream is published to several origins, the pull moves to one of them at once.
* An origin that does not have the stream yet holds the pull until the stream is published, as it holds any player.

An origin whose publisher stops is not a failure: the origin holds the pull, and the viewers continue when the stream is published again.

## FLV Upstream

The edge pulls over RTMP by default. To pull the origin's HTTP-FLV or HTTPS-FLV instead, set `PROXY_EDGE_PROTOCOL`:

* `flv` — pull `http://<origin>:<http port>/<app>/<stream>.flv`, from the origin's `http` port.
* `flvs` — pull `https://<origin>:<https port>/<app>/<stream>.flv`, from the origin's `https` port. Turn on the HTTPS server of the origin with `SRS_HTTP_SERVER_HTTPS_ENABLED=on`, so its heartbeat reports the port.

How the FLV pull works:

* **Host** — the request's Host is the stream's vhost, as the tcUrl carries it for RTMP. For the default vhost, the Host is the origin's address.
* **Query** — the query of the viewer that started the pull goes to the origin.
* **Certificate** — the origin's certificate is not verified, as the C++ edge did not: origins are reached by IP and usually serve the self-signed certificate of SRS.
* **Viewers** — the edge still serves both RTMP and HTTP-FLV viewers from the pull.

Turn off `guess_has_av` on the origins when you pull over FLV:

```bash
--env SRS_VHOST_HTTP_REMUX_GUESS_HAS_AV=off
```

With `guess_has_av` on, the default, the origin writes the audio and video flags of the FLV header from the first messages it sends. When a viewer starts the pull before the stream is published, those first messages may have no audio, and the origin leaves the audio out of the FLV stream, so the viewers get video alone. With `guess_has_av off`, the origin writes both flags, and the audio arrives.

## Follow Client

With `PROXY_EDGE_FOLLOW_CLIENT=on`, the viewer that starts the pull picks its protocol:

* An RTMP viewer starts an RTMP pull.
* An HTTP-FLV viewer starts an HTTP-FLV pull, even with `PROXY_EDGE_PROTOCOL=flvs`, since the proxy serves viewers over plain HTTP.

Later viewers of either protocol join that pull. With follow client on, `PROXY_EDGE_PROTOCOL` is not used.

## Transform Vhost

A CDN often uses one host name for publishing and another for playing, such as `up.example.com` and `down.example.com`, while the origin has one vhost for the stream.

Set `PROXY_EDGE_VHOST` to pull every stream from that vhost of the origin:

```bash
env PROXY_EDGE=on PROXY_EDGE_VHOST=origin.example.com ... ./bin/srs-proxy
```

What changes:

* **Pull** — the host of the viewer's tcUrl becomes the vhost, its port kept, so `rtmp://down.example.com/live` pulls `rtmp://origin.example.com/live`. An FLV pull sends the vhost as its Host.
* **Sharing** — viewers of every host name share one pull of the stream.
* **Publish** — an RTMP publisher's tcUrl changes the same way, so it reaches the stream that the viewers pull.
* **Kept** — the app, the stream name and its query.

The env applies to the whole proxy. The `[vhost]` variable of the C++ edge is not supported: leave `PROXY_EDGE_VHOST` empty to keep each viewer's vhost.

## Publish Through the Edge

An encoder can publish to the edge, which sends the stream to the origin:

* **Origin** — the publish goes to the origin the load balancer picks for the stream, the same origin the pull of its viewers uses. Viewers of the stream on the edge play it through the pull.
* **Vhost** — with `PROXY_EDGE_VHOST` set, an RTMP publish carries that vhost to the origin.
* **Failover** — when the picked origin cannot be reached, the RTMP publish goes to another origin, without the ones it could not reach, until one is reached or none is left. An origin that answers and refuses the publish, such as one that already has a publisher of the stream, is not retried.
* **Other protocols** — WebRTC (WHIP) and SRT publishers go to the origin as with the edge off, with their own vhost.

The edge keeps no local copy of a published stream: the origin always has the publisher, and the viewers always read the pull.

## HTTP Hooks

The edge pulls a stream once for all its viewers, so the origin's `on_play` sees only the pull, with the params of the viewer that started it, and its `on_stop` comes about 10 seconds, `PROXY_EDGE_LINGER`, after the last viewer leaves. To check each viewer, use the proxy's own hooks, `PROXY_HOOKS_ON_PLAY` and `PROXY_HOOKS_ON_STOP`: the edge calls `on_play` for each RTMP and HTTP-FLV viewer before it joins the pull, and `on_stop` when it leaves. See [HTTP Hooks of the proxy](./origin-cluster.md#http-hooks).

With the proxy's hooks checking each viewer, do not check tokens again in the origin's `on_play` for the edge's pull, or allow the edge by its IP. The pull retries with the token of the viewer that started it, so a token that expires or works once makes the origin refuse the retry and closes every viewer of the stream.

## Viewers Not on the Edge

The edge serves RTMP and HTTP-FLV viewers. The other viewers go to the origin one connection per viewer, as with the edge off:

* HTTP-TS, AAC and MP3 viewers. The C++ edge served them from its pull.
* HLS, which the proxy proxies per stream. See [HLS Edge](#hls-edge).
* WebRTC (WHEP) and SRT viewers. See [WebRTC Edge](#webrtc-edge).

## Dropped from the C++ Edge

These features of the C++ edge are not in the proxy edge:

* **`token_traverse`** — the origin checked every viewer of the edge. With one pull per stream, the origin sees only the viewer that started the pull, with its params, so a per-viewer check at the origin cannot work. Check each viewer with the proxy's hooks instead. See [HTTP Hooks](#http-hooks).
* **`debug_srs_upnode`** — the proxy sends no SRS debug info to the origin.
* **RTMP redirect** — the C++ edge followed the RTMP redirect of the legacy origin cluster (`origin_cluster` and `coworkers`). The proxy edge does not: its load balancer keeps no list of the streams on each origin. Publish through the proxy, so the publisher and the pull of a stream land on the same origin.
* **`origin a b c` list** — register the origins with the proxy by heartbeat instead. See [Origins](#origins).
* **Per-vhost edge config** — the edge env applies to the whole proxy.

## Migrate from mode remote

SRS 8 refuses a config with `cluster.mode remote`, or with the edge directives `origin`, `vhost`, `debug_srs_upnode`, `protocol` and `follow_client` in `cluster`. It also refuses the env `SRS_VHOST_CLUSTER_MODE=remote`, `SRS_VHOST_CLUSTER_ORIGIN` and `SRS_VHOST_CLUSTER_PROTOCOL`. `mode local` still loads.

To move a C++ edge to the proxy:

1. Remove the `cluster` section of the edge vhost, or keep only `mode local`.
2. Run `srs-proxy` with `PROXY_EDGE=on` where the edge ran, on the same ports, such as `PROXY_RTMP_SERVER=1935` and `PROXY_HTTP_SERVER=8080`.
3. Register each origin with the proxy by heartbeat, or set the default backend for one origin. See [Origins](#origins).
4. Map the old directives to env:

| C++ edge | Proxy edge |
|---|---|
| `mode remote;` | `PROXY_EDGE=on` |
| `origin 10.0.0.1:1935 10.0.0.2:1935;` | the origins register by heartbeat |
| `protocol flv;` | `PROXY_EDGE_PROTOCOL=flv` |
| `follow_client on;` | `PROXY_EDGE_FOLLOW_CLIENT=on` |
| `vhost origin.example.com;` | `PROXY_EDGE_VHOST=origin.example.com` |
| `gop_cache` of the edge vhost | `PROXY_EDGE_GOP_CACHE` |
| `token_traverse on;` | `PROXY_HOOKS_ON_PLAY`, see [HTTP Hooks](#http-hooks) |
| `debug_srs_upnode on;` | dropped |
| `http_hooks` of the edge vhost | `PROXY_HOOKS_ON_*`, see [HTTP Hooks](#http-hooks) |

5. With `PROXY_EDGE_PROTOCOL=flv` or `flvs`, turn off `guess_has_av` on the origins. See [FLV Upstream](#flv-upstream).

## HLS Edge

The edge does not cache HLS. The proxy forwards HLS requests to the origin of the stream, which writes the HLS files.

To deliver HLS to many viewers, cache the origin's HTTP server with NGINX or another HTTP cache. See [HLS Cluster](./sample-hls-cluster.md) and [Nginx for HLS](./nginx-for-hls.md).

## WebRTC Edge

The edge does not fan out WebRTC yet: each WHEP viewer of the proxy gets its own session at the origin. To spread many WebRTC streams over several origins, use the [Origin Cluster](./origin-cluster.md).

## Examples

* [RTMP Edge Cluster](./sample-rtmp-cluster.md)
* [HTTP-FLV Edge Cluster](./sample-http-flv-cluster.md)
* [RTMP Origin Cluster](./sample-origin-cluster.md)

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/edge)
