//
// Copyright (c) 2013-2025 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_workflow_rtc_playstream.hpp>

#include <srs_app_rtc_conn.hpp>
#include <srs_app_rtc_source.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_rtc_rtp.hpp>
#include <srs_utest_ai11.hpp>
#include <srs_utest_manual_app.hpp>
#include <srs_utest_manual_mock.hpp>

MockRtcPacketSenderWithPackets::MockRtcPacketSenderWithPackets()
{
}

MockRtcPacketSenderWithPackets::~MockRtcPacketSenderWithPackets()
{
}

srs_error_t MockRtcPacketSenderWithPackets::do_send_packet(SrsRtpPacket *pkt)
{
    srs_error_t err = srs_success;

    char buf[kRtpPacketSize];
    SrsBuffer stream(buf, sizeof(buf));
    if ((err = pkt->encode(&stream)) != srs_success) {
        return srs_error_wrap(err, "encode");
    }
    sent_packets_.push_back(std::string(buf, stream.pos()));

    return MockRtcPacketSender::do_send_packet(pkt);
}

MockRtcPacketSenderStalled::MockRtcPacketSenderStalled()
{
    stalled_ = false;
}

MockRtcPacketSenderStalled::~MockRtcPacketSenderStalled()
{
}

srs_error_t MockRtcPacketSenderStalled::do_send_packet(SrsRtpPacket *pkt)
{
    srs_error_t err = MockRtcPacketSenderWithPackets::do_send_packet(pkt);

    while (stalled_) {
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }

    return err;
}

// This test is used to verify the basic workflow of the RTC play stream.
// It's finished with the help of AI, but each step is manually designed
// and verified. So this is not dominated by AI, but by humanbeing.
VOID TEST(BasicWorkflowRtcPlayStreamTest, ManuallyVerify)
{
    srs_error_t err;

    // Create mock objects for dependencies
    MockAppConfig mock_config;
    MockRtcSourceManager mock_rtc_sources;
    MockAppStatistic mock_stat;
    MockRtcAsyncCallRequest mock_request("test.vhost", "live", "stream1");
    MockRtcAsyncTaskExecutor mock_exec;
    MockExpire mock_expire;
    MockRtcPacketSender mock_sender;
    MockRtcTrackDescriptionFactory track_factory;
    SrsContextId cid;
    cid.set_value("test-play-stream-start-cid");

    // Create RTC play stream - uses real app_factory_ and real pli_worker_
    SrsUniquePtr<SrsRtcPlayStream> play_stream(new SrsRtcPlayStream(&mock_exec, &mock_expire, &mock_sender, cid));

    // Mock the play stream object.
    if (true) {
        // Inject mock dependencies
        play_stream->config_ = &mock_config;
        play_stream->rtc_sources_ = &mock_rtc_sources;
        play_stream->stat_ = &mock_stat;

        // Set mw_msgs to 0 to make the consumer block until we push a packet
        mock_config.mw_msgs_ = 0;
    }

    // Create track descriptions using factory
    if (true) {
        std::map<uint32_t, SrsRtcTrackDescription *> sub_relations = track_factory.create_audio_video_tracks();

        // Initialize the play stream (it will take ownership of track descriptions)
        HELPER_EXPECT_SUCCESS(play_stream->initialize(&mock_request, sub_relations));

        // Check the tracks, should be two video tracks.
        EXPECT_EQ(play_stream->video_tracks_.size(), 2);
        // Check the tracks, should be a audio track.
        EXPECT_EQ(play_stream->audio_tracks_.size(), 1);

        // Test: First call to start() should succeed
        HELPER_EXPECT_SUCCESS(play_stream->start());

        // Verify is_started_ flag is set
        EXPECT_TRUE(play_stream->is_started_);

        // Wait for coroutine to start and create consumer. Normally it should be ready
        // and stopped at wait for RTP packets from consumer.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }

    // Push a video packet to the source to feed the consumer.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeVideo;
        test_pkt->header_.set_sequence(1000);
        test_pkt->header_.set_timestamp(5000);
        test_pkt->header_.set_ssrc(track_factory.video_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));
    }

    // Verify the video packet is sent out
    if (true) {
        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 1);
        // The packet should create a cached track for this ssrc.
        EXPECT_EQ(play_stream->cache_ssrc0_, track_factory.video_ssrc_);
        EXPECT_TRUE(play_stream->cache_track0_ != NULL);
        // The packet should be in the nack ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track0_->rtp_queue_->at(1000);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.video_ssrc_);
    }

    // Push a audio packet to the source to feed the consumer.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeAudio;
        test_pkt->header_.set_sequence(1000);
        test_pkt->header_.set_timestamp(5000);
        test_pkt->header_.set_ssrc(track_factory.audio_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));
    }

    // Verify the audio packet is sent out
    if (true) {
        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 2);
        // The packet should create a cached track for this ssrc.
        EXPECT_EQ(play_stream->cache_ssrc1_, track_factory.audio_ssrc_);
        EXPECT_TRUE(play_stream->cache_track1_ != NULL);
        // The packet should be in the nack ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track1_->rtp_queue_->at(1000);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.audio_ssrc_);
    }

    // Push a screen share packet to the source to feed the consumer.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeVideo;
        test_pkt->header_.set_sequence(1000);
        test_pkt->header_.set_timestamp(5000);
        test_pkt->header_.set_ssrc(track_factory.screen_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));
    }

    // Verify the screen share packet is sent out
    if (true) {
        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 3);
        // The packet should create a cached track for this ssrc.
        EXPECT_EQ(play_stream->cache_ssrc2_, track_factory.screen_ssrc_);
        EXPECT_TRUE(play_stream->cache_track2_ != NULL);
        // The packet should be in the nack ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track2_->rtp_queue_->at(1000);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.screen_ssrc_);
    }

    // Receive a video packet again, to verify the hit cache track.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeVideo;
        test_pkt->header_.set_sequence(1001);
        test_pkt->header_.set_timestamp(5001);
        test_pkt->header_.set_ssrc(track_factory.video_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));

        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 4);
        // Check NACK ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track0_->rtp_queue_->at(1001);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.video_ssrc_);
    }

    // Receive a audio packet again, to verify the hit cache track.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeAudio;
        test_pkt->header_.set_sequence(1001);
        test_pkt->header_.set_timestamp(5001);
        test_pkt->header_.set_ssrc(track_factory.audio_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));

        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 5);
        // Check NACK ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track1_->rtp_queue_->at(1001);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.audio_ssrc_);
    }

    // Receive a screen share packet again, to verify the hit cache track.
    if (true) {
        SrsUniquePtr<SrsRtpPacket> test_pkt(new SrsRtpPacket());
        test_pkt->frame_type_ = SrsFrameTypeVideo;
        test_pkt->header_.set_sequence(1001);
        test_pkt->header_.set_timestamp(5001);
        test_pkt->header_.set_ssrc(track_factory.screen_ssrc_);

        // Push packet to source - this will feed all consumers including the play stream's consumer
        HELPER_EXPECT_SUCCESS(play_stream->source_->on_rtp(test_pkt.get()));

        // Wait for coroutine to process the packet
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Check sender should have received the packet
        EXPECT_EQ(mock_sender.send_packet_count_, 6);
        // Check NACK ring buffer.
        SrsRtpPacket *pkt = play_stream->cache_track2_->rtp_queue_->at(1001);
        EXPECT_TRUE(pkt != NULL);
        EXPECT_EQ(pkt->header_.get_ssrc(), track_factory.screen_ssrc_);
    }

    // Stop the play stream
    play_stream->stop();
}

