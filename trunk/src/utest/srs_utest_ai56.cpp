//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai56.hpp>

#include <srs_app_forward.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_flv.hpp>
#include <srs_protocol_format.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_utest_ai14.hpp>
#include <srs_utest_ai32.hpp>
#include <srs_utest_ai53.hpp>
#include <srs_utest_manual_coworkers.hpp>

MockOriginHubForBridge::MockOriginHubForBridge()
{
    nb_publishes_ = 0;
    nb_unpublishes_ = 0;
    nb_metadata_ = 0;
    nb_audios_ = 0;
    nb_videos_ = 0;
    nb_video_shs_ = 0;
    format_ = NULL;
}

MockOriginHubForBridge::~MockOriginHubForBridge()
{
}

srs_error_t MockOriginHubForBridge::on_publish()
{
    nb_publishes_++;
    return srs_success;
}

void MockOriginHubForBridge::on_unpublish()
{
    nb_unpublishes_++;
}

srs_error_t MockOriginHubForBridge::on_meta_data(SrsMediaPacket *shared_metadata)
{
    nb_metadata_++;
    return srs_success;
}

srs_error_t MockOriginHubForBridge::on_audio(SrsMediaPacket *shared_audio, SrsRtmpFormat *format)
{
    nb_audios_++;
    format_ = format;
    return srs_success;
}

srs_error_t MockOriginHubForBridge::on_video(SrsMediaPacket *shared_video, SrsRtmpFormat *format, bool is_sequence_header)
{
    nb_videos_++;
    if (is_sequence_header) {
        nb_video_shs_++;
    }
    format_ = format;
    return srs_success;
}

MockAppFactoryForOriginHubs::MockAppFactoryForOriginHubs()
{
    next_ = NULL;
    nb_creates_ = 0;
}

MockAppFactoryForOriginHubs::~MockAppFactoryForOriginHubs()
{
    srs_freep(next_);
}

ISrsOriginHub *MockAppFactoryForOriginHubs::create_origin_hub()
{
    nb_creates_++;

    if (next_) {
        ISrsOriginHub *hub = next_;
        next_ = NULL;
        return hub;
    }

    MockOriginHubForBridge *hub = new MockOriginHubForBridge();
    hubs_.push_back(hub);
    return hub;
}

// The media of an encoder as FLV tags: H.264 and AAC.
static const uint8_t ohub_avc_sh[] = {
    0x17, 0x00, 0x00, 0x00, 0x00, 0x01, 0x64, 0x00, 0x20, 0xff, 0xe1, 0x00, 0x19, 0x67, 0x64, 0x00, 0x20, 0xac,
    0xd9, 0x40, 0xc0, 0x29, 0xb0, 0x11, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0x0f, 0x18,
    0x31, 0x96, 0x01, 0x00, 0x05, 0x68, 0xeb, 0xec, 0xb2, 0x2c};
static const uint8_t ohub_avc_idr[] = {0x17, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x65, 0x88, 0x84, 0x00, 0x10};
static const uint8_t ohub_aac_sh[] = {0xaf, 0x00, 0x12, 0x10};
static const uint8_t ohub_aac_frame[] = {0xaf, 0x01, 0x21, 0x00};
static const uint8_t ohub_script[] = {0x02, 0x00, 0x0a, 0x6f, 0x6e, 0x4d, 0x65, 0x74, 0x61, 0x44, 0x61, 0x74, 0x61};

static SrsRtmpCommonMessage *ohub_message(bool video, const uint8_t *data, int size, uint32_t timestamp)
{
    SrsRtmpCommonMessage *msg = new SrsRtmpCommonMessage();
    if (video) {
        msg->header_.initialize_video(size, timestamp, 1);
    } else {
        msg->header_.initialize_audio(size, timestamp, 1);
    }
    msg->create_payload(size);
    memcpy(msg->payload(), data, size);
    return msg;
}

static SrsMediaPacket *ohub_packet(SrsFrameType type, const uint8_t *data, int size)
{
    SrsMediaPacket *pkt = new SrsMediaPacket();
    pkt->timestamp_ = 0;
    pkt->message_type_ = type;
    char *payload = new char[size];
    memcpy(payload, data, size);
    pkt->wrap(payload, size);
    return pkt;
}

