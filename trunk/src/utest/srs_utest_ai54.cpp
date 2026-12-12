//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai54.hpp>

#include <srs_kernel_error.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_utest_ai32.hpp>
#include <srs_utest_manual_coworkers.hpp>

#include <string.h>

using namespace std;

MockAppConfigForHttpSource::MockAppConfigForHttpSource()
{
    http_remux_ = true;
    reduce_sequence_header_ = false;
}

MockAppConfigForHttpSource::~MockAppConfigForHttpSource()
{
}

bool MockAppConfigForHttpSource::get_vhost_http_remux_enabled(std::string vhost)
{
    return http_remux_;
}

bool MockAppConfigForHttpSource::get_reduce_sequence_header(std::string vhost)
{
    return reduce_sequence_header_;
}

MockHttpSourceHandler::MockHttpSourceHandler()
{
    nb_mounts_ = 0;
    nb_unmounts_ = 0;
}

MockHttpSourceHandler::~MockHttpSourceHandler()
{
}

srs_error_t MockHttpSourceHandler::http_mount(ISrsRequest *r)
{
    nb_mounts_++;
    return srs_success;
}

void MockHttpSourceHandler::http_unmount(ISrsRequest *r)
{
    nb_unmounts_++;
}

MockHttpSourceForRtmpBridge::MockHttpSourceForRtmpBridge()
{
    nb_publishes_ = 0;
    nb_unpublishes_ = 0;
    publish_error_ = srs_success;
    metadata_ = NULL;
    metadata_drop_ = false;
    audio_ = NULL;
    audio_sh_ = false;
    audio_drop_ = false;
    video_ = NULL;
    video_sh_ = false;
    video_drop_ = false;
    cache_ = true;
    gop_cache_max_frames_ = 0;
}

MockHttpSourceForRtmpBridge::~MockHttpSourceForRtmpBridge()
{
    srs_freep(publish_error_);
}

srs_error_t MockHttpSourceForRtmpBridge::on_publish()
{
    nb_publishes_++;
    return srs_error_copy(publish_error_);
}

void MockHttpSourceForRtmpBridge::on_unpublish()
{
    nb_unpublishes_++;
}

srs_error_t MockHttpSourceForRtmpBridge::on_meta_data(SrsMediaPacket *shared_metadata, bool drop_for_reduce)
{
    metadata_ = shared_metadata;
    metadata_drop_ = drop_for_reduce;
    return srs_success;
}

srs_error_t MockHttpSourceForRtmpBridge::on_audio(SrsMediaPacket *shared_audio, bool is_sequence_header, bool drop_for_reduce)
{
    audio_ = shared_audio;
    audio_sh_ = is_sequence_header;
    audio_drop_ = drop_for_reduce;
    return srs_success;
}

srs_error_t MockHttpSourceForRtmpBridge::on_video(SrsMediaPacket *shared_video, bool is_sequence_header, bool drop_for_reduce)
{
    video_ = shared_video;
    video_sh_ = is_sequence_header;
    video_drop_ = drop_for_reduce;
    return srs_success;
}

void MockHttpSourceForRtmpBridge::set_cache(bool enabled)
{
    cache_ = enabled;
}

void MockHttpSourceForRtmpBridge::set_gop_cache_max_frames(int v)
{
    gop_cache_max_frames_ = v;
}

// The media of an encoder as FLV tags: H.264 and AAC.
static const uint8_t hsource_avc_sh[] = {
    0x17, 0x00, 0x00, 0x00, 0x00, 0x01, 0x64, 0x00, 0x20, 0xff, 0xe1, 0x00, 0x19, 0x67, 0x64, 0x00, 0x20, 0xac,
    0xd9, 0x40, 0xc0, 0x29, 0xb0, 0x11, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0x0f, 0x18,
    0x31, 0x96, 0x01, 0x00, 0x05, 0x68, 0xeb, 0xec, 0xb2, 0x2c};
