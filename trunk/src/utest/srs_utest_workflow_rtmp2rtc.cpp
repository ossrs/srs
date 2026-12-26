/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2013-2026 Winlin
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <srs_utest_workflow_rtmp2rtc.hpp>

#include <string.h>

#include <set>

#include <srs_app_factory.hpp>
#include <srs_app_rtc_codec.hpp>
#include <srs_app_rtc_conn.hpp>
#include <srs_app_rtmp_conn.hpp>
#include <srs_kernel_rtc_rtp.hpp>
#include <srs_protocol_conn.hpp>
#include <srs_protocol_io.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_protocol_st.hpp>
#include <srs_utest_ai11.hpp>
#include <srs_utest_ai08.hpp>
#include <srs_utest_ai15.hpp>
#include <srs_utest_ai18.hpp>
#include <srs_utest_ai22.hpp>
#include <srs_utest_manual_mock.hpp>
#include <srs_utest_manual_service.hpp>
#include <srs_utest_workflow_rtc_playstream.hpp>


// Mock app factory for RTMP to RTC workflow testing
class MockAppFactoryForRtmp2Rtc : public SrsAppFactory
{
public:
    MockAudioTranscoder *last_created_audio_transcoder_;

public:
    MockAppFactoryForRtmp2Rtc()
    {
        last_created_audio_transcoder_ = NULL;
    }

    virtual ~MockAppFactoryForRtmp2Rtc()
    {
        // Don't delete last_created_audio_transcoder_ here,
        // it is managed by RTP builder
    }

#ifdef SRS_FFMPEG_FIT
    virtual ISrsAudioTranscoder *create_audio_transcoder()
    {
        // Create a new mock audio transcoder each time
        MockAudioTranscoder *transcoder = new MockAudioTranscoder();
        last_created_audio_transcoder_ = transcoder;
        return transcoder;
    }
#endif
};

// The RTMP source of the stream, which publishes as SrsRtmpSource does, so it sets up its bridge to WebRTC.
class MockRtmpSourceForRtmp2Rtc : public MockRtmpSource
{
public:
    MockRtmpSourceHandler handler_mock_;

public:
    MockRtmpSourceForRtmp2Rtc()
    {
        handler_ = &handler_mock_;
    }
    virtual ~MockRtmpSourceForRtmp2Rtc()
    {
        handler_ = NULL;
    }

public:
    virtual srs_error_t on_publish()
    {
        return SrsRtmpSource::on_publish();
    }
};

