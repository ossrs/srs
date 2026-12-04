//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai53.hpp>

#include <srs_kernel_error.hpp>

MockAppConfigForStreamBridges::MockAppConfigForStreamBridges()
{
    rtsp_enabled_ = false;
    rtsp_from_rtmp_ = false;

    rtc_server_enabled_ = true;
    rtc_enabled_ = true;
    srt_enabled_ = true;
    rtc_from_rtmp_ = false;
    srt_to_rtmp_ = false;
    rtc_to_rtmp_ = false;
}

MockAppConfigForStreamBridges::~MockAppConfigForStreamBridges()
{
}

bool MockAppConfigForStreamBridges::get_rtsp_server_enabled()
{
    return rtsp_enabled_;
}

bool MockAppConfigForStreamBridges::get_rtsp_enabled(std::string vhost)
{
    return rtsp_enabled_;
}

bool MockAppConfigForStreamBridges::get_rtsp_from_rtmp(std::string vhost)
{
    return rtsp_from_rtmp_;
}

MockRtmpSourcesForStreamBridges::MockRtmpSourcesForStreamBridges()
{
    config_ = NULL;
    rtc_sources_ = NULL;
    app_factory_ = NULL;
    origin_hubs_ = NULL;
#ifdef SRS_RTSP
    rtsp_sources_ = NULL;
#endif
}

MockRtmpSourcesForStreamBridges::~MockRtmpSourcesForStreamBridges()
{
}

srs_error_t MockRtmpSourcesForStreamBridges::fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtmpSource> &pps)
{
    srs_error_t err = srs_success;

    if (!source_.get()) {
        SrsRtmpSource *source = new SrsRtmpSource();
        source->handler_ = &handler_;
        source->config_ = config_;
        source->rtc_sources_ = rtc_sources_;
#ifdef SRS_RTSP
        source->rtsp_sources_ = rtsp_sources_;
#endif
        if (app_factory_) {
            source->app_factory_ = app_factory_;
        }
        source->origin_hubs_ = origin_hubs_ ? origin_hubs_ : &hubs_;
        SrsSharedPtr<SrsRtmpSource> wrapper(source);
        source->assemble();
        if ((err = source->initialize(wrapper, r)) != srs_success) {
            return srs_error_wrap(err, "rtmp source");
        }
        source_ = wrapper;
    }

    pps = source_;
    return err;
}

SrsSharedPtr<SrsRtmpSource> MockRtmpSourcesForStreamBridges::fetch(ISrsRequest *r)
{
    return source_;
}

void MockRtmpSourcesForStreamBridges::dispose()
{
}

srs_error_t MockRtmpSourcesForStreamBridges::initialize()
{
    return srs_success;
}

MockRtcSourcesForStreamBridges::MockRtcSourcesForStreamBridges()
{
}

MockRtcSourcesForStreamBridges::~MockRtcSourcesForStreamBridges()
{
}

srs_error_t MockRtcSourcesForStreamBridges::initialize()
{
    return srs_success;
}

srs_error_t MockRtcSourcesForStreamBridges::fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtcSource> &pps)
{
    srs_error_t err = srs_success;

    if (!source_.get()) {
        SrsSharedPtr<SrsRtcSource> source(new SrsRtcSource());
        source->assemble();
        if ((err = source->initialize(r)) != srs_success) {
            return srs_error_wrap(err, "rtc source");
        }
        source_ = source;
    }

    pps = source_;
    return err;
}

SrsSharedPtr<SrsRtcSource> MockRtcSourcesForStreamBridges::fetch(ISrsRequest *r)
{
    return source_;
}

MockSrtSourcesForStreamBridges::MockSrtSourcesForStreamBridges()
{
}

MockSrtSourcesForStreamBridges::~MockSrtSourcesForStreamBridges()
{
}

srs_error_t MockSrtSourcesForStreamBridges::initialize()
{
    return srs_success;
}

srs_error_t MockSrtSourcesForStreamBridges::fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsSrtSource> &pps)
{
    srs_error_t err = srs_success;

    if (!source_.get()) {
        SrsSharedPtr<SrsSrtSource> source(new SrsSrtSource());
        source->assemble();
        if ((err = source->initialize(r)) != srs_success) {
            return srs_error_wrap(err, "srt source");
        }
        source_ = source;
    }

    pps = source_;
    return err;
}

