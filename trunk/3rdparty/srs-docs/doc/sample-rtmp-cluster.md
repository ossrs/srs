---
title: RTMP Cluster Deploy
sidebar_label: RTMP Cluster Deploy 
hide_title: false
hide_table_of_contents: false
---

# RTMP Edge Cluster Example

This example deploys an RTMP edge cluster on one machine: an SRS origin, and the Go proxy as the edge in front of it. The viewers play from the edge, which pulls each stream once from the origin.

For how the edge works, read [Edge](./edge.md).

**Suppose the server IP is 192.168.1.170**

## Step 1, build the proxy

The edge is the Go proxy with `PROXY_EDGE=on`. Build it with Go 1.25+, and get `bin/srs-proxy`:

```bash
git clone https://github.com/ossrs/srs.git
cd srs && make bin/srs-proxy
```

## Step 2, start the edge

Start the proxy as an edge, with the RTMP port `1935`:

```bash
env PROXY_EDGE=on PROXY_RTMP_SERVER=1935 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory \
    ./bin/srs-proxy
```

## Step 3, start the origin

Start an SRS origin with the RTMP port `19350`, which registers with the edge on port `12025`:

```bash
docker run --rm -it --net=host \
  --env SRS_RTMP_LISTEN=19350 --env SRS_HTTP_API_ENABLED=on --env SRS_HTTP_API_LISTEN=19850 \
  --env SRS_HEARTBEAT_ENABLED=on --env SRS_HEARTBEAT_INTERVAL=9 --env SRS_HEARTBEAT_DEVICE_ID=origin \
  --env SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register --env SRS_HEARTBEAT_PORTS=on \
  ossrs/srs:8 ./objs/srs -e
```

> Note: `--net=host` works on Linux. The origin reports its IP in the heartbeat, and the edge must reach the origin at that IP.

## Step 4, publish a stream

Publish to the origin with FFmpeg:

```bash
for((;;)); do \
    ffmpeg -re -i ./trunk/doc/source.flv -c copy \
    -f flv rtmp://192.168.1.170:19350/live/livestream; \
    sleep 1; \
done
```

Or publish with OBS:

```bash
Server: rtmp://192.168.1.170:19350/live
StreamKey: livestream
```

> Note: You can also publish to the edge, `rtmp://192.168.1.170/live/livestream`, which sends the stream to the origin.

## Step 5, play RTMP

* Origin RTMP URL: `rtmp://192.168.1.170:19350/live/livestream`
* Edge RTMP URL: `rtmp://192.168.1.170/live/livestream`

Play with ffplay or VLC. Open several players on the edge; the origin still has one play, the pull of the edge:

```bash
curl -s http://192.168.1.170:19850/api/v1/clients
```

Note: Please replace all IP 192.168.1.170 with your server IP.

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/sample-rtmp-cluster)
