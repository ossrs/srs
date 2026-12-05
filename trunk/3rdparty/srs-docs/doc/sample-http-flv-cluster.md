---
title: HTTP-FLV Cluster Deploy
sidebar_label: HTTP-FLV Cluster Deploy
hide_title: false
hide_table_of_contents: false
---

# HTTP FLV Cluster Example

This example deploys an HTTP-FLV edge cluster on one machine: one SRS origin and two edges, each the Go proxy with `PROXY_EDGE=on`. You publish RTMP to the origin or to an edge, and play RTMP or HTTP-FLV from any edge. The latency is the same as RTMP, 0.8-1s.

On real servers, run each edge on its own machine with the same ports.

For HTTP-FLV, read [HTTP FLV](./flv.md). For how the edge works, read [Edge](./edge.md).

**Suppose the server IP is 192.168.1.170**

## Step 1, build the proxy

Build the proxy with Go 1.25+, and get `bin/srs-proxy`:

```bash
git clone https://github.com/ossrs/srs.git
cd srs && make bin/srs-proxy
```

## Step 2, start the origin

Start an SRS origin with RTMP on `1935` and HTTP-FLV on `8080`:

```bash
docker run --rm -it -p 1935:1935 -p 8080:8080 \
  --env SRS_RTMP_LISTEN=1935 --env SRS_HTTP_SERVER_ENABLED=on --env SRS_HTTP_SERVER_LISTEN=8080 \
  --env SRS_VHOST_HTTP_REMUX_ENABLED=on --env SRS_VHOST_HTTP_REMUX_GUESS_HAS_AV=off \
  ossrs/srs:8 ./objs/srs -e
```

> Note: `guess_has_av off` lets the edges pull over HTTP-FLV with audio, even when a viewer starts the pull before the stream is published. See [FLV Upstream](./edge.md#flv-upstream).

## Step 3, start the edges

Each edge pulls from the origin as its default backend. Two proxies on one machine need their own ports.

Edge1, with RTMP on `19351` and HTTP-FLV on `8081`:

```bash
env PROXY_EDGE=on PROXY_RTMP_SERVER=19351 PROXY_HTTP_SERVER=8081 \
    PROXY_HTTP_API=11981 PROXY_WEBRTC_SERVER=18001 PROXY_SRT_SERVER=20081 PROXY_SYSTEM_API=12021 \
    PROXY_LOAD_BALANCER_TYPE=memory PROXY_DEFAULT_BACKEND_ENABLED=on \
    PROXY_DEFAULT_BACKEND_IP=127.0.0.1 PROXY_DEFAULT_BACKEND_RTMP=1935 PROXY_DEFAULT_BACKEND_HTTP=8080 \
    ./bin/srs-proxy
```

Edge2, with RTMP on `19352` and HTTP-FLV on `8082`:

```bash
env PROXY_EDGE=on PROXY_RTMP_SERVER=19352 PROXY_HTTP_SERVER=8082 \
    PROXY_HTTP_API=11982 PROXY_WEBRTC_SERVER=18002 PROXY_SRT_SERVER=20082 PROXY_SYSTEM_API=12022 \
    PROXY_LOAD_BALANCER_TYPE=memory PROXY_DEFAULT_BACKEND_ENABLED=on \
    PROXY_DEFAULT_BACKEND_IP=127.0.0.1 PROXY_DEFAULT_BACKEND_RTMP=1935 PROXY_DEFAULT_BACKEND_HTTP=8080 \
    ./bin/srs-proxy
```

The edges pull over RTMP. To pull the origin's HTTP-FLV instead, add `PROXY_EDGE_PROTOCOL=flv`.

> Note: A default backend is one origin, with no failover. For several origins, register them with the proxy by heartbeat, see [Origins](./edge.md#origins).

## Step 4, start the encoder

Publish with FFmpeg:

```bash
for((;;)); do \
    ffmpeg -re -i ./trunk/doc/source.flv -c copy \
    -f flv rtmp://192.168.1.170/live/livestream; \
    sleep 1; \
done
```

Or publish with OBS:

```bash
Server: rtmp://192.168.1.170/live
StreamKey: livestream
```

The streams on the SRS origin:

* RTMP: `rtmp://192.168.1.170/live/livestream`
* HTTP FLV: `http://192.168.1.170:8080/live/livestream.flv`

The streams on edge1:

* RTMP: `rtmp://192.168.1.170:19351/live/livestream`
* HTTP FLV: `http://192.168.1.170:8081/live/livestream.flv`

The streams on edge2:

* RTMP: `rtmp://192.168.1.170:19352/live/livestream`
* HTTP FLV: `http://192.168.1.170:8082/live/livestream.flv`

## Step 5, play RTMP

* Origin RTMP URL: `rtmp://192.168.1.170:1935/live/livestream`
* Edge1 RTMP URL: `rtmp://192.168.1.170:19351/live/livestream`
* Edge2 RTMP URL: `rtmp://192.168.1.170:19352/live/livestream`

Play with ffplay or VLC.

## Step 6, play HTTP FLV

* Origin HTTP FLV URL: `http://192.168.1.170:8080/live/livestream.flv`
* Edge1 HTTP FLV URL: `http://192.168.1.170:8081/live/livestream.flv`
* Edge2 HTTP FLV URL: `http://192.168.1.170:8082/live/livestream.flv`

Play with ffplay or VLC, or with the online [srs-player](https://ossrs.net/players/srs_player.html), where you input the FLV URL.

RTMP and HTTP-FLV viewers of a stream on one edge share one pull, so the origin has one play for each edge.

Note: Please replace all IP 192.168.1.170 with your server IP.

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/sample-http-flv-cluster)