SrsSharedPtr<SrsSrtSource> MockSrtSourcesForStreamBridges::fetch(ISrsRequest *r)
{
    return source_;
}

#ifdef SRS_RTSP
MockRtspSourcesForStreamBridges::MockRtspSourcesForStreamBridges()
{
}

MockRtspSourcesForStreamBridges::~MockRtspSourcesForStreamBridges()
{
}

srs_error_t MockRtspSourcesForStreamBridges::initialize()
{
    return srs_success;
}

srs_error_t MockRtspSourcesForStreamBridges::fetch_or_create(ISrsRequest *r, SrsSharedPtr<SrsRtspSource> &pps)
{
    srs_error_t err = srs_success;

    if (!source_.get()) {
        SrsSharedPtr<SrsRtspSource> source(new SrsRtspSource());
        source->assemble();
        if ((err = source->initialize(r)) != srs_success) {
            return srs_error_wrap(err, "rtsp source");
        }
        source_ = source;
    }

    pps = source_;
    return err;
}

SrsSharedPtr<SrsRtspSource> MockRtspSourcesForStreamBridges::fetch(ISrsRequest *r)
{
    return source_;
}
#endif

// With rtmp_to_rtc, an RTMP publisher feeds the WebRTC source, which its players read; it feeds no SRT or RTSP
// source.
VOID TEST(StreamBridgesTest, RtmpPublisherFeedsWebrtcWithRtmpToRtc)
{
    srs_error_t err;

    StreamBridgesUtestRtmpPublisher s;
    s.config_.rtc_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_TRUE(s.rtc_publishing());
    EXPECT_FALSE(s.srt_publishing());
    EXPECT_FALSE(s.rtsp_publishing());

    s.unpublish();
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
}

// Without rtmp_to_rtc, an RTMP publisher feeds only its own source, so a WHIP publisher may still publish the WebRTC
// source once the RTMP publisher stops.
VOID TEST(StreamBridgesTest, RtmpPublisherFeedsNoWebrtcWithoutRtmpToRtc)
{
    srs_error_t err;

    StreamBridgesUtestRtmpPublisher s;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
    EXPECT_FALSE(s.srt_publishing());
    EXPECT_FALSE(s.rtsp_publishing());

    s.unpublish();
    EXPECT_FALSE(s.rtmp_publishing());
}

#ifdef SRS_RTSP
// With rtsp_from_rtmp on an RTSP server, an RTMP publisher feeds the RTSP source.
VOID TEST(StreamBridgesTest, RtmpPublisherFeedsRtspWithRtspFromRtmp)
{
    srs_error_t err;

    StreamBridgesUtestRtmpPublisher s;
    s.config_.rtsp_enabled_ = true;
    s.config_.rtsp_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_TRUE(s.rtsp_publishing());
    EXPECT_FALSE(s.rtc_publishing());

    s.unpublish();
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtsp_publishing());
}
#endif

// With rtmp_to_rtc, a WebRTC player of the stream an RTMP encoder publishes is a player of the stream: with
// publish.kickoff_for_idle, the encoder is not idle while it plays, and the idle time runs from when it leaves.
VOID TEST(StreamBridgesTest, RtmpPublisherNotIdleWhileWebrtcPlays)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    StreamBridgesUtestRtmpPublisher s;
    s.config_.rtc_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());
    s.source_->clk_ = &clock;
    HELPER_EXPECT_SUCCESS(s.publish());

    ISrsRtcConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.rtc_.source_->create_consumer(consumer));

    clock.now_ = 200 * SRS_UTIME_SECONDS;
    EXPECT_FALSE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    srs_freep(consumer);
    EXPECT_FALSE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));
    clock.now_ = 210 * SRS_UTIME_SECONDS + 1;
    EXPECT_TRUE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    s.unpublish();
}

