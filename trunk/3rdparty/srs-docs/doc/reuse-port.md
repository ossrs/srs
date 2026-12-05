---
title: Reuse Port
sidebar_label: Reuse Port
hide_title: false
hide_table_of_contents: false
---

# Reuse Port

You can use REUSE_PORT for different use scenarios.

## For Edge Server

Since SRS 8, the edge is a mode of the Go proxy, `srs-proxy` with `PROXY_EDGE=on`, see [Edge](./edge.md).
SRS has no edge mode any more, so the two SRS edge servers on one port, `conf/edge.conf` and `conf/edge2.conf`,
are removed.

The proxy does not listen with SO_REUSEPORT. As a Go program, one proxy already uses every CPU of its machine.
To serve more viewers, run more edge proxies, each on its own machine or ports, behind an SLB or DNS. Each edge
proxy pulls a stream once from the origin.

## For Origin Server

You can use REUSE_PORT in Origin Server. Each Origin Server is isolated, only works for HLS:

```
              +-----------------+
Client --->-- + Origin Servers  +------> Player
              +-----------------+
```

> Note: If need to deliver RTMP or HTTP-FLV, pelease use [OriginCluster](./sample-origin-cluster.md).

Start the first Origin Server, listen at `1935` and `8080`, covert RTMP to HLS:

```bash
./objs/srs -c conf/origin.hls.only1.conf
```

Start the second Origin Server, listen at `1935` and `8080`, covert RTMP to HLS:

```bash
./objs/srs -c conf/origin.hls.only2.conf
```

Publish stream to origin, system will select a random Origin Server:

```bash
./objs/ffmpeg/bin/ffmpeg -re -i ./doc/source.flv -c copy -f flv rtmp://localhost/live/livestream1
```

Publish another stream to origin, system will select a random Origin Server:

```bash
./objs/ffmpeg/bin/ffmpeg -re -i ./doc/source.flv -c copy -f flv rtmp://localhost/live/livestream2
```

> Note: It works only for HLS, please use [OriginCluster](./sample-origin-cluster.md) for RTMP or HTTP-FLV.

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/reuse-port)