static const uint8_t hsource_avc_idr[] = {0x17, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x65, 0x88, 0x84, 0x00, 0x10};
static const uint8_t hsource_aac_sh[] = {0xaf, 0x00, 0x12, 0x10};
static const uint8_t hsource_aac_frame[] = {0xaf, 0x01, 0x21, 0x00};

// One stream, live/livestream, published to its RTMP source, which feeds the HTTP source of the stream that the HTTP
// players read.
class HttpSourceUtestStream
{
public:
    MockAppConfigForHttpSource config_;
    MockRtmpSourcesForStreamBridges rtmp_;
    MockRtcSourcesForStreamBridges rtc_;
    SrsHttpSourceManager http_;
    MockHttpSourceHandler handler_;
    MockSrsRequest req_;
    SrsSharedPtr<SrsRtmpSource> rtmp_source_;
    SrsSharedPtr<SrsHttpSource> http_source_;

public:
    HttpSourceUtestStream() : req_("__defaultVhost__", "live", "livestream")
    {
        rtmp_.config_ = &config_;
        rtmp_.rtc_sources_ = &rtc_;
    }
    virtual ~HttpSourceUtestStream()
    {
        if (rtmp_source_.get()) {
            rtmp_source_->on_unpublish();
        }
    }

public:
    srs_error_t initialize()
    {
        srs_error_t err = srs_success;

        if ((err = rtmp_.fetch_or_create(&req_, rtmp_source_)) != srs_success) {
            return srs_error_wrap(err, "rtmp source");
        }
        rtmp_source_->http_sources_ = &http_;

        if ((err = http_.fetch_or_create(&req_, http_source_)) != srs_success) {
            return srs_error_wrap(err, "http source");
        }
        http_source_->config_ = &config_;
        http_source_->handler_ = &handler_;

        return err;
    }
    // The encoder's message, as the RTMP connection passes it to the RTMP source: 'a' audio, 'v' video, 'm' metadata.
    srs_error_t send(char type, uint32_t timestamp, const uint8_t *data = NULL, int size = 0)
    {
        SrsRtmpCommonMessage msg;
        if (type == 'm') {
            SrsOnMetaDataPacket meta;
            meta.metadata_->set("width", SrsAmf0Any::number(768));
            msg.header_.initialize_amf0_script(0, 1);
            msg.header_.timestamp_ = timestamp;
            return rtmp_source_->on_meta_data(&msg, &meta);
        }

        if (type == 'a') {
            msg.header_.initialize_audio(size, timestamp, 1);
        } else {
            msg.header_.initialize_video(size, timestamp, 1);
        }
        msg.create_payload(size);
        memcpy(msg.payload(), data, size);
        return (type == 'a') ? rtmp_source_->on_audio(&msg) : rtmp_source_->on_video(&msg);
    }
    // The metadata, the sequence headers and one GOP of an encoder.
    srs_error_t send_gop()
    {
        srs_error_t err = srs_success;
        if ((err = send('m', 0)) != srs_success) {
            return err;
        }
        if ((err = send('a', 0, hsource_aac_sh, sizeof(hsource_aac_sh))) != srs_success) {
            return err;
        }
        if ((err = send('v', 0, hsource_avc_sh, sizeof(hsource_avc_sh))) != srs_success) {
            return err;
        }
        if ((err = send('v', 40, hsource_avc_idr, sizeof(hsource_avc_idr))) != srs_success) {
            return err;
        }
        return send('a', 46, hsource_aac_frame, sizeof(hsource_aac_frame));
    }
};

