---
title: HLS Cluster Deploy
sidebar_label: HLS Cluster Deploy
hide_title: false
hide_table_of_contents: false
---

# HLS Edge Cluster Example

This example builds an HLS edge cluster, like a CDN for HLS files: an SRS origin writes the HLS files, and NGINX edges cache and deliver them.

The SRS [Edge](./edge.md), the Go proxy with `PROXY_EDGE=on`, does not cache HLS: it forwards HLS requests to the origin. So an HTTP cache such as NGINX is the HLS edge.

**Suppose the server ip is 192.168.1.170**

## Step 1, Start the SRS origin, to generate HLS files

See [HLS](./hls.md).

Start SRS with HLS, served by its HTTP server on port `8080`:

```bash
docker run --rm -it -p 1935:1935 -p 8080:8080 \
  --env SRS_RTMP_LISTEN=1935 --env SRS_HTTP_SERVER_ENABLED=on --env SRS_HTTP_SERVER_LISTEN=8080 \
  --env SRS_VHOST_HLS_ENABLED=on --env SRS_VHOST_HLS_HLS_CTX=off --env SRS_VHOST_HLS_HLS_TS_CTX=off \
  ossrs/srs:8 ./objs/srs -e
```

> Note: `hls_ctx off` and `hls_ts_ctx off` keep the playlist and segment URLs free of a per-player query, so NGINX caches one copy for every player.

## Step 2, Config edge NGINX to deliver HLS files.

See [Nginx for HLS](./nginx-for-hls.md).

Save bellow as config, or use `trunk/conf/hls.edge.conf` of the SRS repository:

```bash
# conf/hls.edge.conf
worker_processes  3;
events {
    worker_connections  10240;
}

http {
    # For Proxy Cache.
    proxy_cache_path  /tmp/nginx-cache levels=1:2 keys_zone=srs_cache:8m max_size=1000m inactive=600m;
    proxy_temp_path /tmp/nginx-cache/tmp; 

    server {
        listen       8081;
        # For Proxy Cache.
        proxy_cache_valid  404      10s;
        proxy_cache_lock on;
        proxy_cache_lock_age 300s;
        proxy_cache_lock_timeout 300s;
        proxy_cache_min_uses 1;

        location ~ /.+/.*\.(m3u8)$ {
            proxy_pass http://127.0.0.1:8080$request_uri;
            # For Proxy Cache.
            proxy_cache srs_cache;
            proxy_cache_key $scheme$proxy_host$uri$args;
            proxy_cache_valid  200 302  10s;
        }
        location ~ /.+/.*\.(ts)$ {
            proxy_pass http://127.0.0.1:8080$request_uri;
            # For Proxy Cache.
            proxy_cache srs_cache;
            proxy_cache_key $scheme$proxy_host$uri;
            proxy_cache_valid  200 302  60m;
        }
    }
}
```

## Step 3, Start the NGINX Edge Server

```bash
nginx -c $(pwd)/conf/hls.edge.conf
```

> Note: Please follow instructions of [NGINX](https://nginx.org/) to download and install.

## Step 4, Publish RTMP stream to SRS Origin, to generate HLS files.

Use FFMPEG to publish stream:

```bash
for((;;)); do \
    ffmpeg -re -i ./doc/source.flv \
    -c copy -f flv rtmp://192.168.1.170/live/livestream; \
    sleep 1; \
done
```

Or use OBS to publish:

```bash
Server: rtmp://192.168.1.170/live
StreamKey: livestream
```

## Step 5, Play HLS stream

HLS by SRS Origin: `http://192.168.1.170:8080/live/livestream.m3u8`

HLS by NGINX Edge: `http://192.168.1.170:8081/live/livestream.m3u8`

Note: Please replace all ip 192.168.1.170 to your server ip.

## Step 6: Benchmark and More NGINX Edge Servers

Please use [srs-bench](https://github.com/ossrs/srs-bench#usage) to simulate a set of visitors:

```bash
docker run --rm -it --network=host --name sb ossrs/srs:sb \
  ./objs/sb_hls_load -c 100 -r http://192.168.1.170:8081/live/livestream.m3u8
```

You could run more NGINX from another server, use the same config.

Winlin 2014.11

![](https://ossrs.io/gif/v1/sls.gif?site=ossrs.io&path=/lts/doc/en/v7/sample-hls-cluster)
