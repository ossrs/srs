---
title: Origin Cluster
sidebar_label: Origin Cluster
hide_title: false
hide_table_of_contents: false
---

# Origin Cluster

The SRS origin cluster is a group of origin servers intended for handling a large number of streams.

The new origin cluster is designed as a collection of proxy servers that load balance and proxy to a 
set of origin servers. For more information, see [Discussion #3634](https://github.com/ossrs/srs/discussions/3634). 
If you prefer to use the old origin cluster, please switch to a version before SRS 6.0.

## Introduction

You can deploy multiple SRS origin servers, to handle a large number of streams. The proxy server is
used as a load balancer for these origin servers:

```text
                                       +--------------------+
                               +-------+ SRS Origin Server  +
                               +       +--------------------+
                               +
+-----------------------+      +       +--------------------+
+ SRS Proxy(Deployment) +------+-------+ SRS Origin Server  +
+-----------------------+      +       +--------------------+
                               +
                               +       +--------------------+
                               +-------+ SRS Origin Server  +
                                       +--------------------+
```

The origin cluster also enhances the scalability of the origin server. For instance, with 200 backend 
SRS origin servers, it can support 100 WebRTC streamers, each with 200 viewers, totaling 20,000 connections.
If you deploy this cluster on a server with a large number of CPU cores, it becomes a very powerful 
media server.

> Note: You are also able to deploy multiple proxy servers, or proxy to other media servers, see 
> [Design](#design) for details. To serve many viewers of each stream, turn on the edge mode of the 
> proxy, see [Edge](./edge.md).

The proxy server support almost all protocols of SRS, including RTMP, HTTP-FLV, HLS, WebRTC, and SRT. 
Please see [Protocols](#protocols) for details.

## Build

To build the proxy server, you need to have Go 1.25+ installed. Then, you can build the proxy
server by below command, and get the executable binary `bin/srs-proxy`:

```bash
git clone https://github.com/ossrs/srs.git
cd srs && make
```

> Note: You can also download the dependencies by running `go mod download` before building.

We will support the Docker image in the future, or integrate the proxy server into the Oryx 
project.

## Legacy

From SRS 7.0+, the new Origin Cluster is based on proxy server, not the old MESH based SRS servers.
However, if you want to use the old origin cluster, you can switch to SRS 6.0.

## RTMP Origin Cluster

To use the RTMP origin cluster, you need to deploy the proxy server and the origin server. 
First, start the proxy server:

```bash
env PROXY_RTMP_SERVER=1935 PROXY_HTTP_SERVER=8080 \
    PROXY_HTTP_API=1985 PROXY_WEBRTC_SERVER=8000 PROXY_SRT_SERVER=10080 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory ./bin/srs-proxy
```

> Note: Here we use the memory load balancer, you can switch to `redis` if you want to run more
> than one proxy server.

Then, deploy three origin servers, each in its own terminal, which connects to the proxy server via port `12025`:

```bash
env SRS_RTMP_LISTEN=19351 SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=19851 \
    SRS_HTTP_SERVER_ENABLED=on SRS_HTTP_SERVER_LISTEN=8081 \
    SRS_RTC_SERVER_ENABLED=on SRS_RTC_SERVER_LISTEN=8001 \
    SRS_SRT_SERVER_ENABLED=on SRS_SRT_SERVER_LISTEN=10081 \
    SRS_SRT_SERVER_TSBPDMODE=off SRS_SRT_SERVER_TLPKTDROP=off \
    SRS_HEARTBEAT_ENABLED=on SRS_HEARTBEAT_INTERVAL=9 SRS_HEARTBEAT_DEVICE_ID=origin1 \
    SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register SRS_HEARTBEAT_PORTS=on \
    SRS_VHOST_HTTP_REMUX_ENABLED=on SRS_VHOST_HLS_ENABLED=on \
    SRS_VHOST_RTC_ENABLED=on SRS_VHOST_RTC_RTMP_TO_RTC=on SRS_VHOST_RTC_RTC_TO_RTMP=on \
    SRS_VHOST_SRT_ENABLED=on SRS_VHOST_SRT_SRT_TO_RTMP=on \
    ./objs/srs -e
```

```bash
env SRS_RTMP_LISTEN=19352 SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=19853 \
    SRS_HTTP_SERVER_ENABLED=on SRS_HTTP_SERVER_LISTEN=8082 \
    SRS_RTC_SERVER_ENABLED=on SRS_RTC_SERVER_LISTEN=8002 \
    SRS_SRT_SERVER_ENABLED=on SRS_SRT_SERVER_LISTEN=10082 \
    SRS_SRT_SERVER_TSBPDMODE=off SRS_SRT_SERVER_TLPKTDROP=off \
    SRS_HEARTBEAT_ENABLED=on SRS_HEARTBEAT_INTERVAL=9 SRS_HEARTBEAT_DEVICE_ID=origin2 \
    SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register SRS_HEARTBEAT_PORTS=on \
    SRS_VHOST_HTTP_REMUX_ENABLED=on SRS_VHOST_HLS_ENABLED=on \
    SRS_VHOST_RTC_ENABLED=on SRS_VHOST_RTC_RTMP_TO_RTC=on SRS_VHOST_RTC_RTC_TO_RTMP=on \
    SRS_VHOST_SRT_ENABLED=on SRS_VHOST_SRT_SRT_TO_RTMP=on \
    ./objs/srs -e
```

```bash
env SRS_RTMP_LISTEN=19353 SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=19852 \
    SRS_HTTP_SERVER_ENABLED=on SRS_HTTP_SERVER_LISTEN=8083 \
    SRS_RTC_SERVER_ENABLED=on SRS_RTC_SERVER_LISTEN=8003 \
    SRS_SRT_SERVER_ENABLED=on SRS_SRT_SERVER_LISTEN=10083 \
    SRS_SRT_SERVER_TSBPDMODE=off SRS_SRT_SERVER_TLPKTDROP=off \
    SRS_HEARTBEAT_ENABLED=on SRS_HEARTBEAT_INTERVAL=9 SRS_HEARTBEAT_DEVICE_ID=origin3 \
    SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register SRS_HEARTBEAT_PORTS=on \
    SRS_VHOST_HTTP_REMUX_ENABLED=on SRS_VHOST_HLS_ENABLED=on \
    SRS_VHOST_RTC_ENABLED=on SRS_VHOST_RTC_RTMP_TO_RTC=on SRS_VHOST_RTC_RTC_TO_RTMP=on \
    SRS_VHOST_SRT_ENABLED=on SRS_VHOST_SRT_SRT_TO_RTMP=on \
    ./objs/srs -e
```

> Note: The origin servers are independent, so it's recommended to deploy them as Deployments 
> in Kubernetes (K8s).

Now, you're able to publish RTMP stream to the proxy server:

```bash
ffmpeg -re -i doc/source.flv -c copy -f flv rtmp://localhost/live/livestream
```

And play the RTMP stream from the proxy server:

```bash
ffplay rtmp://localhost/live/livestream
```

Or play HTTP-FLV stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.flv
```

Or play HLS stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.m3u8
``` 

Or play the WebRTC stream via [WHEP player](http://localhost:8080/players/whep.html) from proxy server.

You can also use VLC or other players to play the stream in proxy server.

## WebRTC Origin Cluster

To use the WebRTC origin cluster, you need to deploy the proxy server and the origin server.
First, start the proxy server:

```bash
env PROXY_RTMP_SERVER=1935 PROXY_HTTP_SERVER=8080 \
    PROXY_HTTP_API=1985 PROXY_WEBRTC_SERVER=8000 PROXY_SRT_SERVER=10080 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory ./bin/srs-proxy
```

> Note: Here we use the memory load balancer, you can switch to `redis` if you want to run more
> than one proxy server.

Then, deploy the three origin servers of [RTMP Origin Cluster](#rtmp-origin-cluster), which connects to the proxy server via port `12025`.

> Note: The origin servers are independent, so it's recommended to deploy them as Deployments
> in Kubernetes (K8s).

Now, you're able to publish WebRTC stream via [WHIP publisher](http://localhost:8080/players/whip.html) to the proxy server.

And play the WebRTC stream via [WHEP player](http://localhost:8080/players/whep.html) from proxy server.

Or play the RTMP stream from the proxy server:

```bash
ffplay rtmp://localhost/live/livestream
```

Or play HTTP-FLV stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.flv
```

Or play HLS stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.m3u8
```

You can also use VLC or other players to play the stream in proxy server.

## SRT Origin Cluster

To use the SRT origin cluster, you need to deploy the proxy server and the origin server.
First, start the proxy server:

```bash
env PROXY_RTMP_SERVER=1935 PROXY_HTTP_SERVER=8080 \
    PROXY_HTTP_API=1985 PROXY_WEBRTC_SERVER=8000 PROXY_SRT_SERVER=10080 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory ./bin/srs-proxy
```

> Note: Here we use the memory load balancer, you can switch to `redis` if you want to run more
> than one proxy server.

Then, deploy the three origin servers of [RTMP Origin Cluster](#rtmp-origin-cluster), which connects to the proxy server via port `12025`.

> Note: The origin servers are independent, so it's recommended to deploy them as Deployments
> in Kubernetes (K8s).

Now, you're able to publish SRT stream to the proxy server:

```bash
ffmpeg -re -i ./doc/source.flv -c copy -pes_payload_size 0 -f mpegts \
  'srt://127.0.0.1:10080?streamid=#!::r=live/livestream,m=publish'
```

And play the SRT stream from the proxy server:

```bash
ffplay 'srt://127.0.0.1:10080?streamid=#!::r=live/livestream,m=request'
```

Or play the RTMP stream from the proxy server:

```bash
ffplay rtmp://localhost/live/livestream
```

Or play HTTP-FLV stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.flv
```

Or play HLS stream from the proxy server:

```bash
ffplay http://localhost:8080/live/livestream.m3u8
``` 

Or play the WebRTC stream via [WHEP player](http://localhost:8080/players/whep.html) from proxy server.

You can also use VLC or other players to play the stream in proxy server.

## Config

The proxy server is configured by environment variables. The supported environment variables for proxy
backend server are:

* `PROXY_HTTP_API`: The HTTP API port, proxy to SRS origin server. Default: `11985`
* `PROXY_HTTP_SERVER`: The HTTP streaming server, proxy to SRS origin server. Default: `18080`
* `PROXY_RTMP_SERVER`: The RTMP server, proxy to SRS origin server. Default: `11935`
* `PROXY_WEBRTC_SERVER`: The WebRTC server, proxy to SRS origin server, via UDP protocol. Default: `18000`
* `PROXY_SRT_SERVER`: The SRT server, proxy to SRS origin server. Default: `20080`

The following environment variables are about the proxy server itself:

* `PROXY_SYSTEM_API`: The system API port, allow origin server register services to proxy servers. Default: `12025`
* `PROXY_STATIC_FILES`: The files directory for static web server, like the players. Default: `./trunk/research`
* `PROXY_LOAD_BALANCER_TYPE`: The load balancer type, `memory` or `redis`. Default: `memory`

For the Redis load balancer, you need to set the following environment variables:

* `PROXY_REDIS_HOST`: The Redis host. Default: `127.0.0.1`
* `PROXY_REDIS_PORT`: The Redis port. Default: `6379`
* `PROXY_REDIS_PASSWORD`: The Redis password. Default to empty, no password.
* `PROXY_REDIS_DB`: The Redis DB. Default: `0`

For debugging, the proxy server will proxy to a default origin server, you can set the following
environment variables:

* `PROXY_DEFAULT_BACKEND_ENABLED`: Whether to enable the default backend origin server. Default: `off`
* `PROXY_DEFAULT_BACKEND_IP`: The default backend IP. Default: `127.0.0.1`
* `PROXY_DEFAULT_BACKEND_RTMP`: The default backend RTMP port. Default: `1935`
* `PROXY_DEFAULT_BACKEND_HTTP`: The default backend HTTP port. Optional, no default.
* `PROXY_DEFAULT_BACKEND_HTTPS`: The default backend HTTPS port, for the edge to pull HTTPS-FLV. Optional, no default.
* `PROXY_DEFAULT_BACKEND_RTC`: The default backend WebRTC port via UDP. Default: `8000`
* `PROXY_DEFAULT_BACKEND_SRT`: The default backend SRT port. Default: `10080`
* `PROXY_DEFAULT_BACKEND_API`: The default backend API port. Default: `1985`

> Note: The default backend origin server, is designed for any RTMP server like nginx-rtmp, it does not
> require the origin server to register to the proxy server.

The edge mode, which pulls each stream once for all its RTMP and HTTP-FLV viewers, has its own env:

* `PROXY_EDGE`: Whether to turn on the edge mode. Default: `off`
* `PROXY_EDGE_PROTOCOL`, `PROXY_EDGE_FOLLOW_CLIENT`, `PROXY_EDGE_VHOST`, `PROXY_EDGE_GOP_CACHE` and `PROXY_EDGE_LINGER`: see [Edge](./edge.md#config).

The HTTP hooks of the proxy, see [HTTP Hooks](#http-hooks):

* `PROXY_HOOKS_ON_PUBLISH`, `PROXY_HOOKS_ON_UNPUBLISH`, `PROXY_HOOKS_ON_PLAY` and `PROXY_HOOKS_ON_STOP`: The URLs of each hook, separated by spaces. Default: empty, no hook.
* `PROXY_HLS_SESSION_TTL`: How long an HLS viewer lives after its last request, before its `on_stop`, see [HLS](#hls). Default: `120s`

## HTTP Hooks

The proxy can check its clients with HTTP hooks of its own, as SRS does with `http_hooks`:

```bash
env PROXY_HOOKS_ON_PUBLISH=http://127.0.0.1:8085/api/v1/streams \
    PROXY_HOOKS_ON_UNPUBLISH=http://127.0.0.1:8085/api/v1/streams \
    PROXY_HOOKS_ON_PLAY=http://127.0.0.1:8085/api/v1/sessions \
    PROXY_HOOKS_ON_STOP=http://127.0.0.1:8085/api/v1/sessions \
    ./bin/srs-proxy
```

* **Every protocol** — RTMP, HTTP-FLV, HTTP-TS, HLS, WebRTC (WHIP and WHEP) and SRT.
* **`on_publish` and `on_play`** — before a client reaches the origin, the proxy posts to each URL in order. A URL that refuses the client refuses it: RTMP is disconnected, HTTP, HLS, WHIP and WHEP get `403 Forbidden`, and an SRT caller is rejected in the handshake.
* **`on_unpublish` and `on_stop`** — once an allowed client ends, the proxy posts to each URL; a failure is only logged. A WebRTC session ends by its DELETE through any proxy or after `PROXY_RTC_SESSION_TTL` with no packet on any proxy, an SRT connection by its shutdown or after 30 seconds with no packet, and an HLS viewer after `PROXY_HLS_SESSION_TTL` with no request.
* **HLS** — `on_play` comes with the first playlist request of a viewer's session, see [HLS](#hls).
* **Body and reply** — those of SRS: `action`, `client_id`, `type` (such as `fmle-publish`, `rtmp-play`, `flv-play`, `hls-play`, `rtc-publish` or `srt-play`), `ip`, `vhost`, `app`, `stream`, `tcUrl`, `param` and `stream_url`. HTTP 200 with `0` or a JSON object with `"code": 0` allows the client; anything else, or no reply within 5 seconds, refuses it.

The proxy's hooks and the origin's `http_hooks` are independent: configure one of them, or both to check a client twice.

## HLS

The proxy serves each HLS viewer as a session of its own, as SRS does with `hls_ctx on`:

* **Start** — a playlist request without a session starts one: the proxy calls `on_play`, then redirects the player to the same playlist with the session's `spbhid`, such as `livestream.m3u8?spbhid=xxx`. Players follow the redirect.
* **Segments** — the proxy adds the `spbhid` to each segment URL of the playlist, so the viewer's segment requests find its session. A segment request with an unknown `spbhid` gets `404 Not Found`.
* **Several proxies** — with the Redis load balancer, every proxy serves every session, so a load balancer in front of the proxies may send each request of a viewer to any of them.
* **End** — a session ends after `PROXY_HLS_SESSION_TTL` with no request on any proxy, and the proxy that started it calls `on_stop`.
* **One mode** — the proxy always serves HLS this way, with or without hooks. It has no mode like `hls_ctx off` and `hls_ts_ctx off` of SRS, which serve plain URLs, so every segment URL is unique to its viewer, and an HLS cache, such as NGINX, in front of the proxy always misses.
* **No cache** — the proxy caches no playlist or segment: it forwards each request to the origin.

## Authentication

Configure the proxy registration API with:

* `PROXY_HTTP_API_AUTH_ENABLED`: Whether to authenticate origin registration requests. Default: `off`
* `PROXY_HTTP_API_AUTH_TYPE`: Authentication type. The proxy requires `bearer` when authentication is enabled.
* `PROXY_HTTP_API_AUTH_TOKEN`: Bearer token accepted by the proxy registration API. Required when authentication is enabled.

Configure each SRS origin to authenticate its heartbeat request with:

* `SRS_HEARTBEAT_AUTH_ENABLED`: Whether the SRS origin authenticates its heartbeat request. Default: `off`
* `SRS_HEARTBEAT_AUTH_TYPE`: Heartbeat authentication type. Use `bearer` for an authenticated proxy.
* `SRS_HEARTBEAT_AUTH_TOKEN`: Credential sent by the SRS origin. Set it to the proxy's `PROXY_HTTP_API_AUTH_TOKEN`. It is independent from `SRS_HTTP_API_AUTH_TOKEN`, which protects the origin's own HTTP API.

## Design

The proxy works with SRS origin servers, and the stream flow operates as follows:

```text
Client ----> Proxy Server ---> Origin Servers
Client ---> LB --> Proxy Servers --> Origin Servers

OBS/FFmpeg --RTMP--> K8s(Service) --Proxy--> SRS(pod A)

Browsers --FLV/HLS/SRT--> K8s(Service) --Proxy--> SRS(pod A)

Browsers --+---HTTP-API--> K8s(Service) --Proxy--> SRS(pod A)
           +---WebRTC----> K8s(Service) --Proxy--> SRS(pod A)
```

> Note: This proxy server can be deployed in Kubernetes (K8s) and can route traffic to the SRS origin
> servers. The proxy server functions as a load balancer to distribute the load among the origin servers.
> You can also use the proxy server without Kubernetes.

This is the detailed deployment process that works with the Kubernetes (K8s) system:

```text
                         +-----------------------+
                     +---+ SRS Proxy(Deployment) +------+---------------------+
+-----------------+  |   +-----------+-----------+      +                     +
| LB(K8s Service) +--+               +(Redis/MESH)      + SRS Origin Servers  +
+-----------------+  |   +-----------+-----------+      +    (Deployment)     +
                     +---+ SRS Proxy(Deployment) +------+---------------------+
                         +-----------------------+
```

> Note: There are multiple proxy servers, so they need Redis or MESH to synchronize their state. MESH means
> the proxy servers connect to each other to sync the state and should be deployed as a StatefulSet in
> Kubernetes (K8s). The Redis solution is preferable because the proxy server can be deployed as a Deployment
> in K8s, and you can also use a Redis cluster for high availability.

> Note: There are multiple origin servers, which are deployed as Deployments in Kubernetes (K8s), as there is
> no need to sync the state between origin servers. These origin servers are completely independent, making
> the system very robust. Please note that this is different from the previous origin cluster before SRS 6.0,
> which used MESH to connect to each other, and it was not a good architecture.

If you want to build an origin cluster with a single proxy server and multiple origin servers:

```text
                                       +--------------------+
                               +-------+ SRS Origin Server  +
                               +       +--------------------+
                               +
+-----------------------+      +       +--------------------+
+ SRS Proxy(Deployment) +------+-------+ SRS Origin Server  +
+-----------------------+      +       +--------------------+
                               +
                               +       +--------------------+
                               +-------+ SRS Origin Server  +
                                       +--------------------+
```

> Note: A single proxy server architecture is also useful if you only want to support many streams with a
> small number of viewers. The proxy server is very high performance and supports multiple processes.

> Note: If you want to use multiple proxy servers, you can simply deploy more and connect them to the same
> Redis server. These proxy servers will work together to support a large number of streams. This architecture
> is scalable.

With this architecture, you can support a large number of streams. To also support many viewers of each
stream, turn on the edge mode of the proxy servers with `PROXY_EDGE=on`: each proxy pulls a stream once
from its origin and sends it to all its RTMP and HTTP-FLV viewers. See [Edge](./edge.md).

```text
+------------------------+                          +--------------------+
+ SRS Proxy(PROXY_EDGE)  +--+               +-------+ SRS Origin Server  +
+------------------------+  +               +       +--------------------+
                            +               +
+------------------------+  +               +       +--------------------+
+ SRS Proxy(PROXY_EDGE)  +--+---(Redis)-----+-------+ SRS Origin Server  +
+------------------------+  +               +       +--------------------+
                            +               +
+------------------------+  +               +       +--------------------+
+ SRS Proxy(PROXY_EDGE)  +--+               +-------+ SRS Origin Server  +
+------------------------+                          +--------------------+
```

> Note: With this architecture, you can build a very large media system that supports a large number of
> streams and viewers. The proxy servers share the Redis load balancer, so they pick the same origin for
> a stream.

The proxy picks the origin of a stream by its vhost, app and stream name, and takes the vhost as SRS does:

* **RTMP** — a `vhost` or `domain` parameter in the query of the tcUrl or the stream name, else the host of the tcUrl.
* **HTTP** — such as HTTP-FLV, HLS, WHIP and WHEP: the `vhost` or `domain` parameter of the query, else the Host header without its port.
* **Default vhost** — an IP address, or a host name without a dot such as `localhost`, is `__defaultVhost__`.

So a publisher and its players must name the same vhost. A player of `http://example.com/live/livestream.flv`
plays the stream of the vhost `example.com`, while a publisher to `rtmp://192.168.1.10/live/livestream`
publishes on `__defaultVhost__`: the proxy may pick a different origin for each, and the player gets no
stream.

## Protocols

Because the proxy server is a new server, not all protocols are supported yet. The supported
protocols are:

- [x] RTMP: Proxy RTMP protocol to the SRS origin server.
- [x] HTTP-FLV: Proxy HTTP-FLV protocol to the SRS origin server.
- [x] HTTP-TS: Proxy HTTP-TS protocol to the SRS origin server.
- [x] HLS: Proxy HLS protocol to the SRS origin server.
- [x] WebRTC: Proxy WebRTC(WHIP/WHEP) protocol to the SRS origin server.
- [x] SRT: Proxy SRT protocol to the SRS origin server.
- [ ] MPEG-DASH: Proxy MPEG-DASH protocol to the SRS origin server.
- [ ] RTSP: Proxy RTSP protocol to the SRS origin server.

There are also some key features not supported yet:

- [x] Single node proxy server, use memory to store state.
- [x] Redis: Connect to the Redis server to sync the state.
- [x] Edge: Pull each RTMP or HTTP-FLV stream once for all its viewers, see [Edge](./edge.md).
- [ ] MESH: Connect to other proxy servers to sync the state.
- [ ] HTTP-API: Provide an HTTP API that collects all the metrics of the origin servers.
- [ ] Exporter: Provide a Prometheus exporter that exports the metrics of the proxy server.

For a media cluster, the media server is only one part of the whole system. The control and management panel
are also very important to maintain this complex system.

## Register

The origin server can register itself to the proxy server, so the proxy server can load balance 
the backend servers. The register API is a simple HTTP API:

```bash
curl -X POST http://127.0.0.1:12025/api/v1/srs/register \
     -H "Connection: Close" \
     -H "Content-Type: application/json" \
     -H "User-Agent: curl" \
     -d '{
          "device_id": "origin2",
          "ip": "10.78.122.184",
          "server": "vid-46p14mm",
          "service": "z2s3w865",
          "pid": "42583",
          "rtmp": ["19352"],
          "http": ["8082"],
          "https": ["8092"],
          "api": ["19853"],
          "srt": ["10082"],
          "rtc": ["udp://0.0.0.0:8001"]
        }'
#{"code":0,"pid":"53783"}
```

* `ip`: Mandatory, the IP of the backend server. Make sure the proxy server can access the backend server via this IP.
* `server`: Mandatory, the server id of backend server. For SRS, it stores in file, may not change.
* `service`: Mandatory, the service id of backend server. For SRS, it always changes when restarted.
* `pid`: Mandatory, the process id of backend server. Used to identify whether process restarted.
* `rtmp`: Mandatory, the RTMP listen endpoints of backend server. Proxy server will connect backend server via this port for RTMP protocol.
* `http`: Optional, the HTTP listen endpoints of backend server. Proxy server will connect backend server via this port for HTTP-FLV or HTTP-TS protocol.
* `https`: Optional, the HTTPS listen endpoints of backend server, which SRS reports when its HTTPS server is on. The edge pulls HTTPS-FLV via this port, with `PROXY_EDGE_PROTOCOL=flvs`.
* `api`: Optional, the HTTP API listen endpoints of backend server. Proxy server will connect backend server via this port for HTTP-API, such as WHIP and WHEP.
* `srt`: Optional, the SRT listen endpoints of backend server. Proxy server will connect backend server via this port for SRT protocol.
* `rtc`: Optional, the WebRTC listen endpoints of backend server. Proxy server will connect backend server via this port for WebRTC protocol.
* `device_id`: Optional, the device id of backend server. Used as a label for the backend server.

The listen endpoint format is `port`, or `protocol://ip:port`, or `protocol://:port`, for example:

* `1935`: Listen on port 1935 and any IP for TCP protocol.
* `tcp://:1935`: Listen on port 1935 and any IP for TCP protocol.
* `tcp://0.0.0.0:1935`: Listen on port 1935 and any IP for TCP protocol.
* `tcp://192.168.3.10:1935`: Listen on port 1935 and specified IP for TCP protocol.

You can also use SRS 5.0+ as backend server, which supports `heartbeat` feature to register itself 
to proxy server.

Furthermore, you can write a curl script to register the backend server, or a dedicate backend server 
manage service. For example, if you don't want to modify the nginx-rtmp code, you can use a isolate program 
to register the nginx-rtmp to proxy server.

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/origin-cluster)