// The messages a player has in its queue, as a string of their types: 'm' metadata, 'a' audio, 'v' video, and 'A'
// or 'V' for a sequence header.
static string hsource_dump(ISrsMediaConsumer *consumer)
{
    SrsMessageArray msgs(32);
    int count = 0;
    srs_error_t err = consumer->dump_packets(&msgs, count);
    EXPECT_TRUE(err == srs_success) << srs_error_desc(err);
    srs_freep(err);

    string types;
    for (int i = 0; i < count; i++) {
        SrsMediaPacket *msg = msgs.msgs_[i];
        if (msg->is_audio()) {
            types += (msg->payload()[1] == 0x00) ? "A" : "a";
        } else if (msg->is_video()) {
            types += (msg->payload()[1] == 0x00) ? "V" : "v";
        } else {
            types += "m";
        }
    }
    msgs.free(count);
    return types;
}

// With http_remux on, the RTMP source feeds the HTTP source whoever publishes, since an HTTP player plays the RTMP
// stream: an HTTP stream is no conversion.
VOID TEST(HttpSourceTest, TableFeedsHttpWhereHttpRemuxIsOn)
{
    MockAppConfigForHttpSource config;
    SrsStreamProtocol protocols[] = {SrsStreamProtocolRtmp, SrsStreamProtocolSrt, SrsStreamProtocolRtc};

    for (int i = 0; i < 3; i++) {
        SrsBridgeSwitches switches;
        switches.initialize(&config, protocols[i], "__defaultVhost__");
        EXPECT_TRUE(switches.rtmp_to_http_) << "protocol " << i;
    }

    config.http_remux_ = false;
    for (int i = 0; i < 3; i++) {
        SrsBridgeSwitches switches;
        switches.initialize(&config, protocols[i], "__defaultVhost__");
        EXPECT_FALSE(switches.rtmp_to_http_) << "protocol " << i;
    }
}

// The HTTP stream is mounted while the RTMP source publishes, whether an RTMP encoder or a bridge from SRT or WebRTC
// feeds it, and unmounted when it stops.
VOID TEST(HttpSourceTest, HttpStreamMountedWhilePublishing)
{
    srs_error_t err;

    SrsStreamProtocol protocols[] = {SrsStreamProtocolRtmp, SrsStreamProtocolSrt, SrsStreamProtocolRtc};
    for (int i = 0; i < 3; i++) {
        HttpSourceUtestStream s;
        HELPER_EXPECT_SUCCESS(s.initialize());
        EXPECT_TRUE(s.http_source_->can_publish_);

        HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish_by(protocols[i]));
        EXPECT_EQ(1, s.handler_.nb_mounts_) << "protocol " << i;
        EXPECT_FALSE(s.http_source_->can_publish_) << "protocol " << i;

        s.rtmp_source_->on_unpublish();
        EXPECT_EQ(1, s.handler_.nb_unmounts_) << "protocol " << i;
        EXPECT_TRUE(s.http_source_->can_publish_) << "protocol " << i;
    }
}

// Without http_remux, the stream has no HTTP stream to mount.
VOID TEST(HttpSourceTest, NoHttpStreamWithoutHttpRemux)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    s.config_.http_remux_ = false;
    HELPER_EXPECT_SUCCESS(s.initialize());

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());
    EXPECT_EQ(0, s.handler_.nb_mounts_);
    EXPECT_TRUE(s.http_source_->can_publish_);

    HELPER_EXPECT_SUCCESS(s.send_gop());
    EXPECT_TRUE(s.http_source_->meta_->data() == NULL);
}

// An HTTP player that waits before the encoder gets the whole stream from the HTTP source, and a late player gets the
// metadata, the sequence headers and the GOP from its caches, as an RTMP player gets them from the RTMP source.
VOID TEST(HttpSourceTest, HttpPlayersGetTheStream)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());

    SrsHttpConsumer *early_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(early_raw));
    SrsUniquePtr<SrsHttpConsumer> early(early_raw);
    HELPER_EXPECT_SUCCESS(s.http_source_->consumer_dumps(early.get()));

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());
    HELPER_EXPECT_SUCCESS(s.send_gop());
    EXPECT_STREQ("mAVva", hsource_dump(early.get()).c_str());

    SrsHttpConsumer *late_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(late_raw));
    SrsUniquePtr<SrsHttpConsumer> late(late_raw);
    HELPER_EXPECT_SUCCESS(s.http_source_->consumer_dumps(late.get()));
    EXPECT_STREQ("mAVva", hsource_dump(late.get()).c_str());

    // The AAC and MP3 players have caches of their own, so they skip the GOP.
    SrsHttpConsumer *audio_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(audio_raw));
    SrsUniquePtr<SrsHttpConsumer> audio(audio_raw);
    HELPER_EXPECT_SUCCESS(s.http_source_->consumer_dumps(audio.get(), true, true, false));
    EXPECT_STREQ("mAV", hsource_dump(audio.get()).c_str());
}