class RtcRepublishScenario
{
public:
    MockAppConfig config_;
    MockRtcSourceManager rtc_sources_;
    MockAppStatistic stat_;
    MockRtcAsyncCallRequest request_;
    MockRtcAsyncTaskExecutor exec_;
    MockExpire expire_;
    MockRtcPacketSenderWithPackets sender_;
    MockRtcTrackDescriptionFactory track_factory_;
    SrsContextId cid_;
    SrsUniquePtr<SrsRtcPlayStream> play_stream_;

public:
    RtcRepublishScenario() : request_("test.vhost", "live", "stream1"), play_stream_(new SrsRtcPlayStream(&exec_, &expire_, &sender_, cid_))
    {
        config_.mw_msgs_ = 0;

        play_stream_->config_ = &config_;
        play_stream_->rtc_sources_ = &rtc_sources_;
        play_stream_->stat_ = &stat_;
    }
    virtual ~RtcRepublishScenario()
    {
        play_stream_->stop();
    }

public:
    srs_error_t start()
    {
        srs_error_t err = srs_success;

        std::map<uint32_t, SrsRtcTrackDescription *> sub_relations = track_factory_.create_audio_video_tracks();
        if ((err = play_stream_->initialize(&request_, sub_relations)) != srs_success) {
            return srs_error_wrap(err, "initialize");
        }
        if ((err = play_stream_->start()) != srs_success) {
            return srs_error_wrap(err, "start");
        }

        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        return err;
    }
    srs_error_t push_video(uint16_t seq)
    {
        srs_error_t err = srs_success;

        SrsUniquePtr<SrsRtpPacket> pkt(new SrsRtpPacket());
        pkt->frame_type_ = SrsFrameTypeVideo;
        pkt->header_.set_sequence(seq);
        pkt->header_.set_timestamp(5000);
        pkt->header_.set_ssrc(track_factory_.video_ssrc_);
        pkt->header_.set_payload_type(track_factory_.video_pt_);

        if ((err = play_stream_->source_->on_rtp(pkt.get())) != srs_success) {
            return srs_error_wrap(err, "on rtp");
        }

        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        return err;
    }
    uint16_t sent_seq(int index)
    {
        std::string &pkt = sender_.sent_packets_.at(index);
        return srs_rtp_fast_parse_seq((char *)pkt.data(), (int)pkt.size());
    }
};