#ifdef SRS_RTSP
// With rtsp_from_rtmp, an RTSP player of the stream an RTMP encoder publishes is a player of the stream, as a WebRTC
// player is.
VOID TEST(StreamBridgesTest, RtmpPublisherNotIdleWhileRtspPlays)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    StreamBridgesUtestRtmpPublisher s;
    s.config_.rtsp_enabled_ = true;
    s.config_.rtsp_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());
    s.source_->clk_ = &clock;
    HELPER_EXPECT_SUCCESS(s.publish());

    SrsRtspConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.rtsp_.source_->create_consumer(consumer));

    clock.now_ = 200 * SRS_UTIME_SECONDS;
    EXPECT_FALSE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    srs_freep(consumer);
    clock.now_ = 210 * SRS_UTIME_SECONDS + 1;
    EXPECT_FALSE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));
    clock.now_ = 220 * SRS_UTIME_SECONDS + 2;
    EXPECT_TRUE(s.source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    s.unpublish();
}
#endif

// With srt_to_rtmp and rtmp_to_rtc, an SRT publisher feeds the RTMP source and the WebRTC source.
VOID TEST(StreamBridgesTest, SrtPublisherFeedsRtmpAndWebrtc)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher s;
    s.config_.srt_to_rtmp_ = true;
    s.config_.rtc_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.srt_publishing());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_TRUE(s.rtc_publishing());

    s.unpublish();
    EXPECT_FALSE(s.srt_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
}

// With srt_to_rtmp only, an SRT publisher feeds the RTMP source, and not the WebRTC source.
VOID TEST(StreamBridgesTest, SrtPublisherFeedsRtmpWithSrtToRtmp)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher s;
    s.config_.srt_to_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.srt_publishing());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());

    s.unpublish();
    EXPECT_FALSE(s.srt_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
}

// rtmp_to_rtc switches SRT to WebRTC too, which SRS converts directly, so it works with srt_to_rtmp off, and the RTMP
// source stays free.
VOID TEST(StreamBridgesTest, SrtPublisherFeedsWebrtcWithoutSrtToRtmp)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher s;
    s.config_.rtc_from_rtmp_ = true;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.srt_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_TRUE(s.rtc_publishing());

    s.unpublish();
    EXPECT_FALSE(s.srt_publishing());
    EXPECT_FALSE(s.rtc_publishing());
}

// With both switches off, an SRT publisher feeds only its own source.
VOID TEST(StreamBridgesTest, SrtPublisherFeedsNothingWithSwitchesOff)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher s;
    HELPER_EXPECT_SUCCESS(s.connect());

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.srt_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());

    s.unpublish();
    EXPECT_FALSE(s.srt_publishing());
}

// With rtc_to_rtmp, a WHIP publisher feeds the RTMP source, and no SRT source.
VOID TEST(StreamBridgesTest, WhipPublisherFeedsRtmpWithRtcToRtmp)
{
    srs_error_t err;

    StreamBridgesUtestWhipPublisher s;
    s.config_.rtc_to_rtmp_ = true;

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtc_publishing());
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_FALSE(s.srt_publishing());

    s.unpublish();
    EXPECT_FALSE(s.rtc_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
}

// Without rtc_to_rtmp, a WHIP publisher feeds only its own source.
VOID TEST(StreamBridgesTest, WhipPublisherFeedsNoRtmpWithoutRtcToRtmp)
{
    srs_error_t err;

    StreamBridgesUtestWhipPublisher s;

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtc_publishing());
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.srt_publishing());

    s.unpublish();
    EXPECT_FALSE(s.rtc_publishing());
}