// An encoder sends its metadata, sequence headers and a frame of each track to the RTMP source.
static srs_error_t ohub_send_stream(SrsSharedPtr<SrsRtmpSource> &source)
{
    srs_error_t err = srs_success;

    SrsRtmpCommonMessage script;
    script.header_.initialize_amf0_script(0, 1);
    SrsOnMetaDataPacket metadata;
    if ((err = source->on_meta_data(&script, &metadata)) != srs_success) {
        return srs_error_wrap(err, "metadata");
    }

    SrsUniquePtr<SrsRtmpCommonMessage> vsh(ohub_message(true, ohub_avc_sh, sizeof(ohub_avc_sh), 0));
    if ((err = source->on_video(vsh.get())) != srs_success) {
        return srs_error_wrap(err, "video sh");
    }

    SrsUniquePtr<SrsRtmpCommonMessage> ash(ohub_message(false, ohub_aac_sh, sizeof(ohub_aac_sh), 0));
    if ((err = source->on_audio(ash.get())) != srs_success) {
        return srs_error_wrap(err, "audio sh");
    }

    SrsUniquePtr<SrsRtmpCommonMessage> idr(ohub_message(true, ohub_avc_idr, sizeof(ohub_avc_idr), 40));
    if ((err = source->on_video(idr.get())) != srs_success) {
        return srs_error_wrap(err, "video");
    }

    SrsUniquePtr<SrsRtmpCommonMessage> frame(ohub_message(false, ohub_aac_frame, sizeof(ohub_aac_frame), 40));
    if ((err = source->on_audio(frame.get())) != srs_success) {
        return srs_error_wrap(err, "audio");
    }

    return err;
}

// An RTMP publisher publishes the RTMP source, whose bridge publishes the hub of the stream and feeds it the metadata,
// sequence headers and frames, with the format the RTMP source parsed, and unpublishes it when the publisher leaves.
VOID TEST(OriginHubBridgeTest, RtmpPublisherFeedsHub)
{
    srs_error_t err;

    MockAppFactoryForOriginHubs factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    StreamBridgesUtestRtmpPublisher s;
    s.rtmp_.origin_hubs_ = &hubs;
    HELPER_EXPECT_SUCCESS(s.connect());
    HELPER_EXPECT_SUCCESS(s.publish());

    ASSERT_EQ(1, (int)factory.hubs_.size());
    MockOriginHubForBridge *hub = factory.hubs_.at(0);
    EXPECT_EQ(1, hub->nb_publishes_);

    HELPER_EXPECT_SUCCESS(ohub_send_stream(s.source_));
    EXPECT_EQ(1, hub->nb_metadata_);
    EXPECT_EQ(2, hub->nb_videos_);
    EXPECT_EQ(1, hub->nb_video_shs_);
    EXPECT_EQ(2, hub->nb_audios_);
    EXPECT_EQ(s.source_->format(), hub->format_);

    s.unpublish();
    EXPECT_EQ(1, hub->nb_unpublishes_);
}

// With srt_to_rtmp, an SRT publisher feeds the hub through the RTMP source.
VOID TEST(OriginHubBridgeTest, SrtPublisherFeedsHubThroughRtmpSource)
{
    srs_error_t err;

    MockAppFactoryForOriginHubs factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    StreamBridgesUtestSrtPublisher s;
    s.config_.srt_to_rtmp_ = true;
    s.rtmp_.origin_hubs_ = &hubs;
    HELPER_EXPECT_SUCCESS(s.connect());
    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtmp_publishing());

    ASSERT_EQ(1, (int)factory.hubs_.size());
    MockOriginHubForBridge *hub = factory.hubs_.at(0);
    EXPECT_EQ(1, hub->nb_publishes_);

    s.unpublish();
    EXPECT_EQ(1, hub->nb_unpublishes_);
}