// With reduce_sequence_header, a sequence header that repeats the last one reaches no HTTP player, as no RTMP player.
VOID TEST(HttpSourceTest, RepeatedSequenceHeaderDropped)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    s.config_.reduce_sequence_header_ = true;
    HELPER_EXPECT_SUCCESS(s.initialize());

    SrsHttpConsumer *consumer_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
    SrsUniquePtr<SrsHttpConsumer> consumer(consumer_raw);

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());
    HELPER_EXPECT_SUCCESS(s.send_gop());
    HELPER_EXPECT_SUCCESS(s.send('v', 80, hsource_avc_sh, sizeof(hsource_avc_sh)));
    HELPER_EXPECT_SUCCESS(s.send('v', 80, hsource_avc_idr, sizeof(hsource_avc_idr)));
    EXPECT_STREQ("mAVvav", hsource_dump(consumer.get()).c_str());
}

// The HTTP source caches a GOP as the RTMP source does: a WebRTC publisher turns the RTMP source's GOP cache off, to
// keep the streams in sync, so a late HTTP player gets only the sequence headers; a player that turns it on again
// turns it on for both.
VOID TEST(HttpSourceTest, GopCacheFollowsRtmpSource)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());

    s.rtmp_source_->set_cache(false);
    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish_by(SrsStreamProtocolRtc));
    HELPER_EXPECT_SUCCESS(s.send_gop());

    SrsHttpConsumer *late_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(late_raw));
    SrsUniquePtr<SrsHttpConsumer> late(late_raw);
    HELPER_EXPECT_SUCCESS(s.http_source_->consumer_dumps(late.get()));
    EXPECT_STREQ("mAV", hsource_dump(late.get()).c_str());

    s.rtmp_source_->set_cache(true);
    s.rtmp_source_->set_gop_cache_max_frames(100);
    EXPECT_TRUE(s.http_source_->gop_cache_->enabled());
    EXPECT_EQ(100, s.http_source_->gop_cache_->gop_cache_max_frames());
}

// When the encoder stops, the GOP is gone, and a player that comes after gets nothing old.
VOID TEST(HttpSourceTest, UnpublishClearsTheStream)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());
    HELPER_EXPECT_SUCCESS(s.send_gop());
    s.rtmp_source_->on_unpublish();

    SrsHttpConsumer *consumer_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
    SrsUniquePtr<SrsHttpConsumer> consumer(consumer_raw);
    HELPER_EXPECT_SUCCESS(s.http_source_->consumer_dumps(consumer.get()));
    EXPECT_STREQ("", hsource_dump(consumer.get()).c_str());
}

// An HTTP player plays the HTTP source only, and the RTMP source sees it through its bridge: the publisher is not idle
// while one plays, and the idle time runs from when the last one leaves.
VOID TEST(HttpSourceTest, HttpPlayerSeenThroughBridge)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());
    s.rtmp_source_->clk_ = &clock;

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());
    EXPECT_FALSE(s.rtmp_source_->has_players());

    SrsHttpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer));
    EXPECT_TRUE(s.rtmp_source_->has_players());

    clock.now_ = 200 * SRS_UTIME_SECONDS;
    EXPECT_FALSE(s.rtmp_source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    srs_freep(consumer);
    EXPECT_FALSE(s.rtmp_source_->has_players());
    EXPECT_FALSE(s.rtmp_source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));
    clock.now_ = 210 * SRS_UTIME_SECONDS + 1;
    EXPECT_TRUE(s.rtmp_source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));
}

