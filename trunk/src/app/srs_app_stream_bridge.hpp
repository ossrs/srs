//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_APP_STREAM_BRIDGE_HPP
#define SRS_APP_STREAM_BRIDGE_HPP

#include <srs_core.hpp>

#include <string>

#include <srs_core_autofree.hpp>
#include <srs_kernel_codec.hpp>

class ISrsRequest;
class ISrsAppConfig;
class ISrsRtmpSourceManager;
class ISrsRtcSourceManager;
class ISrsSrtSourceManager;
class SrsMediaPacket;
class SrsRtmpSource;
class SrsRtcSource;
class SrsSrtSource;
class SrsHttpSource;
class SrsRtmpFormat;
class SrsMetaCache;
class SrsRtpPacket;
class SrsRtcRtpBuilder;
#ifdef SRS_RTSP
class SrsRtspSource;
class SrsRtspRtpBuilder;
#endif
class SrsRtcFrameBuilder;
class ISrsStreamBridge;
class SrsSrtFrameBuilder;
class SrsSrtPacket;
class ISrsAppFactory;
class ISrsOriginHub;

enum SrsStreamProtocol {
    SrsStreamProtocolRtmp = 0,
    SrsStreamProtocolSrt,
    SrsStreamProtocolRtc,
};

// The bridges a publisher's stream goes through, by its protocol and its vhost config. It only routes: the stream
// publish token already admits one publisher per stream over any protocol. No bridge feeds the publisher's own
// protocol. Every publisher feeds the origin hub through the RTMP source.
class SrsBridgeSwitches
{
public:
    bool rtmp_to_rtc_;
    bool rtmp_to_rtsp_;
    bool srt_to_rtmp_;
    bool srt_to_rtc_;
    bool rtc_to_rtmp_;
    bool rtmp_to_http_;

public:
    SrsBridgeSwitches();
    virtual ~SrsBridgeSwitches();

public:
    void initialize(ISrsAppConfig *config, SrsStreamProtocol publisher, std::string vhost);
};

class ISrsFrameTarget
{
public:
    ISrsFrameTarget();
    virtual ~ISrsFrameTarget();

public:
    virtual srs_error_t on_frame(SrsMediaPacket *frame) = 0;
};

class ISrsRtpTarget
{
public:
    ISrsRtpTarget();
    virtual ~ISrsRtpTarget();

public:
    virtual srs_error_t on_rtp(SrsRtpPacket *pkt) = 0;
};

class ISrsSrtTarget
{
public:
    ISrsSrtTarget();
    virtual ~ISrsSrtTarget();

public:
    virtual srs_error_t on_srt_packet(SrsSrtPacket *pkt) = 0;
};

// The RTMP source's one bridge, to WebRTC and RTSP by converting each frame, and to HTTP by passing the messages as they
// are, since the HTTP stream is the RTMP stream in another container, with the flags and the GOP cache settings the
// RTMP source parsed from the stream. It feeds the origin hub of the stream with the format the RTMP source parsed.
class ISrsRtmpBridge
{
public:
    ISrsRtmpBridge();
    virtual ~ISrsRtmpBridge();

public:
    virtual srs_error_t initialize(ISrsRequest *r) = 0;
    virtual srs_error_t on_publish() = 0;
    virtual void on_unpublish() = 0;
    virtual srs_error_t on_meta_data(SrsMediaPacket *shared_metadata, bool drop_for_reduce) = 0;
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsRtmpFormat *format, bool is_sequence_header, bool drop_for_reduce) = 0;
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsRtmpFormat *format, bool is_sequence_header, bool drop_for_reduce) = 0;
    virtual void set_cache(bool enabled) = 0;
    virtual void set_gop_cache_max_frames(int v) = 0;
    // Whether a source this bridge feeds has a player.
    virtual bool has_players() = 0;
};

class SrsRtmpBridge : public ISrsRtmpBridge
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
#ifdef SRS_FFMPEG_FIT
    SrsRtcRtpBuilder *rtp_builder_;
#endif
#ifdef SRS_RTSP
    SrsRtspRtpBuilder *rtsp_builder_;