// With rtc_to_rtmp, a WHIP publisher feeds the hub through the RTMP source.
VOID TEST(OriginHubBridgeTest, WhipPublisherFeedsHubThroughRtmpSource)
{
    srs_error_t err;

    MockAppFactoryForOriginHubs factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    StreamBridgesUtestWhipPublisher s;
    s.config_.rtc_to_rtmp_ = true;
    s.rtmp_.origin_hubs_ = &hubs;
    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_TRUE(s.rtmp_publishing());

    ASSERT_EQ(1, (int)factory.hubs_.size());
    MockOriginHubForBridge *hub = factory.hubs_.at(0);
    EXPECT_EQ(1, hub->nb_publishes_);

    s.unpublish();
    EXPECT_EQ(1, hub->nb_unpublishes_);
}

// The RTMP source makes no hub of its own: the hub manager makes the hub when a publisher publishes the stream.
VOID TEST(OriginHubBridgeTest, RtmpSourceMakesNoHub)
{
    srs_error_t err;

    MockAppFactoryForOriginHubs factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    StreamBridgesUtestRtmpPublisher s;
    s.rtmp_.app_factory_ = &factory;
    s.rtmp_.origin_hubs_ = &hubs;
    HELPER_EXPECT_SUCCESS(s.connect());
    EXPECT_EQ(0, factory.nb_creates_);

    HELPER_EXPECT_SUCCESS(s.publish());
    EXPECT_EQ(1, factory.nb_creates_);
    EXPECT_TRUE(hubs.fetch(s.conn_->info_->req_).get() != NULL);

    s.unpublish();
}

// A publisher that leaves and comes back, even after its RTMP source is gone, publishes the same hub again, so its
// HLS and DVR continue.
VOID TEST(OriginHubBridgeTest, RepublishReusesHub)
{
    srs_error_t err;

    MockAppFactoryForOriginHubs factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    if (true) {
        StreamBridgesUtestRtmpPublisher s;
        s.rtmp_.origin_hubs_ = &hubs;
        HELPER_EXPECT_SUCCESS(s.connect());
        HELPER_EXPECT_SUCCESS(s.publish());
        s.unpublish();
        HELPER_EXPECT_SUCCESS(s.publish());
        s.unpublish();
    }

    if (true) {
        StreamBridgesUtestRtmpPublisher s;
        s.rtmp_.origin_hubs_ = &hubs;
        HELPER_EXPECT_SUCCESS(s.connect());
        HELPER_EXPECT_SUCCESS(s.publish());
        s.unpublish();
    }

    ASSERT_EQ(1, (int)factory.hubs_.size());
    EXPECT_EQ(3, factory.hubs_.at(0)->nb_publishes_);
    EXPECT_EQ(3, factory.hubs_.at(0)->nb_unpublishes_);
}

// A real hub whose HLS keeps its files for a while after the publisher leaves, with mock outputs.
static SrsOriginHub *ohub_create_hub(ISrsClock *clock, srs_utime_t hls_cleanup_delay, MockDvrForOriginHub *&dvr)
{
    SrsOriginHub *hub = new SrsOriginHub();
    hub->clk_ = clock;

    MockHlsForOriginHub *hls = new MockHlsForOriginHub();
    hls->cleanup_delay_ = hls_cleanup_delay;
    srs_freep(hub->hls_);
    hub->hls_ = hls;
    srs_freep(hub->dash_);
    hub->dash_ = new MockDashForOriginHub();
    dvr = new MockDvrForOriginHub();
    srs_freep(hub->dvr_);
    hub->dvr_ = dvr;
    srs_freep(hub->encoder_);
    hub->encoder_ = new MockMediaEncoderForOriginHub();
    srs_freep(hub->ng_exec_);
    hub->ng_exec_ = new MockNgExecForOriginHub();

    hub->assemble();
    return hub;
}