// The fast cache of the HTTP audio streams is a consumer of the HTTP source but not a player, so it doesn't keep an
// idle publisher, while a player that joins does.
VOID TEST(HttpSourceTest, FastCacheNotSeenAsPlayer)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());
    s.rtmp_source_->clk_ = &clock;

    HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish());

    SrsHttpConsumer *cache_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(cache_raw, false));
    SrsUniquePtr<SrsHttpConsumer> cache(cache_raw);
    EXPECT_FALSE(cache->is_player());
    EXPECT_FALSE(s.http_source_->has_players());
    EXPECT_FALSE(s.rtmp_source_->has_players());

    clock.now_ = 110 * SRS_UTIME_SECONDS + 1;
    EXPECT_TRUE(s.rtmp_source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    SrsHttpConsumer *player = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(player));
    EXPECT_TRUE(player->is_player());
    EXPECT_TRUE(s.rtmp_source_->has_players());
    EXPECT_FALSE(s.rtmp_source_->publisher_is_idle_for(10 * SRS_UTIME_SECONDS));

    srs_freep(player);
    EXPECT_FALSE(s.rtmp_source_->has_players());
}

// The HTTP source of a stream nobody publishes or plays is freed after a while, as the sources of the other protocols.
VOID TEST(HttpSourceTest, IdleHttpSourceCleanedUp)
{
    srs_error_t err;

    HttpSourceUtestStream s;
    HELPER_EXPECT_SUCCESS(s.initialize());

    SrsHttpConsumer *consumer_raw = NULL;
    HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
    s.http_source_->stream_die_at_ = 0;
    HELPER_EXPECT_SUCCESS(s.http_.notify(0, 0, 0));
    EXPECT_TRUE(s.http_.fetch(&s.req_).get() != NULL);

    srs_freep(consumer_raw);
    s.http_source_->stream_die_at_ = 0;
    HELPER_EXPECT_SUCCESS(s.http_.notify(0, 0, 0));
    EXPECT_TRUE(s.http_.fetch(&s.req_).get() == NULL);
}

// An encoder publishes with reduce_sequence_header and sends its metadata again, a new AAC sequence header, and the
// same AVC sequence header again; a WebRTC publisher turns the GOP cache off. The HTTP source gets each message with
// the flags the RTMP source parsed, and the GOP cache settings.
VOID TEST(RtmpBridgeHttpTest, ForwardsEachCallWithFlags)
{
    srs_error_t err;

    MockHttpSourceForRtmpBridge *mock = new MockHttpSourceForRtmpBridge();
    SrsSharedPtr<SrsHttpSource> target(mock);

    SrsRtmpBridge bridge(NULL);
    bridge.enable_rtmp2http(target);
    EXPECT_TRUE(bridge.http_target_.get() == mock);

    HELPER_EXPECT_SUCCESS(bridge.on_publish());
    EXPECT_EQ(1, mock->nb_publishes_);

    SrsMediaPacket metadata, audio, video;
    HELPER_EXPECT_SUCCESS(bridge.on_meta_data(&metadata, true));
    EXPECT_TRUE(mock->metadata_ == &metadata);
    EXPECT_TRUE(mock->metadata_drop_);

    HELPER_EXPECT_SUCCESS(bridge.on_audio(&audio, NULL, true, false));
    EXPECT_TRUE(mock->audio_ == &audio);
    EXPECT_TRUE(mock->audio_sh_);
    EXPECT_FALSE(mock->audio_drop_);

    HELPER_EXPECT_SUCCESS(bridge.on_video(&video, NULL, true, true));
    EXPECT_TRUE(mock->video_ == &video);
    EXPECT_TRUE(mock->video_sh_);
    EXPECT_TRUE(mock->video_drop_);

    bridge.set_cache(false);
    EXPECT_FALSE(mock->cache_);
    bridge.set_gop_cache_max_frames(2500);
    EXPECT_EQ(2500, mock->gop_cache_max_frames_);
}