#endif
    SrsSharedPtr<SrsRtcSource> rtc_target_;
#ifdef SRS_RTSP
    SrsSharedPtr<SrsRtspSource> rtsp_target_;
#endif
    SrsSharedPtr<SrsHttpSource> http_target_;
    SrsSharedPtr<ISrsOriginHub> hub_target_;

public:
    SrsRtmpBridge(ISrsAppFactory *factory);
    virtual ~SrsRtmpBridge();

public:
    bool empty();
    void enable_rtmp2rtc(SrsSharedPtr<SrsRtcSource> rtc_source);
#ifdef SRS_RTSP
    void enable_rtmp2rtsp(SrsSharedPtr<SrsRtspSource> rtsp_source);
#endif
    void enable_rtmp2http(SrsSharedPtr<SrsHttpSource> http_source);
    void enable_rtmp2hub(SrsSharedPtr<ISrsOriginHub> hub);

public:
    virtual srs_error_t initialize(ISrsRequest *r);
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_meta_data(SrsMediaPacket *shared_metadata, bool drop_for_reduce);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsRtmpFormat *format, bool is_sequence_header, bool drop_for_reduce);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsRtmpFormat *format, bool is_sequence_header, bool drop_for_reduce);
    virtual void set_cache(bool enabled);
    virtual void set_gop_cache_max_frames(int v);
    virtual bool has_players();
    // Converts a frame for the WebRTC and RTSP targets.
    virtual srs_error_t on_frame(SrsMediaPacket *frame);
};

class ISrsSrtBridge : public ISrsSrtTarget
{
public:
    ISrsSrtBridge();
    virtual ~ISrsSrtBridge();

public:
    virtual srs_error_t initialize(ISrsRequest *r) = 0;
    virtual srs_error_t on_publish() = 0;
    virtual void on_unpublish() = 0;
};

class SrsSrtBridge : public ISrsSrtBridge, public ISrsFrameTarget
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    SrsSrtFrameBuilder *frame_builder_;
    SrsSharedPtr<SrsRtmpSource> rtmp_target_;
#ifdef SRS_FFMPEG_FIT
    SrsRtcRtpBuilder *rtp_builder_;
#endif
    SrsSharedPtr<SrsRtcSource> rtc_target_;

public:
    SrsSrtBridge(ISrsAppFactory *factory);
    virtual ~SrsSrtBridge();
    void assemble(); // Not in the constructor, to avoid calling functions there.

public:
    bool empty();
    void enable_srt2rtmp(SrsSharedPtr<SrsRtmpSource> rtmp_source);
    void enable_srt2rtc(SrsSharedPtr<SrsRtcSource> rtc_source);

public:
    virtual srs_error_t initialize(ISrsRequest *r);
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_srt_packet(SrsSrtPacket *pkt);
    virtual srs_error_t on_frame(SrsMediaPacket *frame);
};

class ISrsRtcBridge : public ISrsRtpTarget
{
public:
    ISrsRtcBridge();
    virtual ~ISrsRtcBridge();

public:
    virtual srs_error_t initialize(ISrsRequest *r) = 0;
    virtual srs_error_t setup_codec(SrsAudioCodecId acodec, SrsVideoCodecId vcodec) = 0;
    virtual srs_error_t on_publish() = 0;
    virtual void on_unpublish() = 0;
};

class SrsRtcBridge : public ISrsRtcBridge
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsRequest *req_;
#ifdef SRS_FFMPEG_FIT
    SrsRtcFrameBuilder *frame_builder_;
#endif
    SrsSharedPtr<SrsRtmpSource> rtmp_target_;

public:
    SrsRtcBridge(ISrsAppFactory *factory);
    virtual ~SrsRtcBridge();

public:
    bool empty();
    void enable_rtc2rtmp(SrsSharedPtr<SrsRtmpSource> rtmp_target);

public:
    virtual srs_error_t initialize(ISrsRequest *r);
    virtual srs_error_t setup_codec(SrsAudioCodecId acodec, SrsVideoCodecId vcodec);
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_rtp(SrsRtpPacket *pkt);
};

#endif