// The RTMP source of a stream dies 3s after its publisher leaves, with no player, but the hub lives on until its
// cleanup delay, such as the hls_dispose of its HLS, and then the hub manager drops it. A publishing hub is never
// dropped.
VOID TEST(OriginHubBridgeTest, HubOutlivesRtmpSourceByCleanupDelay)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    MockAppFactoryForOriginHubs factory;
    MockDvrForOriginHub *dvr = NULL;
    SrsOriginHub *hub = ohub_create_hub(&clock, 30 * SRS_UTIME_SECONDS, dvr);
    factory.next_ = hub;

    SrsOriginHubManager hubs;
    hubs.app_factory_ = &factory;

    StreamBridgesUtestStream stream;
    stream.rtmp_.origin_hubs_ = &hubs;
    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsRtmpSource> source;
    HELPER_ASSERT_SUCCESS(stream.rtmp_.fetch_or_create(&req, source));
    source->clk_ = &clock;

    HELPER_EXPECT_SUCCESS(source->on_publish());
    ASSERT_TRUE(hubs.fetch(&req).get() == hub);

    clock.now_ += 3600 * SRS_UTIME_SECONDS;
    HELPER_EXPECT_SUCCESS(hubs.notify(0, 0, 0));
    EXPECT_TRUE(hubs.fetch(&req).get() == hub);

    source->on_unpublish();

    clock.now_ += 4 * SRS_UTIME_SECONDS;
    EXPECT_TRUE(source->stream_is_dead());
    HELPER_EXPECT_SUCCESS(hubs.notify(0, 0, 0));
    EXPECT_TRUE(hubs.fetch(&req).get() == hub);

    clock.now_ += 27 * SRS_UTIME_SECONDS;
    HELPER_EXPECT_SUCCESS(hubs.notify(0, 0, 0));
    EXPECT_TRUE(hubs.fetch(&req).get() == NULL);
}

// A forwarder or DVR that reload starts in the middle of a stream never sees the metadata and sequence headers in the
// stream, so the hub gives them from its own cache, with no RTMP source.
VOID TEST(OriginHubBridgeTest, ReloadStartedOutputsGetHubCache)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    MockDvrForOriginHub *dvr = NULL;
    SrsUniquePtr<SrsOriginHub> hub(ohub_create_hub(&clock, 0, dvr));
    MockAppStatistic stat;
    hub->stat_ = &stat;
    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    hub->req_ = req.copy();

    SrsRtmpFormat format;
    HELPER_ASSERT_SUCCESS(format.initialize());

    SrsUniquePtr<SrsMediaPacket> metadata(ohub_packet(SrsFrameTypeScript, ohub_script, sizeof(ohub_script)));
    HELPER_EXPECT_SUCCESS(hub->on_meta_data(metadata.get()));

    SrsUniquePtr<SrsMediaPacket> vsh(ohub_packet(SrsFrameTypeVideo, ohub_avc_sh, sizeof(ohub_avc_sh)));
    HELPER_EXPECT_SUCCESS(format.on_video(vsh.get()));
    HELPER_EXPECT_SUCCESS(hub->on_video(vsh.get(), &format, true));

    SrsUniquePtr<SrsMediaPacket> ash(ohub_packet(SrsFrameTypeAudio, ohub_aac_sh, sizeof(ohub_aac_sh)));
    HELPER_EXPECT_SUCCESS(format.on_audio(ash.get()));
    HELPER_EXPECT_SUCCESS(hub->on_audio(ash.get(), &format));

    SrsUniquePtr<SrsMediaPacket> idr(ohub_packet(SrsFrameTypeVideo, ohub_avc_idr, sizeof(ohub_avc_idr)));
    HELPER_EXPECT_SUCCESS(format.on_video(idr.get()));
    HELPER_EXPECT_SUCCESS(hub->on_video(idr.get(), &format, false));

    SrsUniquePtr<SrsForwarder> forwarder(new SrsForwarder(hub.get(), &req));
    HELPER_EXPECT_SUCCESS(hub->on_forwarder_start(forwarder.get()));
    ASSERT_TRUE(forwarder->metadata_ != NULL);
    ASSERT_TRUE(forwarder->sh_video_ != NULL);
    ASSERT_TRUE(forwarder->sh_audio_ != NULL);
    EXPECT_EQ((int)sizeof(ohub_avc_sh), forwarder->sh_video_->size());
    EXPECT_EQ((int)sizeof(ohub_aac_sh), forwarder->sh_audio_->size());

    dvr->on_meta_data_count_ = 0;
    dvr->on_video_count_ = 0;
    dvr->on_audio_count_ = 0;
    HELPER_EXPECT_SUCCESS(hub->on_dvr_request_sh());
    EXPECT_EQ(1, dvr->on_meta_data_count_);
    EXPECT_EQ(1, dvr->on_video_count_);
    EXPECT_EQ(1, dvr->on_audio_count_);
}
