---
title: RTMP Origin Cluster
sidebar_label: RTMP Origin Cluster
hide_title: false
hide_table_of_contents: false
---

# RTMP Origin Cluster

An origin cluster spreads many published streams over several origins, and an edge serves many viewers of each stream. The Go proxy does both: its load balancer picks an origin for each stream, and with `PROXY_EDGE=on` it pulls each stream once for all its viewers.

This example runs two origins and one proxy on one machine. For the origin cluster, read [Origin Cluster](./origin-cluster.md); for the edge, read [Edge](./edge.md).

**Suppose your server is: 192.168.1.170**

## Step 1: Build the proxy

Build the proxy with Go 1.25+, and get `bin/srs-proxy`:

```bash
git clone https://github.com/ossrs/srs.git
cd srs && make bin/srs-proxy
```

## Step 2: Start the proxy

Start the proxy as the origin cluster and the edge, with the RTMP port `1935`:

```bash
env PROXY_EDGE=on PROXY_RTMP_SERVER=1935 PROXY_HTTP_SERVER=8080 \
    PROXY_SYSTEM_API=12025 PROXY_LOAD_BALANCER_TYPE=memory \
    ./bin/srs-proxy
```

> Note: To run more than one proxy, use the Redis load balancer, see [Origin Cluster](./origin-cluster.md#config).

## Step 3: Start Origin ServerA

ServerA has the RTMP port `19350`, and registers with the proxy on port `12025`:

```bash
docker run --rm -it --net=host \
  --env SRS_RTMP_LISTEN=19350 --env SRS_HTTP_API_ENABLED=on --env SRS_HTTP_API_LISTEN=9090 \
  --env SRS_HEARTBEAT_ENABLED=on --env SRS_HEARTBEAT_INTERVAL=9 --env SRS_HEARTBEAT_DEVICE_ID=serverA \
  --env SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register --env SRS_HEARTBEAT_PORTS=on \
  ossrs/srs:8 ./objs/srs -e
```

## Step 4: Start Origin ServerB

ServerB has the RTMP port `19351`:

```bash
docker run --rm -it --net=host \
  --env SRS_RTMP_LISTEN=19351 --env SRS_HTTP_API_ENABLED=on --env SRS_HTTP_API_LISTEN=9091 \
  --env SRS_HEARTBEAT_ENABLED=on --env SRS_HEARTBEAT_INTERVAL=9 --env SRS_HEARTBEAT_DEVICE_ID=serverB \
  --env SRS_HEARTBEAT_URL=http://127.0.0.1:12025/api/v1/srs/register --env SRS_HEARTBEAT_PORTS=on \
  ossrs/srs:8 ./objs/srs -e
```

> Note: `--net=host` works on Linux. Each origin reports its IP in the heartbeat, and the proxy must reach the origin at that IP.

## Step 5: Publish streams to the proxy

Publish through the proxy, which sends each stream to the origin it picks:

```bash
for((;;)); do \
    ffmpeg -re -i ./trunk/doc/source.flv -c copy \
    -f flv rtmp://192.168.1.170/live/livestream; \
    sleep 1; \
done
```

Or with OBS:

```bash
Server: rtmp://192.168.1.170/live
StreamKey: livestream
```

Publish more streams, such as `livestream2` and `livestream3`, and they spread over both origins.

> Note: Publish through the proxy, not to an origin directly. The proxy picks the origin of each stream and keeps no list of the streams that are on each origin, so a stream published straight to an origin may not be found.

## Step 6: Play RTMP stream from the proxy

RTMP URL is: `rtmp://192.168.1.170/live/livestream`, you can choose VLC or ffplay.

The proxy pulls each stream once from its origin, however many viewers play it. When an origin goes down, the stream moves to the other origin once the encoder publishes again, and the viewers stay connected, see [Failover](./edge.md#failover).

> Remark: Replace the IP `192.168.1.170` to your server IP.

## Legacy origin cluster

SRS still supports the legacy origin cluster, `origin_cluster` and `coworkers` in the `cluster` section of a vhost, where an origin redirects a player to the coworker that has the stream. The proxy does not follow that RTMP redirect, so use the proxy's load balancer, as above, instead of the coworkers.

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/sample-origin-cluster)
