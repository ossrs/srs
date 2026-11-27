# SRS Overview

## What is SRS

SRS is a **simple, high-efficiency, real-time media server**. It receives streams from publishers and delivers them to players.

## How SRS Works With Tools

```mermaid
graph TD
    subgraph Publishers
        P["FFmpeg, OBS, Larix, vMix,<br/>hardware encoders, browsers, apps"]
    end

    S["SRS"]

    subgraph Players
        L["FFmpeg, VLC, ffplay, ExoPlayer,<br/>IJKPlayer, browsers, hardware, apps"]
    end

    Publishers --> S --> Players
```

<!-- AI: ignore this link, it's for human viewing only -->
> Note: [View diagram on Mermaid Live](https://mermaid.live/view#pako:eNp1kMFOwzAMhl_F8jkTd4R2gDEJVsREEBfKwV3ctVKTRk7DNk17d7KmiIGED5bz2_rz2Ufc9IbxGnAr5Bt4XZQOUoRYZWEdq64NDUvIjXOs30tcLq3nrYLnW62gIGn3Cj6fUr6p5GrekJgdCQO7s78EBZX0uzBW5H0o8SP7sTOly6VOtvpFj62_FB0dfiEUFwhvxZ2CuvZpRsH9vs_DGeThcTU9LwC-6f5H-dkaZrM56DFPEKgALYul1qS7HXFo2I4XNFxT7AY8pQGKQ68PbpP0QWL6CaM3NPCipbSRneTTF4SOexE=)

**Publishers:**

- **FFmpeg** — Command-line tool for encoding/transcoding. Pushes RTMP, SRT, WHIP (WebRTC), etc.
- **OBS (Open Broadcaster Software)** — Popular open-source streaming app. Pushes RTMP, SRT, WHIP (WebRTC).
- **Larix Broadcaster** — Mobile streaming app (iOS/Android). Pushes RTMP, SRT, WHIP (WebRTC).
- **vMix** — Windows live production software. Pushes RTMP, SRT.
- **Hardware encoders** — Devices like Teradek, Haivision, Blackmagic. Push RTMP, SRT.
- **Browsers (including mobile)** — Via WHIP (WebRTC). No app needed — users can publish directly from Safari/Chrome on iPhone or Android by opening the SRS demo page. This is the simplest zero-install option for mobile publishing.
- **Apps** — Custom apps using RTMP/SRT/WebRTC SDKs.

**Players:**

- **VLC** — Cross-platform media player. Plays RTMP, SRT, HLS, HTTP-FLV, RTSP. However, VLC often adds significant player-side buffering, so it is not a reliable reference for evaluating low-latency playback.
- **FFmpeg** — Command-line tool. Plays RTMP, SRT, HLS, HTTP-FLV (all protocols except WHEP).
- **ffplay** — FFmpeg's built-in player. Same protocol support as FFmpeg (all except WHEP).
- **ExoPlayer** — Android media player library. Plays HLS, DASH.
- **IJKPlayer** — Cross-platform player based on FFmpeg (by Bilibili). Plays RTMP, HLS, HTTP-FLV.
- **mpegts.js (formerly flv.js)** — Browser JavaScript player. Plays HTTP-FLV, HTTP-TS, HLS via MSE.
- **Browsers** — Plays HTTP-FLV, HLS, HTTP-TS via MSE, and WHEP (WebRTC).
- **Hardware decoders** — Set-top boxes, smart TVs, etc. Play HLS, RTMP.
- **Apps** — Custom apps using player SDKs.

**Tools:**

- **FFmpeg** — https://ffmpeg.org
- **OBS** — https://obsproject.com
- **Larix Broadcaster** — https://softvelum.com/larix/
- **vMix** — https://www.vmix.com
- **VLC** — https://www.videolan.org/vlc/
- **ffplay** — https://ffmpeg.org/ffplay.html
- **ExoPlayer** — https://github.com/androidx/media
- **IJKPlayer** — https://github.com/bilibili/ijkplayer
- **mpegts.js (formerly flv.js)** — https://github.com/xqq/mpegts.js

## Protocols (Each Supports Input AND Output)

- **RTMP** — Publishers: OBS, FFmpeg, Larix. Players: VLC, ffplay. Traditional live streaming.
- **SRT** — Publishers: OBS, vMix, hardware. Players: ffplay, VLC, hardware. Long-distance, professional broadcast. In practice, SRT latency is often about 500ms to 1s, so it is in the low-latency / real-time class.
- **WebRTC** — Publishers: Browsers, apps. Players: Browsers, apps. Real-time communication, conferences. In practice, WebRTC latency is often about 50ms to 400ms, making it the lowest-latency protocol in SRS.
- **HLS/HTTP-FLV** — Players only: ExoPlayer, mpegts.js, browsers. Wide compatibility playback. HTTP-FLV is low latency, often about 1 to 3 seconds. HLS is the de facto standard for delivery, but latency is much higher: typically about 10 to 30 seconds. With aggressive tuning of playlist/segment settings and player buffering, HLS can sometimes be reduced to about 5 to 10 seconds, but it is still not a true low-latency protocol in normal practice.
- **RTSP** — Players only: VLC, FFmpeg, ffplay. Surveillance, IP cameras.

## Protocol Transmux (Converting Between Protocols)

SRS converts directly between protocols.

**Latency evaluation note:** End-to-end latency depends not only on SRS and the protocol, but also on the player. Some players, especially VLC, often add significant client-side buffering. Because of that, VLC is not a reliable reference when evaluating low-latency playback.

- **WebRTC to RTMP** — `rtc_to_rtmp on` in vhost config. Transcodes Opus to AAC audio.
- **RTMP to WebRTC** — `rtmp_to_rtc on` in vhost config. Transcodes AAC to Opus audio.
- **SRT to RTMP** — `srt_to_rtmp on` in vhost config. SRT uses MPEG-TS, demuxed to RTMP.
- **SRT to WebRTC** — Converts directly. Transcodes AAC to Opus audio.
- **GB28181 to RTMP** — For surveillance cameras pushing PS streams. Depends on external [srs-sip](https://github.com/ossrs/srs-sip) for SIP signaling.
- **RTMP to HLS** — Segments into `.m3u8` + `.ts` files. In normal deployments, latency is typically about 10 to 30 seconds. With aggressive tuning of segment duration, playlist window, and player buffering, it can sometimes be reduced to about 5 to 10 seconds.
- **RTMP to HTTP-FLV** — Transmux to FLV over HTTP. ~1s latency.
- **RTMP to HTTP-TS** — Transmux to MPEG-TS over HTTP.
- **RTMP to RTSP** — `rtmp_to_rtsp on` in vhost config. TCP transport only.
- **RTMP to MPEG-DASH** — Segments into DASH manifest + segments.

For live streaming, HLS is the de facto standard for delivery, but it has the highest latency. In normal practice, HLS is typically about 10 to 30 seconds. With aggressive tuning of segment duration, playlist size, and player buffering, it can sometimes be reduced to about 5 to 10 seconds. HTTP-FLV and RTMP are low-latency protocols, typically about 1 to 3 seconds. SRT and WebRTC are also low-latency / real-time protocols. Among them, WebRTC usually has the lowest latency, while SRT is often around 500ms to 1s. When evaluating latency, avoid using VLC as the reference player because its client-side buffering can dominate the observed delay.

## Codecs

**Video Codecs:**

- **H.264/AVC** — Core video codec, supported since v0.2 (2013). Works across all protocols: RTMP, HLS, HTTP-FLV, HTTP-TS, SRT, WebRTC, MPEG-DASH, GB28181, DVR.
- **H.265/HEVC** — Supported since v6.0 via Enhanced RTMP. Works across RTMP, HTTP-FLV, HTTP-TS, HLS (including fMP4/LLHLS in v7.0), MPEG-DASH, SRT, GB28181, DVR (MP4/FLV). WebRTC HEVC supported in v7.0 (RTMP↔WebRTC conversion, Safari playback).
- **AV1** — [Experimental] WebRTC only, v4.0.207+.
- **VP9** — WebRTC-to-WebRTC streaming only, v7.0.123+.

**Audio Codecs:**

- **AAC** — Core audio codec, supported since v1.0. Works across all protocols: RTMP, HLS, HTTP-FLV, HTTP-TS, SRT, MPEG-DASH, GB28181, DVR. Transcoded to Opus for WebRTC output.
- **MP3** — Supported for HLS (H.264+MP3), HTTP-FLV/TS, DVR. v1.0+. Transcoded to Opus for WebRTC output.
- **Opus** — WebRTC native audio codec, v4.0+. Transcoded to AAC for RTMP output. SRS includes built-in AAC↔Opus transcoding.
- **G.711 (PCMU/PCMA)** — WebRTC audio codec, v7.0.124+.

Only AAC, MP3, and Opus are supported (v7.0.102+). Other audio codecs are rejected.

**Codec Transcoding (Built-in):**

- **AAC to Opus** — Automatic when converting RTMP/SRT to WebRTC (`rtmp_to_rtc on`).
- **Opus to AAC** — Automatic when converting WebRTC to RTMP (`rtc_to_rtmp on`).
- **MP3 to Opus** — Automatic when converting RTMP(MP3) to WebRTC. v5.0.118+.

Audio transcoding uses FFmpeg's libavcodec API (linked as a library), not an external FFmpeg process. No built-in video transcoding — SRS transmuxes video without re-encoding. Use external FFmpeg for video transcoding.

**RTSP Output Codec Limitation:** SRS RTSP output (`rtmp_to_rtsp on`) only supports **H.264 + AAC**, even though the RTSP protocol itself supports many more codecs. This is an SRS implementation limitation, not a protocol limitation.

## Transport

Which underlying transport (TCP or UDP) each protocol uses in SRS:

- **RTMP** — TCP
- **SRT** — UDP. Built-in reliability and encryption over UDP.
- **WebRTC** — UDP. Also supports TCP, v5.0.60+.
- **HLS** — TCP (HTTP-based).
- **HTTP-FLV** — TCP (HTTP-based).
- **HTTP-TS** — TCP (HTTP-based).
- **MPEG-DASH** — TCP (HTTP-based).
- **RTSP** — TCP. SRS only supports TCP transport (no UDP/RTP interleaved).
- **GB28181** — TCP. PS stream over TCP.

Related transport protocols that are important in the media industry but **not supported by SRS or Oryx**:

- **RIST** — UDP. Reliable Internet Stream Transport. Similar to SRT: a reliable, low-latency media transport over UDP, with retransmission and encryption options.
- **MoQ** — UDP/QUIC. Media over QUIC. An IETF effort for low-latency media ingest and delivery over QUIC, usually over UDP and optionally through WebTransport.
- **WebTransport** — UDP/QUIC, HTTP/3-based. A browser and network transport API/protocol that can carry media data, and one possible substrate for MoQ.

## Most Common Usage

The simplest way to use SRS: publish an RTMP stream and play it.

Step 1: Build and run SRS.

```bash
cd srs/trunk
./configure && make
env SRS_RTMP_LISTEN=1935 SRS_HTTP_API_ENABLED=on SRS_HTTP_API_LISTEN=1985 \
    SRS_HTTP_SERVER_ENABLED=on SRS_HTTP_SERVER_LISTEN=8080 \
    SRS_VHOST_HTTP_REMUX_ENABLED=on SRS_VHOST_HLS_ENABLED=on \
    ./objs/srs -e
```

With `-e`, SRS uses only environment variables: it listens on RTMP port 1935, HTTP API port 1985, HTTP server port 8080, with HLS and HTTP-FLV enabled. Run `./objs/srs -h` for all variables. A config file also works, such as `./objs/srs -c conf/console.conf`.

Step 2: Publish RTMP. Use FFmpeg to push a stream (a test file `doc/source.flv` is included in the repo).

```bash
ffmpeg -re -i ./doc/source.flv -c copy -f flv rtmp://localhost/live/livestream
```

Step 3: Play.

- **RTMP** (VLC): `rtmp://localhost/live/livestream`  Note: VLC may add large playback latency because of player-side buffering, so it is not suitable for evaluating low-latency performance.
- **HTTP-FLV** (browser): [http://localhost:8080/live/livestream.flv](http://localhost:8080/players/srs_player.html?autostart=true&stream=livestream.flv)
- **HLS** (browser): [http://localhost:8080/live/livestream.m3u8](http://localhost:8080/players/srs_player.html?autostart=true&stream=livestream.m3u8)
- **WebRTC** (browser): [http://localhost:1985/rtc/v1/whep/?app=live&stream=livestream](http://localhost:8080/players/whep.html?autostart=true)

## Features

About the features supported by SRS.

**Protocols** — The streaming protocols supported by SRS.

- **RTMP** — SRS is fundamentally an RTMP server. It supports publishing and playing RTMP streams, which is the core foundation of SRS. All other protocols are built on top of RTMP as the base. v1.0, 2013
- **SRT** — SRS is also an SRT server. It supports publishing and playing SRT streams. SRS uses [libsrt](https://github.com/Haivision/srt) to create the SRT server. v4.0, 2020-01
- **SRT bonding** — SRS accepts a bonded SRT publisher: an encoder that sends one stream over several links (a libsrt socket group, in broadcast or backup mode), so the stream survives losing a link. Off by default: `srt_server.bonding on` or `SRS_SRT_SERVER_BONDING=on`, then a restart. See the Bonding section of `doc/srt.md`. v8.0
  - Publish only: a group in play mode is refused; players use plain SRT.
  - Encoders: FFmpeg and OBS cannot bond; the encoder must use libsrt socket groups.
  - At most 8 links per group; every link must reach the same SRS, though one may use IPv4 and another IPv6.
  - One client: the client IP in the API, hooks and security rules is the first link's address.
  - All links lost: SRS closes the group, and the encoder must start a new group to publish again.
  - Set a passphrase, or anyone who guesses a live group's ID can add a link to it.
  - Through the proxy: several proxies need the Redis load balancer, and links dialed at the same moment through two proxies may still reach two origins.
- **WebRTC** — SRS is also a WebRTC server, supporting WHIP for publishing and WHEP for playing streams. SRS is an SFU (Selective Forwarding Unit) server. It does not support TURN. It does not support P2P for WebRTC. v4.0, 2020-03
- **RTSP** — SRS only supports playing RTSP streams. Currently it only supports converting RTMP to RTSP. v7.0, 2025-07
- **HLS** — SRS supports converting RTMP to HLS. HLS is the best compatibility protocol, supported by all platforms, all browsers, and all operating systems. v1.0, 2013
- **MPEG-DASH** — SRS supports converting RTMP to DASH. DASH is similar to HLS, but not as widely supported by platforms as HLS. v5.0, 2022-11
- **HTTP-FLV** — SRS supports converting RTMP to HTTP-FLV. FLV is a similar protocol to RTMP. FLV is CDN friendly. However, FLV is not supported by iPhone. v2.0, 2015-01
- **GB28181** — SRS supports publishing streams using GB28181. SRS only supports TCP transport. SRS requires an external SIP server [srs-sip](https://github.com/ossrs/srs-sip). v5.0, 2022-10
- **Other Protocols** — Besides the commonly used protocols, SRS also supports converting RTMP to HTTP-TS (v2.0, 2015-01) and publishing by MPEG-TS over UDP (v2.0, 2015-01). These protocols are not commonly used.

**Transmuxing** — SRS supports transmuxing between different protocols.

- **Live Source** — If a packet enters the live source, it can be delivered by RTMP, HLS, HTTP-FLV, and HTTP-TS protocols. Other features like DVR and transcode can also be enabled.
- **SRT Source** — For SRT source, the input and output are SRT packets.
- **RTC Source** — For RTC source, the input is WHIP and the output is WHEP.

- **SRT to Live Source** — SRS supports converting SRT source to live source.
- **RTC to Live Source** — SRS supports converting RTC source to live source.
- **Live to RTC Source** — SRS supports converting live source to RTC source.

By default, transmuxing between sources is disabled. You need to enable it in the config.

**Clustering:**

- **Origin Cluster** — Used to extend the number of streams SRS can support. It is a group of independent SRS origin servers behind the SRS proxy, which picks an origin for each stream and routes its clients there; see [Proxy](#proxy). v7.0.16, 2024-09. The old origin cluster from v3.0, 2018-02, where origins connect to each other, stays in SRS 6.0.
- **Edge Cluster** — Used to extend the number of viewers a stream can support. Since SRS 8, the edge is the proxy's edge mode, see [Proxy](#proxy). The C++ edge, `cluster.mode remote` from v1.0, 2014-04, is removed: SRS refuses to start with it.
- **HLS Cluster** — Built by Nginx. It is a type of edge cluster for HLS. v5.0, 2022-04

**Maintenance:**

- **HTTP API** — You can query the system status like streams and stream details. You can also use the HTTP API to kick off streams and manage streams. v1.0, 2014-04
- **Log** — SRS provides traceable log. Traceable log means you can trace a stream from edge to origin, from one server to another, from source to consumer. v1.0, 2014-05
- **Prometheus Exporter** — SRS supports a Prometheus exporter. You can export the status of SRS to Prometheus, allowing you to pull the statistics of SRS into Prometheus. It is a very convenient and powerful feature. v5.0, 2022-09
- **HTTP Callback** — Allows you to listen and handle events, for example publish or play events. You can authenticate clients and reject publishers if you want. Since v0.9, 2013-12

**Others:**

- **Ingest** — A feature that uses FFmpeg to pull streams into SRS. v1.0, 2014-04
- **Forward** — SRS can forward streams to other servers. You can also use FFmpeg to forward streams from SRS to other servers. v1.0, 2013
- **Transcode** — SRS uses FFmpeg to transcode streams, especially video and audio to different codecs and sizes. v1.0, 2014-04
- **DVR** — SRS supports recording streams to files. You can use these files as VOD (Video on Demand). You can also use FFmpeg to pull streams from SRS and DVR to file. Besides this, HLS is in fact also a DVR feature. Since v1.0, 2014-04
- **Security** — SRS supports multiple access-control mechanisms: referer-based hotlink protection (`refer`), IP allow/deny rules (`security`), and HTTP callback for external authentication and verification. SRS does not provide a built-in username/password user management system; authentication is typically implemented by external logic such as HTTP callback or tokens. IP allow/deny rules were added in v2.0, 2015-01

## Proxy

The SRS proxy, `srs-proxy`, is a separate Go server in the SRS repository that builds an origin cluster. It sits in front of SRS origin servers, reads just enough of each client's protocol to find the stream, picks an origin, and forwards the bytes. It does not transcode or transmux; the origins do. It caches only in edge mode. Since v7.0.16, 2024-09.

**Protocols:** RTMP, HTTP-FLV, HTTP-TS, HLS, WebRTC (WHIP and WHEP), and SRT, for both publishing and playback. Converting between protocols, such as RTMP to HLS or WebRTC, needs the conversion enabled on every origin, because any origin may get the stream.

**Running it:**

- Build it from the repository root with Go: `make` writes `bin/srs-proxy`. There is no Docker image for the proxy yet.
- Configure it with environment variables or a `.env` file only; there is no config file.
- Default ports: RTMP 11935, HTTP API 11985, HTTP streaming 18080, WebRTC 18000/UDP, SRT 20080/UDP, and System API 12025. Set `PROXY_RTMP_SERVER`, `PROXY_HTTP_API`, `PROXY_HTTP_SERVER`, `PROXY_WEBRTC_SERVER`, `PROXY_SRT_SERVER`, and `PROXY_SYSTEM_API` to change them, such as to the usual 1935, 1985, 8080, 8000, and 10080 for clients.
- Each origin registers itself by heartbeat: `SRS_HEARTBEAT_ENABLED=on`, `SRS_HEARTBEAT_PORTS=on`, and `SRS_HEARTBEAT_URL=http://<proxy>:12025/api/v1/srs/register`. Reporting ports needs SRS v5.0.215, v6.0.156, v7.0.15, or later. Origins on the proxy's host need their own ports.
- To protect registration, set `PROXY_HTTP_API_AUTH_ENABLED=on`, `PROXY_HTTP_API_AUTH_TYPE=bearer`, and `PROXY_HTTP_API_AUTH_TOKEN` on the proxy, and the matching `SRS_HEARTBEAT_AUTH_*` on each origin. v8.0.28, 2026-08.
- For debugging with a server that does not register, such as nginx-rtmp, `PROXY_DEFAULT_BACKEND_ENABLED=on` and the `PROXY_DEFAULT_BACKEND_*` variables proxy to one fixed origin.

**Load balancing:**

- The first client of a stream picks a random origin among those with a heartbeat within `PROXY_ORIGIN_SERVER_TTL`, 300s by default. Every later client of that stream goes to the same origin, until that origin is past its TTL; then the next client picks again.
- **Memory load balancer** — the default, `PROXY_LOAD_BALANCER_TYPE=memory`, for one proxy.
- **Redis load balancer** — `PROXY_LOAD_BALANCER_TYPE=redis` with `PROXY_REDIS_HOST`, `PROXY_REDIS_PORT`, `PROXY_REDIS_PASSWORD`, and `PROXY_REDIS_DB`, for several proxies behind a network load balancer such as AWS NLB or a Kubernetes Service. Independent clusters sharing one Redis database use different `PROXY_REDIS_KEY_PREFIX` values, v8.0.4, 2026-07.

**Protocol notes:**

- **WebRTC** — the proxy rewrites only the port of the origin's candidate in the SDP answer, so each origin's candidate must be the address clients use to reach the proxy.
- **HLS** — each viewer is a session, named by an `spbhid` the proxy adds to the playlist and segment URLs, as SRS does with `hls_ctx`. A session ends after `PROXY_HLS_SESSION_TTL`, 120s by default, with no request. The URLs are unique per viewer, so an HLS cache such as NGINX in front of the proxy always misses.
- **SRT** — a client cannot change its address during a session, unlike WebRTC.

**HTTP hooks:** `PROXY_HOOKS_ON_PUBLISH`, `PROXY_HOOKS_ON_UNPUBLISH`, `PROXY_HOOKS_ON_PLAY`, and `PROXY_HOOKS_ON_STOP` call hooks with the body and reply of SRS `http_hooks`, for every protocol. `on_publish` or `on_play` can refuse a client before it reaches an origin. They are independent of the origins' own `http_hooks`. v8.0.82, 2026-12.

**Edge mode:** With `PROXY_EDGE=on`, RTMP and HTTP-FLV viewers of a stream share one pull from the origin, with a GOP cache, and the pull moves to another origin when its origin fails. `PROXY_EDGE_PROTOCOL` pulls over `rtmp`, `flv`, or `flvs`. HLS, HTTP-TS, WebRTC, and SRT viewers still get one connection to the origin each. The origin's `on_play` sees only the pull, so check each viewer with the proxy's hooks. Since SRS 8.

## Vision

SRS was created as a personal open source project. As a software engineer, William has benefited from countless open source projects — large and small — and has always appreciated the contributions of the open source community. Creating and maintaining SRS for over a decade is his way of giving back. The history is simple: it's open source culture.

SRS is a niche open source project — a media server with ~150,000 lines of code. Media servers are not used by everyone, so the user base will never be massive. This makes monetization impractical and undesirable.

But small doesn't mean worthless. Even a small, niche open source project provides real value to the developers who use it and to the broader open source community and culture. The core vision of SRS is to remain a **pure open source project, with no commercial or business approach**. Attempting to monetize a niche open source project would kill its community — especially when the community is small, the project needs to stay driven by volunteers and genuine contribution.

The challenge with this model has always been manpower. Volunteer-driven projects struggle to maintain consistent development and support. But AI changes this equation. AI can serve as an open source project maintainer — handling code, community support, and project health at a scale that wasn't possible before. This is the approach SRS is actively pursuing.

## Ecosystem

SRS is a media server, but the project also maintains several related tools. All projects are server-side — we don't maintain client-side projects like FFmpeg or WebRTC.

- **srs-bench** — A benchmark tool as a separate project. It supports benchmarking protocols including RTMP, WebRTC, HTTP-FLV, HLS, and GB28181, simulating thousands of publishers and players to measure and improve SRS performance.
- **Oryx** — An open source media server solution that integrates SRS, FFmpeg, and other media tools. It has a web console, a Go backend, and is designed for common media server use cases. Deployed as a single-node application.
- **state-threads** — A coroutine library that is the cornerstone of SRS. It is similar to a C version of Go's goroutine, allowing SRS to run millions of coroutines. We maintain this project as part of the SRS ecosystem.

## Comparison

- **Nginx-RTMP** — An Nginx module that supports RTMP and HLS. There are also Nginx modules for HTTP-FLV. However, Nginx doesn't support WebRTC or SRT, making it limited as a live streaming media server.
- **Janus** — A WebRTC SFU (Selective Forwarding Unit). Janus is designed for WebRTC, not live streaming — it doesn't support RTMP, HLS, or SRT. Both RTMP and SRT are critical protocols in live streaming, not for delivery but for ingesting streams.
- **Red5** — A media server similar to SRS in scope, but written in Java. Performance is significantly lower. The media streaming industry uses C/C++ — FFmpeg, WebRTC, x264, and nearly the entire ecosystem are written in C/C++. This matters for both performance and interoperability: media servers often need to link against these libraries directly, and using the same language makes integration straightforward.

SRS is a professional, C++-based media server purpose-built for the live streaming industry.

## Dependencies

SRS is a media server focused on **transmuxing** — converting between protocols without changing the codec. For example, publishing RTMP with H.264 and delivering it as HTTP-FLV, HLS, MPEG-DASH, or WebRTC, all in H.264. Transmuxing means repackaging the media stream into a different protocol format, not re-encoding.

**SRS implements almost all protocol code itself** — RTMP, HLS, MPEG-DASH, MP4, HTTP-FLV, HTTP-TS, WebRTC. The goal is to keep as much code as possible in a single repository, which is easier to maintain — especially with AI. Depending on many third-party projects across different repositories makes maintenance harder.

Despite the goal of self-contained code, SRS does use some third-party libraries (all MIT-compatible licenses):

- **libsrt** — SRT protocol implementation by Haivision. SRS plans to rewrite this protocol stack with AI in the future.
- **FFmpeg libavcodec** — Used for audio codec transcoding (AAC ↔ Opus). Live streaming commonly uses AAC, while WebRTC uses Opus. Communication systems (SIP, telecom) often use G.711. SRS needs to transcode between these audio codecs, and uses FFmpeg's codec library for this.
- **OpenSSL** — Used for HTTPS and WebRTC DTLS.
- **libsrtp** — Developed by Cisco, used to encrypt/decrypt RTP packets for WebRTC.
- **state-threads (ST)** — Coroutine library used for SRS's server architecture. SRS plans to rewrite this with AI in the future.
- **JSON parser** — Third-party JSON parsing library.

The long-term goal is to rewrite as many dependencies as possible into SRS itself, using AI. Protocols like SRT and server libraries like state-threads are candidates for rewriting. Crypto libraries (OpenSSL, libsrtp) and codec libraries are not planned for rewriting — they are too specialized and security-sensitive. Having all code in a single repository makes it more stable and easier for AI to maintain.

## Community

SRS has an open source community, but it is not a highly active one. There are several reasons for this.

Most maintainers are based in China — William worked in China for about 15–17 years, so most contributors are friends and colleagues from that time. After moving to Canada, he expanded connections with developers worldwide, especially in North America, but the community remains small.

The media server space is a niche industry. Not many developers need a media server — unlike client-side tools like FFmpeg or WebRTC that everyone uses, media servers serve a smaller audience. And when commercial media services exist, even fewer people build their own. This limits the size of any open source media server community, not just SRS.

SRS has been developed for over 13 years and has accumulated many useful features. But there is still a lot of work to do — many features to add, bugs to fix, and improvements to make. The project is maintained by volunteers with limited time, and development is not rapid.

**AI as Maintainer** — William is actively working on introducing AI as a project maintainer — not just for bug fixes or code generation, but as a full maintainer like himself. The approach is to build a comprehensive knowledge base so that AI can understand the project deeply: the architecture, design decisions, history, and community context. The goal is to have an AI maintainer within roughly six months (mid-2026). This is an experiment in using AI to maintain complex software projects — not just small ones, but projects like media servers written in C++ where you can't simply let AI generate code and push it to production. For any complex backend server or service, you need confidence that AI truly understands what it's doing before trusting it with real changes. The approach SRS is developing — building a deep knowledge base so AI can act as a real maintainer — applies broadly to any project where correctness and reliability matter.

**SRS Community Bot (OpenClaw):**
- William set up an OpenClaw robot for the SRS community on 2026-03-20.
- **Telegram group:** https://t.me/+RiynvKOxpQ42MGJl
- **Discord server:** https://discord.gg/yZ4BnPmHAd
- Join a group and mention (`@`) the **SRS Robot** to interact with it.
- The bot scales William's expertise to the community without requiring him to answer every question.
- **Telegram is recommended over Discord:** Telegram lets users create small, focused groups and invite the bot. Each small group provides a clean context window, while large groups mix unrelated conversations and reduce answer quality.

**How to Participate:**
- **Discord** — Join the SRS Discord community for discussions and support.
- **Monthly Community Meetings** — The community holds monthly meetings to discuss project status, AI maintainer progress, and how to use AI in open source maintenance. Everyone is welcome to join.

## Limitations

- **Edge Cluster** — The proxy's edge mode shares one pull only among RTMP and HTTP-FLV viewers. HLS, HTTP-TS, WebRTC, and SRT viewers each get their own connection to the origin.
- **Single-Threaded** — SRS is a single-threaded media server. There are no plans to support multi-threading — you can build a cluster to saturate all CPUs instead.
- **Windows** — SRS targets Linux for production, and macOS is suitable for development. Since SRS 8.0, SRS also runs natively on Windows x64: `srs.exe` is built with MSVC, and each release has a zip, `SRS-Windows-x86_64-<version>.zip`. It runs RTMP, HTTP-FLV, HLS, DASH, WebRTC, SRT, RTSP, GB28181, DVR, the HTTP API and callbacks, and passes the same black-box tests as Linux, but performance is not tuned: State Threads uses `WSAPoll`, not IOCP, and the system timer ticks every 15.6 ms. There are no Unix signals, so control is Ctrl+C or Ctrl+Break and the RAW API (`rpc=reload`, `rpc=reopen-log`), and the `/proc` system stats are 0. SRS 5.0.89 to 7.0.59 built on Windows with Cygwin64, which was removed in 7.0.60; WSL (Windows Subsystem for Linux) runs the Linux build too. See `doc/windows.md`.
- **No Commercial Support** — As a pure open source project, there is no commercial support team. We are exploring how to use AI to maintain the project and support the community.

## Performance

SRS is a high-performance C++ media server. Performance varies by protocol:

- **RTMP / HTTP-FLV** — Supports thousands of concurrent publishers and players. TCP-based protocols have the best performance.
- **WebRTC** — Supports hundreds of publishers and players. With audio transcoding (e.g., AAC↔Opus), only dozens of connections. UDP-based, so lower throughput than TCP protocols. Typical latency is about 50ms to 400ms.
- **SRT** — Performance is determined by [libsrt](https://github.com/Haivision/srt). Supports several hundred connections. Also UDP-based. Typical latency is about 500ms to 1s.

In general, UDP-based protocols (WebRTC, SRT) have lower performance than TCP-based protocols (RTMP, HTTP-FLV). SRS focuses on being a dedicated media server — it's not overly complicated, and performance is refined and improved with each version.

## Configuration

SRS uses both config files and environment variables to configure features.

Config files are in the `conf/` folder. Key files:

- **conf/full.conf** — Contains all configurations SRS supports. This is a reference/document — do not use it directly.
- **conf/srs.conf** — The default configuration. Enables some features but not all. Enable specific features by using or modifying the relevant config.
- **conf/docker.conf** — Used for Docker deployment. Has special settings (e.g., no daemon mode).
- **conf/console.conf** — Used for debugging or testing in the console.
- Other files exist for specific features like clustering, DVR, or different protocols.

SRS also supports configuration via environment variables. This is especially useful for Docker and cloud-native deployments — you can set environment variables in YAML files or other platforms without needing a separate config file. It's convenient to copy and paste, making documentation clearer. In the SRS docs, environment variables are often used to show how to run SRS with different configurations.

## Versions and Branches

SRS uses `develop` for the next major version and creates a versioned release branch when that major version enters its release line. A release branch does not by itself mean that the version has reached a stable `rN` release; use the Git tags and GitHub Releases to determine the release stage.

Current branch map:

- **`develop` is SRS 8** — SRS 8 is under active development. Until it enters its release line, users who want to try SRS 8 must build the `develop` branch from source. Treat it as unstable development code rather than a production release.
- **`7.0release` is the SRS 7 release line** — The branch exists, but release maturity must be read from its tags: `d` means development, `a` alpha, `b` beta, and `r` release, so only a `v7.0-rN` tag is a stable release. Docker tags such as `ossrs/srs:7` are available for the published SRS 7 milestones.
- **`6.0release` is the current stable release line** — The `r` suffix on its tags denotes a stable release.

Use these official locations when checking current status:

- Branches: https://github.com/ossrs/srs/branches
- Releases and maturity tags: https://github.com/ossrs/srs/releases
- Docker image tags: https://hub.docker.com/r/ossrs/srs/tags

When a user asks where to get **SRS 8**, do not answer only that it is unavailable or send them only to the Releases page. Explain that it is available as unreleased source on `develop`, while official packages and versioned Docker images require an SRS 8 release tag.