// With rtc_to_rtmp, a WHIP publisher whose DTLS never completes holds the WebRTC source and never feeds the RTMP
// source; freeing its session frees the WebRTC source, the RTMP source never publishes, and the next WHIP publisher
// publishes and feeds the RTMP source.
VOID TEST(StreamBridgesTest, WhipPublisherDroppedBeforeDtls)
{
    srs_error_t err;

    StreamBridgesUtestStream stream;
    stream.config_.rtc_to_rtmp_ = true;

    if (true) {
        StreamBridgesUtestWhipPublisher s(&stream);
        HELPER_EXPECT_SUCCESS(s.create());
        EXPECT_TRUE(stream.rtc_publishing());
        EXPECT_FALSE(stream.rtmp_publishing());

        s.drop();
        EXPECT_FALSE(stream.rtc_publishing());
        EXPECT_FALSE(stream.rtmp_publishing());
    }

    if (true) {
        StreamBridgesUtestWhipPublisher s(&stream);
        HELPER_EXPECT_SUCCESS(s.publish());
        EXPECT_TRUE(stream.rtc_publishing());
        EXPECT_TRUE(stream.rtmp_publishing());

        s.unpublish();
        EXPECT_FALSE(stream.rtc_publishing());
        EXPECT_FALSE(stream.rtmp_publishing());
    }
}

// The switches on an origin with every server and switch on. Each publisher feeds the other protocols as the
// switches say: only RTMP feeds RTSP, SRT feeds WebRTC itself, as rtmp_to_rtc
// switches it, and no bridge feeds the publisher's own protocol.
VOID TEST(StreamBridgesTest, TableOnOriginWithEverySwitch)
{
    MockAppConfigForStreamBridges config;
    config.rtsp_enabled_ = true;
    config.rtsp_from_rtmp_ = true;
    config.rtc_from_rtmp_ = true;
    config.srt_to_rtmp_ = true;
    config.rtc_to_rtmp_ = true;

    SrsBridgeSwitches rtmp;
    rtmp.initialize(&config, SrsStreamProtocolRtmp, "__defaultVhost__");
    EXPECT_TRUE(rtmp.rtmp_to_rtc_);
#ifdef SRS_RTSP
    EXPECT_TRUE(rtmp.rtmp_to_rtsp_);
#else
    EXPECT_FALSE(rtmp.rtmp_to_rtsp_);
#endif
    EXPECT_FALSE(rtmp.srt_to_rtmp_);
    EXPECT_FALSE(rtmp.srt_to_rtc_);
    EXPECT_FALSE(rtmp.rtc_to_rtmp_);

    SrsBridgeSwitches srt;
    srt.initialize(&config, SrsStreamProtocolSrt, "__defaultVhost__");
    EXPECT_FALSE(srt.rtmp_to_rtc_);
    EXPECT_FALSE(srt.rtmp_to_rtsp_);
    EXPECT_TRUE(srt.srt_to_rtmp_);
    EXPECT_TRUE(srt.srt_to_rtc_);
    EXPECT_FALSE(srt.rtc_to_rtmp_);

    SrsBridgeSwitches rtc;
    rtc.initialize(&config, SrsStreamProtocolRtc, "__defaultVhost__");
    EXPECT_FALSE(rtc.rtmp_to_rtc_);
    EXPECT_FALSE(rtc.rtmp_to_rtsp_);
    EXPECT_FALSE(rtc.srt_to_rtmp_);
    EXPECT_FALSE(rtc.srt_to_rtc_);
    EXPECT_TRUE(rtc.rtc_to_rtmp_);
}

// With every conversion off, a publisher feeds nothing.
VOID TEST(StreamBridgesTest, TableWithSwitchesOff)
{
    MockAppConfigForStreamBridges config;
    config.rtsp_enabled_ = true;

    SrsBridgeSwitches rtmp;
    rtmp.initialize(&config, SrsStreamProtocolRtmp, "__defaultVhost__");
    EXPECT_FALSE(rtmp.rtmp_to_rtc_);
    EXPECT_FALSE(rtmp.rtmp_to_rtsp_);

    SrsBridgeSwitches srt;
    srt.initialize(&config, SrsStreamProtocolSrt, "__defaultVhost__");
    EXPECT_FALSE(srt.srt_to_rtmp_);
    EXPECT_FALSE(srt.srt_to_rtc_);

    SrsBridgeSwitches rtc;
    rtc.initialize(&config, SrsStreamProtocolRtc, "__defaultVhost__");
    EXPECT_FALSE(rtc.rtc_to_rtmp_);
}