VOID TEST(BasicWorkflowRtcPlayStreamTest, RepublishAfterLateRetransmit)
{
    srs_error_t err;

    RtcRepublishScenario s;
    HELPER_ASSERT_SUCCESS(s.start());
    HELPER_ASSERT_SUCCESS(s.play_stream_->source_->on_publish());

    for (int seq = 5000; seq <= 5100; seq++) {
        if (seq != 5050) {
            HELPER_ASSERT_SUCCESS(s.push_video(seq));
        }
    }
    HELPER_ASSERT_SUCCESS(s.push_video(5050));

    s.play_stream_->source_->on_unpublish();
    HELPER_ASSERT_SUCCESS(s.play_stream_->source_->on_publish());
    HELPER_ASSERT_SUCCESS(s.push_video(5010));
    HELPER_ASSERT_SUCCESS(s.push_video(5011));

    ASSERT_EQ(103, (int)s.sender_.sent_packets_.size());

    uint16_t highest = s.sent_seq(99);
    EXPECT_EQ((uint16_t)(highest + 1), s.sent_seq(101));
    EXPECT_EQ((uint16_t)(highest + 2), s.sent_seq(102));
}

class CountedVideoPayload : public SrsVideoPayload
{
public:
    static int alive_;

public:
    CountedVideoPayload(uint8_t pt) : SrsVideoPayload(pt, "H264", 90000)
    {
        alive_++;
    }
    virtual ~CountedVideoPayload()
    {
        alive_--;
    }
};

int CountedVideoPayload::alive_ = 0;

static srs_error_t push_video_of(SrsRtcSource *source, uint32_t ssrc, uint16_t seq)
{
    srs_error_t err = srs_success;

    SrsUniquePtr<SrsRtpPacket> pkt(new SrsRtpPacket());
    pkt->frame_type_ = SrsFrameTypeVideo;
    pkt->header_.set_sequence(seq);
    pkt->header_.set_timestamp(5000);
    pkt->header_.set_ssrc(ssrc);

    if ((err = source->on_rtp(pkt.get())) != srs_success) {
        return srs_error_wrap(err, "on rtp");
    }

    srs_usleep(2 * SRS_UTIME_MILLISECONDS);
    return err;
}

VOID TEST(BasicWorkflowRtcPlayStreamTest, RepublishWithFewerVideoTracks)
{
    srs_error_t err;

    if (true) {
        MockAppConfig config;
        config.mw_msgs_ = 0;
        MockRtcSourceManager rtc_sources;
        MockAppStatistic stat;
        MockRtcAsyncCallRequest request("test.vhost", "live", "stream1");
        MockRtcAsyncTaskExecutor exec;
        MockExpire expire;
        MockRtcPacketSenderStalled sender;
        MockRtcTrackDescriptionFactory tracks;
        SrsContextId cid;

        SrsUniquePtr<SrsRtcPlayStream> player(new SrsRtcPlayStream(&exec, &expire, &sender, cid));
        player->config_ = &config;
        player->rtc_sources_ = &rtc_sources;
        player->stat_ = &stat;

        std::map<uint32_t, SrsRtcTrackDescription *> relations = tracks.create_audio_video_tracks();
        err = player->initialize(&request, relations);
        for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = relations.begin(); it != relations.end(); ++it) {
            SrsRtcTrackDescription *desc = it->second;
            srs_freep(desc);
        }
        HELPER_ASSERT_SUCCESS(err);

        for (std::map<uint32_t, SrsRtcVideoSendTrack *>::iterator it = player->video_tracks_.begin(); it != player->video_tracks_.end(); ++it) {
            SrsRtcVideoSendTrack *track = it->second;
            srs_freep(track->track_desc_->media_);
            track->track_desc_->media_ = new CountedVideoPayload(96);
        }
        ASSERT_EQ(2, CountedVideoPayload::alive_);

        HELPER_ASSERT_SUCCESS(player->start());
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        SrsRtcSource *source = player->source_.get();
        HELPER_ASSERT_SUCCESS(source->on_publish());
        sender.stalled_ = true;
        HELPER_ASSERT_SUCCESS(push_video_of(source, tracks.screen_ssrc_, 1000));
        ASSERT_EQ(1, (int)sender.sent_packets_.size());

        source->on_unpublish();
        const uint32_t ssrc = 200001;
        SrsUniquePtr<SrsRtcSourceDescription> desc(new SrsRtcSourceDescription());
        desc->video_track_descs_.push_back(tracks.create_video_track(ssrc, "video-track-2", "1"));
        source->set_stream_desc(desc.get());
        HELPER_ASSERT_SUCCESS(source->on_publish());

        sender.stalled_ = false;
        HELPER_ASSERT_SUCCESS(push_video_of(source, ssrc, 1000));
        ASSERT_EQ(2, (int)sender.sent_packets_.size());
        std::string &sent = sender.sent_packets_.at(1);
        EXPECT_EQ(tracks.video_ssrc_, srs_rtp_fast_parse_ssrc((char *)sent.data(), (int)sent.size()));

        source->on_unpublish();
    }

    EXPECT_EQ(0, CountedVideoPayload::alive_);
}