// When the HTTP stream cannot be mounted, the publish fails.
VOID TEST(RtmpBridgeHttpTest, PublishFailsWhenHttpSourceFails)
{
    srs_error_t err;

    MockHttpSourceForRtmpBridge *mock = new MockHttpSourceForRtmpBridge();
    mock->publish_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "mount");
    SrsSharedPtr<SrsHttpSource> target(mock);

    SrsRtmpBridge bridge(NULL);
    bridge.enable_rtmp2http(target);
    HELPER_EXPECT_FAILED(bridge.on_publish());
    EXPECT_EQ(1, mock->nb_publishes_);
}

// When the encoder stops, the HTTP source unpublishes and the bridge lets it go, so the source manager can free it
// once its players leave.
VOID TEST(RtmpBridgeHttpTest, UnpublishReleasesTarget)
{
    srs_error_t err;

    MockHttpSourceForRtmpBridge *mock = new MockHttpSourceForRtmpBridge();
    SrsSharedPtr<SrsHttpSource> target(mock);

    SrsRtmpBridge bridge(NULL);
    bridge.enable_rtmp2http(target);
    HELPER_EXPECT_SUCCESS(bridge.on_publish());
    EXPECT_TRUE(bridge.http_target_.get() == mock);

    bridge.on_unpublish();
    EXPECT_EQ(1, mock->nb_unpublishes_);
    EXPECT_TRUE(bridge.http_target_.get() == NULL);
}

// Whoever publishes, with http_remux on the RTMP source feeds its HTTP players through its bridge while
// it publishes; with http_remux off its bridge has no HTTP target, and an HTTP player gets nothing.
VOID TEST(HttpSourceTest, HttpPlayersFedThroughBridge)
{
    srs_error_t err;

    SrsStreamProtocol protocols[] = {SrsStreamProtocolRtmp, SrsStreamProtocolSrt, SrsStreamProtocolRtc};
    for (int i = 0; i < 3; i++) {
        HttpSourceUtestStream s;
        HELPER_EXPECT_SUCCESS(s.initialize());

        SrsHttpConsumer *consumer_raw = NULL;
        HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
        SrsUniquePtr<SrsHttpConsumer> consumer(consumer_raw);

        HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish_by(protocols[i]));
        EXPECT_TRUE(s.rtmp_source_->rtmp_bridge_ != NULL) << "protocol " << i;
        HELPER_EXPECT_SUCCESS(s.send_gop());
        EXPECT_STREQ("mAVva", hsource_dump(consumer.get()).c_str()) << "protocol " << i;

        s.rtmp_source_->on_unpublish();
        EXPECT_TRUE(s.rtmp_source_->rtmp_bridge_ == NULL) << "protocol " << i;
    }

    for (int i = 0; i < 3; i++) {
        HttpSourceUtestStream s;
        s.config_.http_remux_ = false;
        HELPER_EXPECT_SUCCESS(s.initialize());

        SrsHttpConsumer *consumer_raw = NULL;
        HELPER_EXPECT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
        SrsUniquePtr<SrsHttpConsumer> consumer(consumer_raw);

        HELPER_EXPECT_SUCCESS(s.rtmp_source_->on_publish_by(protocols[i]));
        SrsRtmpBridge *bridge = dynamic_cast<SrsRtmpBridge *>(s.rtmp_source_->rtmp_bridge_);
        ASSERT_TRUE(bridge != NULL) << "protocol " << i;
        EXPECT_TRUE(bridge->http_target_.get() == NULL) << "protocol " << i;
        HELPER_EXPECT_SUCCESS(s.send_gop());
        EXPECT_STREQ("", hsource_dump(consumer.get()).c_str()) << "protocol " << i;
    }
}