// With the WebRTC server off, rtmp_to_rtc feeds no WebRTC, from RTMP or from SRT.
VOID TEST(StreamBridgesTest, TableWithServersOff)
{
    MockAppConfigForStreamBridges config;
    config.rtc_server_enabled_ = false;
    config.rtc_from_rtmp_ = true;
    config.srt_to_rtmp_ = true;

    SrsBridgeSwitches rtmp;
    rtmp.initialize(&config, SrsStreamProtocolRtmp, "__defaultVhost__");
    EXPECT_FALSE(rtmp.rtmp_to_rtc_);

    SrsBridgeSwitches srt;
    srt.initialize(&config, SrsStreamProtocolSrt, "__defaultVhost__");
    EXPECT_TRUE(srt.srt_to_rtmp_);
    EXPECT_FALSE(srt.srt_to_rtc_);
}

// The RTMP source installs its own bridges when an RTMP publisher starts, with no connection to set them up: with
// rtmp_to_rtc and rtsp_from_rtmp, it feeds the WebRTC and RTSP sources.
VOID TEST(StreamBridgesTest, RtmpSourceInstallsBridgesOnPublish)
{
    srs_error_t err;

    StreamBridgesUtestStream s;
    s.config_.rtc_from_rtmp_ = true;
    s.config_.rtsp_enabled_ = true;
    s.config_.rtsp_from_rtmp_ = true;

    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsRtmpSource> source;
    HELPER_EXPECT_SUCCESS(s.rtmp_.fetch_or_create(&req, source));

    HELPER_EXPECT_SUCCESS(source->on_publish());
    EXPECT_TRUE(s.rtmp_publishing());
#ifdef SRS_FFMPEG_FIT
    EXPECT_TRUE(s.rtc_publishing());
#endif
#ifdef SRS_RTSP
    EXPECT_TRUE(s.rtsp_publishing());
#endif

    source->on_unpublish();
    EXPECT_FALSE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
    EXPECT_FALSE(s.rtsp_publishing());
}

// When an SRT or WHIP publisher feeds the RTMP source, the RTMP source feeds no WebRTC or RTSP source: SRT feeds
// WebRTC itself, and no bridge loops back to WebRTC.
VOID TEST(StreamBridgesTest, RtmpSourceFedByBridgeInstallsNoBridge)
{
    srs_error_t err;

    StreamBridgesUtestStream s;
    s.config_.rtc_from_rtmp_ = true;
    s.config_.rtsp_enabled_ = true;
    s.config_.rtsp_from_rtmp_ = true;

    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsRtmpSource> source;
    HELPER_EXPECT_SUCCESS(s.rtmp_.fetch_or_create(&req, source));

    HELPER_EXPECT_SUCCESS(source->on_publish_by(SrsStreamProtocolSrt));
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
    EXPECT_FALSE(s.rtsp_publishing());
    source->on_unpublish();

    HELPER_EXPECT_SUCCESS(source->on_publish_by(SrsStreamProtocolRtc));
    EXPECT_TRUE(s.rtmp_publishing());
    EXPECT_FALSE(s.rtc_publishing());
    EXPECT_FALSE(s.rtsp_publishing());
    source->on_unpublish();
    EXPECT_FALSE(s.rtmp_publishing());
}

// Whether a publisher is refused because another protocol publishes the stream.
static bool stream_bridges_utest_busy(srs_error_t err)
{
    int code = srs_error_code(err);
    srs_freep(err);
    return code == ERROR_SYSTEM_STREAM_BUSY;
}

// An RTMP publisher has the stream, so an SRT publisher is refused and publishes nothing, until the RTMP publisher stops.
VOID TEST(StreamBridgesTest, RtmpThenSrtIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestRtmpPublisher a;
    StreamBridgesUtestSrtPublisher b(&a);
    HELPER_EXPECT_SUCCESS(a.connect());
    HELPER_EXPECT_SUCCESS(b.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.rtmp_publishing());
    EXPECT_FALSE(a.srt_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.srt_publishing());
    b.unpublish();
    EXPECT_FALSE(a.srt_publishing());
}