// This test is used to verify the basic workflow of the RTMP connection.
// It's finished with the help of AI, but each step is manually designed
// and verified. So this is not dominated by AI, but by humanbeing.
VOID TEST(BasicWorkflowRtmp2RtcTest, ManuallyVerifyTypicalScenario)
{
    srs_error_t err;

    // Mock all interface dependencies
    SrsUniquePtr<MockAppFactoryForRtmp2Rtc> mock_factory(new MockAppFactoryForRtmp2Rtc());
    SrsUniquePtr<MockAppConfig> mock_config(new MockAppConfig());
    SrsUniquePtr<MockConnectionManager> mock_manager(new MockConnectionManager());
    SrsUniquePtr<MockRtmpSourceManager> mock_sources(new MockRtmpSourceManager());
    SrsUniquePtr<MockStreamPublishTokenManager> mock_tokens(new MockStreamPublishTokenManager());
    SrsUniquePtr<MockAppStatistic> mock_stat(new MockAppStatistic());
    SrsUniquePtr<MockHttpHooks> mock_hooks(new MockHttpHooks());
    SrsUniquePtr<MockRtcSourceManager> mock_rtc_sources(new MockRtcSourceManager());
    SrsUniquePtr<MockSrtSourceManager> mock_srt_sources(new MockSrtSourceManager());
    MockRtmpServer *mock_rtmp_server = new MockRtmpServer();
    MockSecurity *mock_security = new MockSecurity();

    mock_config->default_vhost_ = new SrsConfDirective();
    mock_config->default_vhost_->name_ = "vhost";
    mock_config->default_vhost_->args_.push_back("__defaultVhost__");

    mock_config->mw_msgs_ = 0;  // Handle each RTMP message, no merging write.
    mock_config->mw_sleep_ = 0; // Handle each RTMP message, no merging write.

    mock_config->rtc_server_enabled_ = true;
    mock_config->rtc_enabled_ = true;
    mock_config->rtc_from_rtmp_ = true;

    MockRtmpSourceForRtmp2Rtc *source = new MockRtmpSourceForRtmp2Rtc();
    source->config_ = mock_config.get();
    source->app_factory_ = mock_factory.get();
    source->rtc_sources_ = mock_rtc_sources.get();
    mock_sources->mock_source_ = SrsSharedPtr<SrsRtmpSource>(source);

    mock_rtmp_server->set_request(SrsRtmpConnFMLEPublish, "192.168.1.100", "utest.ossrs.io", "utest", "livestream", "rtmp://127.0.0.1/utest", "rtmp", 1935, "127.0.0.1");

    // Create SrsRtmpConn - it takes ownership of transport
    ISrsRtmpTransport *transport = new MockRtmpTransport();
    SrsUniquePtr<SrsRtmpConn> conn(new SrsRtmpConn(transport, "192.168.1.100", 1935));

    conn->config_ = mock_config.get();
    conn->rtmp_sources_ = mock_sources.get();
    conn->stream_publish_tokens_ = mock_tokens.get();
    conn->stat_ = mock_stat.get();
    conn->hooks_ = mock_hooks.get();
    conn->rtc_sources_ = mock_rtc_sources.get();
    conn->srt_sources_ = mock_srt_sources.get();
    conn->assemble();

    srs_freep(conn->rtmp_);
    conn->rtmp_ = mock_rtmp_server;
    srs_freep(conn->security_);
    conn->security_ = mock_security;

    SrsExecutorCoroutine executor(mock_manager.get(), conn.get(), conn.get(), conn.get());
    executor.assemble();
    conn->setup_owner(&executor);

    // Start the RTMP connection.
    MockRtmpSource *mock_source = dynamic_cast<MockRtmpSource *>(mock_sources->mock_source_.get());
    SrsRtmpBridge *bridge = NULL;
    SrsRtcRtpBuilder *builder = NULL;
    if (true) {
        // Mock the client type to be a player
        HELPER_EXPECT_SUCCESS(executor.start());

        // Wait for coroutine to start.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Verify the req should be parsed.
        ISrsRequest *req = conn->info_->req_;
        EXPECT_STREQ("192.168.1.100", req->ip_.c_str());
        EXPECT_STREQ("rtmp://127.0.0.1/utest", req->tcUrl_.c_str());
        EXPECT_STREQ("rtmp", req->schema_.c_str());
        EXPECT_STREQ("__defaultVhost__", req->vhost_.c_str());
        EXPECT_STREQ("127.0.0.1", req->host_.c_str());
        EXPECT_EQ(1935, req->port_);
        EXPECT_STREQ("utest", req->app_.c_str());
        EXPECT_STREQ("livestream", req->stream_.c_str());
        EXPECT_EQ(0, req->duration_);
        EXPECT_TRUE(NULL == req->args_);
        EXPECT_STREQ("rtmp", req->protocol_.c_str());

        // Bridge must be created.
        bridge = dynamic_cast<SrsRtmpBridge *>(mock_source->rtmp_bridge_);
        EXPECT_TRUE(bridge != NULL);
        builder = bridge->rtp_builder_;
        EXPECT_TRUE(builder != NULL);

#ifdef SRS_FFMPEG_FIT
        // Verify that the mock factory created the audio transcoder
        EXPECT_TRUE(mock_factory->last_created_audio_transcoder_ != NULL);
#endif
    }

    // Send AAC sequence header first (required before raw data).
    MockRtcSource *mock_rtc_source = dynamic_cast<MockRtcSource *>(mock_rtc_sources->mock_source_.get());
    if (true) {
        // Create AAC sequence header message.
        // AAC audio format in RTMP/FLV:
        // Byte 0: (SoundFormat << 4) | (SoundRate << 2) | (SoundSize << 1) | SoundType
        //         SoundFormat=10 (AAC), SoundRate=3 (44kHz), SoundSize=1 (16-bit), SoundType=1 (stereo)
        //         = 0xAF
        // Byte 1: AACPacketType (0=sequence header, 1=raw data)
        // Remaining bytes: AudioSpecificConfig (ASC) data
        int payload_size = 4;
        SrsRtmpCommonMessage *msg = new SrsRtmpCommonMessage();
        msg->header_.initialize_audio(payload_size, 0, 1);
        msg->create_payload(payload_size);

        // Fill in AAC sequence header
        SrsBuffer stream(msg->payload(), payload_size);
        // Audio format byte: AAC(10), 44kHz(3), 16-bit(1), stereo(1) = 0xAF
        stream.write_1bytes(0xAF);
        // AAC packet type: 0 = AAC sequence header
        stream.write_1bytes(0x00);
        // AudioSpecificConfig (ASC) data: 0x12 0x10
        // This represents AAC-LC profile, 44.1kHz sample rate, 2 channels
        stream.write_1bytes(0x12);
        stream.write_1bytes(0x10);

        // Feed sequence header to rtmp server.
        mock_rtmp_server->recv_msgs_.push_back(msg);
        mock_rtmp_server->cond_->signal();

        // Wait for consumer to process the message.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Verify that the sequence header is sent to the RTC source.
        EXPECT_EQ(1, mock_source->on_audio_count_);
        EXPECT_EQ(0, mock_rtc_source->on_rtp_count_);
    }

    // Send AAC raw data frame.
    if (true) {
        // Create AAC raw data message.
        // Byte 0: Audio format byte (0xAF)
        // Byte 1: AACPacketType (1=raw data)
        // Remaining bytes: AAC raw frame data
        int payload_size = 10;
        SrsRtmpCommonMessage *msg = new SrsRtmpCommonMessage();
        msg->header_.initialize_audio(payload_size, 23, 1); // 23ms timestamp for second frame
        msg->create_payload(payload_size);

        // Fill in AAC raw data
        SrsBuffer stream(msg->payload(), payload_size);
        // Audio format byte: AAC(10), 44kHz(3), 16-bit(1), stereo(1) = 0xAF
        stream.write_1bytes(0xAF);
        // AAC packet type: 1 = AAC raw data
        stream.write_1bytes(0x01);
        // AAC raw frame data (8 bytes of dummy audio data)
        for (int i = 0; i < 8; i++) {
            stream.write_1bytes(0x00);
        }

        // Feed raw data to rtmp server.
        mock_rtmp_server->recv_msgs_.push_back(msg);
        mock_rtmp_server->cond_->signal();

        // Wait for consumer to process the message.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        // Verify that the raw data is sent to the client.
        EXPECT_EQ(2, mock_source->on_audio_count_);
        EXPECT_EQ(1, mock_rtc_source->on_rtp_count_);
    }

    // Simulate client quit event, the receive thread will get this error.
    if (true) {
        mock_rtmp_server->recv_err_ = srs_error_new(ERROR_SOCKET_READ, "mock client quit");
        mock_rtmp_server->cond_->signal();

        // Wait for coroutine to stop.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }
}

static const uint8_t rtmp2rtc_aac_sh[] = {0xaf, 0x00, 0x12, 0x10};
static const uint8_t rtmp2rtc_aac_frame[] = {0xaf, 0x01, 0x21, 0x00};
static const uint8_t rtmp2rtc_avc_sh[] = {
    0x17, 0x00, 0x00, 0x00, 0x00, 0x01, 0x64, 0x00, 0x20, 0xff, 0xe1, 0x00, 0x19, 0x67, 0x64, 0x00, 0x20, 0xac,
    0xd9, 0x40, 0xc0, 0x29, 0xb0, 0x11, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0x0f, 0x18,
    0x31, 0x96, 0x01, 0x00, 0x05, 0x68, 0xeb, 0xec, 0xb2, 0x2c};
static const uint8_t rtmp2rtc_avc_idr[] = {0x17, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x65, 0x88, 0x84, 0x00, 0x10};

// An RTMP encoder publishes a stream, stops and publishes it again, while one WebRTC player stays connected.
class Rtmp2RtcRepublishScenario
{
public:
    MockAppFactoryForRtmp2Rtc factory_;
    MockAppConfig config_;
    MockAppStatistic stat_;
    MockRtcSourceManager rtc_sources_;
    MockRtcAsyncCallRequest req_;
    MockRtcAsyncTaskExecutor exec_;
    MockExpire expire_;
    MockRtcPacketSenderStalled sender_;
    SrsContextId cid_;
    SrsSharedPtr<SrsRtmpSource> rtmp_;
    SrsUniquePtr<SrsRtcPlayStream> player_;
    uint32_t audio_ssrc_;
    uint32_t video_ssrc_;

public:
    Rtmp2RtcRepublishScenario(int window) : player_(new SrsRtcPlayStream(&exec_, &expire_, &sender_, cid_))
    {
        config_.mw_msgs_ = 0;
        config_.rtc_server_enabled_ = true;
        config_.rtc_enabled_ = true;
        config_.rtc_from_rtmp_ = true;
        config_.rtc_seq_jitter_window_ = window;

        MockRtmpSourceForRtmp2Rtc *source = new MockRtmpSourceForRtmp2Rtc();
        source->config_ = &config_;
        source->app_factory_ = &factory_;
        source->rtc_sources_ = &rtc_sources_;
        source->stat_ = &stat_;
        rtmp_ = SrsSharedPtr<SrsRtmpSource>(source);

        player_->config_ = &config_;
        player_->rtc_sources_ = &rtc_sources_;
        player_->stat_ = &stat_;

        audio_ssrc_ = video_ssrc_ = 0;
    }
    virtual ~Rtmp2RtcRepublishScenario()
    {
        player_->stop();
        rtmp_->on_unpublish();
    }

public:
    srs_error_t play()
    {
        srs_error_t err = srs_success;

        if ((err = rtmp_->initialize(rtmp_, &req_)) != srs_success) {
            return srs_error_wrap(err, "rtmp source");
        }

        SrsSharedPtr<SrsRtcSource> rtc;
        if ((err = rtc_sources_.fetch_or_create(&req_, rtc)) != srs_success) {
            return srs_error_wrap(err, "rtc source");
        }

        SrsRtcTrackDescription *audio = rtc->get_track_desc("audio", "opus").at(0);
        SrsRtcTrackDescription *video = rtc->get_track_desc("video", "H264").at(0);
        audio_ssrc_ = audio->ssrc_;
        video_ssrc_ = video->ssrc_;

        std::map<uint32_t, SrsRtcTrackDescription *> relations;
        relations[audio_ssrc_] = audio;
        relations[video_ssrc_] = video;
        if ((err = player_->initialize(&req_, relations)) != srs_success) {
            return srs_error_wrap(err, "player");
        }
        player_->set_all_tracks_status(true);

        if ((err = player_->start()) != srs_success) {
            return srs_error_wrap(err, "start");
        }

        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        return err;
    }
    srs_error_t publish(int nn_frames)
    {
        srs_error_t err = srs_success;

        if ((err = rtmp_->on_publish()) != srs_success) {
            return srs_error_wrap(err, "publish");
        }
        if ((err = send(true, 0, rtmp2rtc_aac_sh, sizeof(rtmp2rtc_aac_sh))) != srs_success) {
            return srs_error_wrap(err, "audio sh");
        }
        if ((err = send(false, 0, rtmp2rtc_avc_sh, sizeof(rtmp2rtc_avc_sh))) != srs_success) {
            return srs_error_wrap(err, "video sh");
        }

        return send_frames(0, nn_frames);
    }
    srs_error_t send_frames(int start, int nn_frames)
    {
        srs_error_t err = srs_success;

        for (int i = start; i < start + nn_frames; i++) {
            if ((err = send(true, i * 20, rtmp2rtc_aac_frame, sizeof(rtmp2rtc_aac_frame))) != srs_success) {
                return srs_error_wrap(err, "audio");
            }
            if ((err = send(false, i * 20, rtmp2rtc_avc_idr, sizeof(rtmp2rtc_avc_idr))) != srs_success) {
                return srs_error_wrap(err, "video");
            }
        }

        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        return err;
    }
    void unpublish()
    {
        rtmp_->on_unpublish();
    }
    // The packets the player got of a track, and how many of them repeat a sequence number or go back in time.
    void received(uint32_t ssrc, int &packets, int &repeated, int &backward)
    {
        std::set<uint16_t> seqs;
        uint32_t last = 0;

        packets = repeated = backward = 0;
        for (int i = 0; i < (int)sender_.sent_packets_.size(); i++) {
            std::string &p = sender_.sent_packets_.at(i);
            if (srs_rtp_fast_parse_ssrc((char *)p.data(), (int)p.size()) != ssrc) {
                continue;
            }

            SrsBuffer buf((char *)p.data() + 4, 4);
            uint32_t timestamp = buf.read_4bytes();
            if (packets > 0 && srs_rtp_ts_distance(last, timestamp) < 0) {
                backward++;
            }
            last = timestamp;

            packets++;
            if (!seqs.insert(srs_rtp_fast_parse_seq((char *)p.data(), (int)p.size())).second) {
                repeated++;
            }
        }
    }

private:
    srs_error_t send(bool audio, uint32_t timestamp, const uint8_t *data, int size)
    {
        SrsRtmpCommonMessage msg;
        if (audio) {
            msg.header_.initialize_audio(size, timestamp, 1);
        } else {
            msg.header_.initialize_video(size, timestamp, 1);
        }
        msg.create_payload(size);
        memcpy(msg.payload(), data, size);
        return audio ? rtmp_->on_audio(&msg) : rtmp_->on_video(&msg);
    }
};

// The bridge numbers each publish from 0. A WebRTC client drops a packet whose sequence number it already got, so the
// player must get new numbers for the second publish, however short the first one was.
static void rtmp2rtc_expect_republish(int window, int nn_first)
{
    srs_error_t err;

    Rtmp2RtcRepublishScenario s(window);
    HELPER_ASSERT_SUCCESS(s.play());

    HELPER_ASSERT_SUCCESS(s.publish(nn_first));
    s.unpublish();
    HELPER_ASSERT_SUCCESS(s.publish(50));

    uint32_t ssrcs[] = {s.audio_ssrc_, s.video_ssrc_};
    for (int i = 0; i < 2; i++) {
        int packets, repeated, backward;
        s.received(ssrcs[i], packets, repeated, backward);

        const char *track = i == 0 ? "audio" : "video";
        EXPECT_GE(packets, nn_first + 50) << track << ", window=" << window << ", first=" << nn_first;
        EXPECT_EQ(0, repeated) << track << " repeated, window=" << window << ", first=" << nn_first << ", packets=" << packets;
        EXPECT_EQ(0, backward) << track << " back in time, window=" << window << ", first=" << nn_first;
    }
}

VOID TEST(Rtmp2RtcRepublishTest, DefaultWindow_ShortFirstPublish)
{
    rtmp2rtc_expect_republish(128, 60);
}

VOID TEST(Rtmp2RtcRepublishTest, DefaultWindow_LongFirstPublish)
{
    rtmp2rtc_expect_republish(128, 400);
}

VOID TEST(Rtmp2RtcRepublishTest, LargeWindow_FirstPublishInWindow)
{
    rtmp2rtc_expect_republish(1000, 400);
}

static void rtmp2rtc_expect_new_numbers(Rtmp2RtcRepublishScenario &s, int nn_min)
{
    uint32_t ssrcs[] = {s.audio_ssrc_, s.video_ssrc_};
    for (int i = 0; i < 2; i++) {
        int packets, repeated, backward;
        s.received(ssrcs[i], packets, repeated, backward);

        const char *track = i == 0 ? "audio" : "video";
        EXPECT_GE(packets, nn_min) << track;
        EXPECT_EQ(0, repeated) << track << " repeated, packets=" << packets;
        EXPECT_EQ(0, backward) << track << " back in time";
    }
}

VOID TEST(Rtmp2RtcRepublishTest, MergedWrite_PacketsLeftInQueue)
{
    srs_error_t err;

    Rtmp2RtcRepublishScenario s(128);
    s.config_.mw_msgs_ = 8;
    HELPER_ASSERT_SUCCESS(s.play());

    HELPER_ASSERT_SUCCESS(s.publish(60));
    HELPER_ASSERT_SUCCESS(s.send_frames(60, 2));
    s.unpublish();
    HELPER_ASSERT_SUCCESS(s.publish(50));

    rtmp2rtc_expect_new_numbers(s, 110);
}

VOID TEST(Rtmp2RtcRepublishTest, StalledPlayer_PacketsLeftInQueue)
{
    srs_error_t err;

    Rtmp2RtcRepublishScenario s(128);
    HELPER_ASSERT_SUCCESS(s.play());

    HELPER_ASSERT_SUCCESS(s.publish(60));
    s.sender_.stalled_ = true;
    HELPER_ASSERT_SUCCESS(s.send_frames(60, 2));
    s.unpublish();
    HELPER_ASSERT_SUCCESS(s.publish(50));

    s.sender_.stalled_ = false;
    srs_usleep(5 * SRS_UTIME_MILLISECONDS);
    rtmp2rtc_expect_new_numbers(s, 110);
}
