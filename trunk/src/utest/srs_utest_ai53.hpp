//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI53_HPP
#define SRS_UTEST_AI53_HPP

/*
#include <srs_utest_ai53.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_rtc_conn.hpp>
#include <srs_app_rtc_source.hpp>
#include <srs_app_rtmp_conn.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_app_srt_conn.hpp>
#include <srs_app_srt_source.hpp>
#include <srs_app_stream_token.hpp>
#include <srs_kernel_error.hpp>
#ifdef SRS_RTSP
#include <srs_app_rtsp_source.hpp>
#endif
#include <srs_utest_ai08.hpp>
#include <srs_utest_ai15.hpp>
#include <srs_utest_ai32.hpp>
#include <srs_utest_ai38.hpp>
#include <srs_utest_manual_mock.hpp>

// The config of a vhost whose switches a test turns on: WebRTC and SRT on the server and the vhost, and every
// conversion off.
class MockAppConfigForStreamBridges : public MockAppConfig
{
public:
    bool rtsp_enabled_;
    bool rtsp_from_rtmp_;

public:
    MockAppConfigForStreamBridges();
    virtual ~MockAppConfigForStreamBridges();

public:
    virtual bool get_rtsp_server_enabled();
    virtual bool get_rtsp_enabled(std::string vhost);
    virtual bool get_rtsp_from_rtmp(std::string vhost);
};

// The source managers of one stream, as the server's are: each makes the real source of its protocol on the first
// fetch_or_create, and returns it after.
class MockRtmpSourcesForStreamBridges : public ISrsRtmpSourceManager
{
public:
    MockRtmpSourceHandler handler_;
    // The hubs of the source, unless the test gives its own.
    SrsOriginHubManager hubs_;
    SrsSharedPtr<SrsRtmpSource> source_;
    ISrsAppConfig *config_;
    ISrsRtcSourceManager *rtc_sources_;
    // The factory of the source when set.
    ISrsAppFactory *app_factory_;
    // The origin hubs of the source when set.
    ISrsOriginHubManager *origin_hubs_;
#ifdef SRS_RTSP
    ISrsRtspSourceManager *rtsp_sources_;
#endif

public:
    MockRtmpSourcesForStreamBridges();
    virtual ~MockRtmpSourcesForStreamBridges();

public:
    virtual srs_error_t fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtmpSource> &pps);
    virtual SrsSharedPtr<SrsRtmpSource> fetch(ISrsRequest *r);
    virtual void dispose();
    virtual srs_error_t initialize();
};

class MockRtcSourcesForStreamBridges : public ISrsRtcSourceManager
{
public:
    SrsSharedPtr<SrsRtcSource> source_;

public:
    MockRtcSourcesForStreamBridges();
    virtual ~MockRtcSourcesForStreamBridges();

public:
    virtual srs_error_t initialize();
    virtual srs_error_t fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtcSource> &pps);
    virtual SrsSharedPtr<SrsRtcSource> fetch(ISrsRequest *r);
};

class MockSrtSourcesForStreamBridges : public ISrsSrtSourceManager
{
public:
    SrsSharedPtr<SrsSrtSource> source_;

public:
    MockSrtSourcesForStreamBridges();
    virtual ~MockSrtSourcesForStreamBridges();

public:
    virtual srs_error_t initialize();
    virtual srs_error_t fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsSrtSource> &pps);
    virtual SrsSharedPtr<SrsSrtSource> fetch(ISrsRequest *r);
};

#ifdef SRS_RTSP
class MockRtspSourcesForStreamBridges : public ISrsRtspSourceManager
{
public:
    SrsSharedPtr<SrsRtspSource> source_;

public:
    MockRtspSourcesForStreamBridges();
    virtual ~MockRtspSourcesForStreamBridges();

public:
    virtual srs_error_t initialize();
    virtual srs_error_t fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtspSource> &pps);
    virtual SrsSharedPtr<SrsRtspSource> fetch(ISrsRequest *r);
};
#endif

// One stream, live/livestream, with a source per protocol, and the stream publish token every publisher takes first, as
// its connection does. A publisher publishes its own source and the sources it feeds by a bridge; a publishing source
// refuses another publisher, until the publisher stops.
class StreamBridgesUtestStream
{
public:
    MockAppConfigForStreamBridges config_;
    SrsStreamPublishTokenManager tokens_;
    MockRtmpSourcesForStreamBridges rtmp_;
    MockRtcSourcesForStreamBridges rtc_;
    MockSrtSourcesForStreamBridges srt_;
#ifdef SRS_RTSP
    MockRtspSourcesForStreamBridges rtsp_;
#endif

public:
    StreamBridgesUtestStream()
    {
        rtmp_.config_ = &config_;
        rtmp_.rtc_sources_ = &rtc_;
#ifdef SRS_RTSP
        rtmp_.rtsp_sources_ = &rtsp_;
#endif
    }

public:
    // Whether the source publishes, so it refuses another publisher.
    bool rtmp_publishing()
    {
        return rtmp_.source_.get() && !rtmp_.source_->can_publish();
    }
    bool rtc_publishing()
    {
        return rtc_.source_.get() && !rtc_.source_->can_publish();
    }
    bool srt_publishing()
    {
        return srt_.source_.get() && !srt_.source_->can_publish();
    }
    bool rtsp_publishing()
    {
#ifdef SRS_RTSP
        return rtsp_.source_.get() && !rtsp_.source_->can_publish();
#else
        return false;
#endif
    }
};

// An RTMP encoder publishing live/livestream to the stream, through its connection. Its stream is its own, or the
// stream of another publisher.
class StreamBridgesUtestRtmpPublisher : public StreamBridgesUtestStream
{
public:
    StreamBridgesUtestStream *stream_;
    SrsRtmpConn *conn_;
    SrsStreamPublishToken *token_;
    SrsSharedPtr<SrsRtmpSource> source_;

public:
    StreamBridgesUtestRtmpPublisher()
    {
        stream_ = this;
        conn_ = NULL;
        token_ = NULL;
    }
    StreamBridgesUtestRtmpPublisher(StreamBridgesUtestStream *stream)
    {
        stream_ = stream;
        conn_ = NULL;
        token_ = NULL;
    }
    virtual ~StreamBridgesUtestRtmpPublisher()
    {
        srs_freep(token_);
        srs_freep(conn_);
    }

public:
    // The encoder connects and asks to publish.
    srs_error_t connect()
    {
        srs_error_t err = srs_success;

        conn_ = new SrsRtmpConn(new MockRtmpTransportForDoCycle(), "192.168.1.100", 1935);
        conn_->config_ = &stream_->config_;
        conn_->assemble();
        conn_->rtmp_sources_ = &stream_->rtmp_;
        conn_->rtc_sources_ = &stream_->rtc_;
        conn_->srt_sources_ = &stream_->srt_;
        conn_->info_->req_->vhost_ = "__defaultVhost__";
        conn_->info_->req_->app_ = "live";
        conn_->info_->req_->stream_ = "livestream";

        if ((err = stream_->rtmp_.fetch_or_create(conn_->info_->req_, source_)) != srs_success) {
            return srs_error_wrap(err, "rtmp source");
        }

        return err;
    }
    srs_error_t publish()
    {
        srs_error_t err = srs_success;

        if ((err = stream_->tokens_.acquire_token(conn_->info_->req_, token_)) != srs_success) {
            return srs_error_wrap(err, "token");
        }

        if ((err = conn_->acquire_publish(source_)) != srs_success) {
            srs_freep(token_);
            return srs_error_wrap(err, "publish");
        }

        return err;
    }
    void unpublish()
    {
        conn_->release_publish(source_);
        srs_freep(token_);
    }
};

// An SRT encoder publishing live/livestream to the stream, through its connection. Its stream is its own, or the
// stream of another publisher.
class StreamBridgesUtestSrtPublisher : public StreamBridgesUtestStream
{
public:
    StreamBridgesUtestStream *stream_;
    SrsMpegtsSrtConn *conn_;
    SrsStreamPublishToken *token_;

public:
    StreamBridgesUtestSrtPublisher()
    {
        stream_ = this;
        conn_ = NULL;
        token_ = NULL;
    }
    StreamBridgesUtestSrtPublisher(StreamBridgesUtestStream *stream)
    {
        stream_ = stream;
        conn_ = NULL;
        token_ = NULL;
    }
    virtual ~StreamBridgesUtestSrtPublisher()
    {
        srs_freep(token_);
        srs_freep(conn_);
    }

public:
    srs_error_t connect()
    {
        srs_error_t err = srs_success;

        conn_ = new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000);
        conn_->config_ = &stream_->config_;
        conn_->rtmp_sources_ = &stream_->rtmp_;
        conn_->rtc_sources_ = &stream_->rtc_;
        conn_->srt_sources_ = &stream_->srt_;
        conn_->req_->vhost_ = "__defaultVhost__";
        conn_->req_->app_ = "live";
        conn_->req_->stream_ = "livestream";

        if ((err = stream_->srt_.fetch_or_create(conn_->req_, conn_->srt_source_)) != srs_success) {
            return srs_error_wrap(err, "srt source");
        }

        return err;
    }
    srs_error_t publish()
    {
        srs_error_t err = srs_success;

        if ((err = stream_->tokens_.acquire_token(conn_->req_, token_)) != srs_success) {
            return srs_error_wrap(err, "token");
        }

        if ((err = conn_->acquire_publish()) != srs_success) {
            srs_freep(token_);
            return srs_error_wrap(err, "publish");
        }

        return err;
    }
    void unpublish()
    {
        conn_->release_publish();
        srs_freep(token_);
    }
};

// A WHIP publisher of Opus and H.264 publishing live/livestream to the stream: its session takes the token and the WebRTC
// source when its SDP is done, as SrsRtcConnection::add_publisher does, and the WHIP DELETE frees it. Its stream is
// its own, or the stream of another publisher.
class StreamBridgesUtestWhipPublisher : public StreamBridgesUtestStream
{
public:
    StreamBridgesUtestStream *stream_;
    MockAppStatistic stat_;
    MockRtcAsyncCallRequest req_;
    // The token is keyed by the stream URL as SrsRequest makes it, as for the RTMP and SRT publishers.
    MockSrsRequest token_req_;
    MockRtcAsyncTaskExecutor exec_;
    MockExpire expire_;
    MockRtcPacketReceiver receiver_;
    MockRtcTrackDescriptionFactory tracks_;
    SrsRtcPublishStream *publisher_;
    SrsStreamPublishToken *token_;

public:
    StreamBridgesUtestWhipPublisher() : req_("__defaultVhost__", "live", "livestream"), token_req_("__defaultVhost__", "live", "livestream")
    {
        stream_ = this;
        publisher_ = NULL;
        token_ = NULL;
    }
    StreamBridgesUtestWhipPublisher(StreamBridgesUtestStream *stream) : req_("__defaultVhost__", "live", "livestream"), token_req_("__defaultVhost__", "live", "livestream")
    {
        stream_ = stream;
        publisher_ = NULL;
        token_ = NULL;
    }
    virtual ~StreamBridgesUtestWhipPublisher()
    {
        unpublish();
    }

public:
    // The SDP is done: the session takes the token and the WebRTC source, and waits for DTLS to start.
    srs_error_t create()
    {
        srs_error_t err = srs_success;

        if ((err = stream_->tokens_.acquire_token(&token_req_, token_)) != srs_success) {
            return srs_error_wrap(err, "token");
        }

        SrsUniquePtr<SrsRtcSourceDescription> desc(tracks_.create_stream_description());
        SrsSharedPtr<SrsRtcSource> source;
        if ((err = stream_->rtc_.fetch_or_create(&req_, source)) != srs_success) {
            srs_freep(token_);
            return srs_error_wrap(err, "rtc source");
        }
        if (!source->can_publish()) {
            srs_freep(token_);
            return srs_error_new(ERROR_RTC_SOURCE_BUSY, "stream %s busy", req_.get_stream_url().c_str());
        }
        source->set_stream_created();
        source->set_stream_desc(desc.get());

        SrsContextId cid;
        cid.set_value("stream-bridges-whip");
        publisher_ = new SrsRtcPublishStream(&exec_, &expire_, &receiver_, cid);
        publisher_->config_ = &stream_->config_;
        publisher_->stat_ = &stat_;
        publisher_->rtc_sources_ = &stream_->rtc_;
        publisher_->rtmp_sources_ = &stream_->rtmp_;
        publisher_->srt_sources_ = &stream_->srt_;

        if ((err = publisher_->initialize(&req_, desc.get())) != srs_success) {
            srs_freep(publisher_);
            srs_freep(exec_.last_task_);
            srs_freep(token_);
            return srs_error_wrap(err, "initialize");
        }

        return err;
    }
    // The SDP and DTLS are done: the publish stream starts and publishes.
    srs_error_t publish()
    {
        srs_error_t err = srs_success;

        if ((err = create()) != srs_success) {
            return srs_error_wrap(err, "create");
        }

        return publisher_->start();
    }
    // The session is freed with no stop, as when its DTLS fails or times out, or its connection is disposed.
    void drop()
    {
        srs_freep(publisher_);
        srs_freep(exec_.last_task_);
        srs_freep(token_);
    }
    void unpublish()
    {
        if (publisher_) {
            publisher_->stop();
        }
        srs_freep(publisher_);
        srs_freep(exec_.last_task_);
        srs_freep(token_);
    }
};

#endif