// An RTMP publisher has the stream, so a WHIP publisher is refused and publishes nothing, until the RTMP publisher stops.
VOID TEST(StreamBridgesTest, RtmpThenWhipIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestRtmpPublisher a;
    StreamBridgesUtestWhipPublisher b(&a);
    HELPER_EXPECT_SUCCESS(a.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.rtmp_publishing());
    EXPECT_FALSE(a.rtc_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.rtc_publishing());
    b.unpublish();
    EXPECT_FALSE(a.rtc_publishing());
}

// An SRT publisher has the stream, so an RTMP publisher is refused and publishes nothing, until the SRT publisher stops.
VOID TEST(StreamBridgesTest, SrtThenRtmpIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher a;
    StreamBridgesUtestRtmpPublisher b(&a);
    HELPER_EXPECT_SUCCESS(a.connect());
    HELPER_EXPECT_SUCCESS(b.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.srt_publishing());
    EXPECT_FALSE(a.rtmp_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.rtmp_publishing());
    b.unpublish();
    EXPECT_FALSE(a.rtmp_publishing());
}

// An SRT publisher has the stream, so a WHIP publisher is refused and publishes nothing, until the SRT publisher stops.
VOID TEST(StreamBridgesTest, SrtThenWhipIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestSrtPublisher a;
    StreamBridgesUtestWhipPublisher b(&a);
    HELPER_EXPECT_SUCCESS(a.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.srt_publishing());
    EXPECT_FALSE(a.rtc_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.rtc_publishing());
    b.unpublish();
    EXPECT_FALSE(a.rtc_publishing());
}

// A WHIP publisher has the stream, so an RTMP publisher is refused and publishes nothing, until the WHIP publisher stops.
VOID TEST(StreamBridgesTest, WhipThenRtmpIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestWhipPublisher a;
    StreamBridgesUtestRtmpPublisher b(&a);
    HELPER_EXPECT_SUCCESS(b.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.rtc_publishing());
    EXPECT_FALSE(a.rtmp_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.rtmp_publishing());
    b.unpublish();
    EXPECT_FALSE(a.rtmp_publishing());
}

// A WHIP publisher has the stream, so an SRT publisher is refused and publishes nothing, until the WHIP publisher stops.
VOID TEST(StreamBridgesTest, WhipThenSrtIsBusy)
{
    srs_error_t err;

    StreamBridgesUtestWhipPublisher a;
    StreamBridgesUtestSrtPublisher b(&a);
    HELPER_EXPECT_SUCCESS(b.connect());

    HELPER_EXPECT_SUCCESS(a.publish());
    EXPECT_TRUE(stream_bridges_utest_busy(b.publish()));
    EXPECT_TRUE(a.rtc_publishing());
    EXPECT_FALSE(a.srt_publishing());

    a.unpublish();
    HELPER_EXPECT_SUCCESS(b.publish());
    EXPECT_TRUE(a.srt_publishing());
    b.unpublish();
    EXPECT_FALSE(a.srt_publishing());
}

// A WHIP publisher has the stream, so an SRT publisher that would feed RTMP and WebRTC is refused, and publishes
// neither the SRT source nor the RTMP source it would feed; an RTMP publisher with rtmp_to_rtc is refused the same.
VOID TEST(StreamBridgesTest, RefusedPublisherFeedsNothing)
{
    srs_error_t err;

    StreamBridgesUtestWhipPublisher a;
    a.config_.srt_to_rtmp_ = true;
    a.config_.rtc_from_rtmp_ = true;
    StreamBridgesUtestSrtPublisher srt(&a);
    StreamBridgesUtestRtmpPublisher rtmp(&a);
    HELPER_EXPECT_SUCCESS(srt.connect());
    HELPER_EXPECT_SUCCESS(rtmp.connect());

    HELPER_EXPECT_SUCCESS(a.publish());

    EXPECT_TRUE(stream_bridges_utest_busy(srt.publish()));
    EXPECT_FALSE(a.srt_publishing());
    EXPECT_FALSE(a.rtmp_publishing());

    EXPECT_TRUE(stream_bridges_utest_busy(rtmp.publish()));
    EXPECT_FALSE(a.rtmp_publishing());
    EXPECT_TRUE(a.rtc_publishing());

    a.unpublish();
    EXPECT_FALSE(a.rtc_publishing());
}
