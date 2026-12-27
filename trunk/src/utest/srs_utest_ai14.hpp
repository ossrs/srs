//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI14_HPP
#define SRS_UTEST_AI14_HPP

/*
#include <srs_utest_ai14.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_config.hpp>
#include <srs_app_dash.hpp>
#include <srs_app_dvr.hpp>
#include <srs_app_encoder.hpp>
#include <srs_app_factory.hpp>
#include <srs_app_forward.hpp>
#include <srs_app_hls.hpp>
#include <srs_app_ng_exec.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_app_statistic.hpp>
#include <srs_app_stream_token.hpp>
#include <srs_kernel_packet.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_utest_ai11.hpp>

#include <set>
#include <string>
#include <vector>
#include <srs_app_factory.hpp>

// Mock media packet for testing jitter correction
class MockMediaPacketForJitter : public SrsMediaPacket
{
public:
    MockMediaPacketForJitter(int64_t timestamp, bool is_av);
    virtual ~MockMediaPacketForJitter();
};

// Mock RTMP source for testing message queue dump_packets
class MockRtmpSourceForQueue : public SrsRtmpSource
{
public:
    int initialize_count_;
    // The error initialize returns a copy of, owned by the mock.
    srs_error_t initialize_error_;

public:
    MockRtmpSourceForQueue();
    virtual ~MockRtmpSourceForQueue();
    virtual void on_consumer_destroy(SrsRtmpConsumer *consumer);
    virtual srs_error_t initialize(SrsSharedPtr<SrsRtmpSource> wrapper, ISrsRequest *r);
    virtual void update_auth(ISrsRequest *r);
    virtual srs_error_t consumer_dumps(ISrsMediaConsumer *consumer, bool ds, bool dm, bool dg);
};

// Mock live consumer for testing message queue dump_packets
class MockRtmpConsumerForQueue : public SrsRtmpConsumer
{
public:
    int enqueue_count_;
    std::vector<int64_t> enqueued_timestamps_;

public:
    MockRtmpConsumerForQueue(MockRtmpSourceForQueue *source);
    virtual ~MockRtmpConsumerForQueue();
    virtual srs_error_t enqueue(SrsMediaPacket *shared_msg, bool atc, SrsRtmpJitterAlgorithm ag);
};

// Mock media packet for testing gop cache with H.264 video
class MockH264VideoPacket : public SrsMediaPacket
{
public:
    MockH264VideoPacket(bool is_keyframe);
    virtual ~MockH264VideoPacket();
};

// Mock media packet for testing gop cache with audio
class MockAudioPacket : public SrsMediaPacket
{
public:
    MockAudioPacket();
    virtual ~MockAudioPacket();
};

// Mock ISrsHls for testing SrsOriginHub::initialize
class MockHlsForOriginHub : public ISrsHls
{
public:
    int assemble_count_;
    int initialize_count_;
    srs_error_t initialize_error_;
    srs_utime_t cleanup_delay_;
    int on_audio_count_;
    int on_video_count_;

public:
    MockHlsForOriginHub();
    virtual ~MockHlsForOriginHub();
    virtual void assemble();
    virtual srs_error_t initialize(ISrsOriginHub *h, ISrsRequest *r);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsFormat *format);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsFormat *format);
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual void dispose();
    virtual srs_error_t cycle();
    virtual srs_utime_t cleanup_delay();
};

// Mock ISrsDash for testing SrsOriginHub::initialize
class MockDashForOriginHub : public ISrsDash
{
public:
    int initialize_count_;
    srs_error_t initialize_error_;
    srs_utime_t cleanup_delay_;
    int on_audio_count_;
    int on_video_count_;

public:
    MockDashForOriginHub();
    virtual ~MockDashForOriginHub();
    virtual srs_error_t initialize(ISrsOriginHub *h, ISrsRequest *r);
    virtual srs_error_t on_publish();
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsFormat *format);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsFormat *format);
    virtual void on_unpublish();
    virtual void dispose();
    virtual srs_error_t cycle();
    virtual srs_utime_t cleanup_delay();
};

// Mock ISrsDvr for testing SrsOriginHub::initialize
class MockDvrForOriginHub : public ISrsDvr
{
public:
    int assemble_count_;
    int initialize_count_;
    srs_error_t initialize_error_;
    int on_meta_data_count_;
    int on_audio_count_;
    int on_video_count_;

public:
    MockDvrForOriginHub();
    virtual void assemble();
    virtual ~MockDvrForOriginHub();
    virtual srs_error_t initialize(ISrsOriginHub *h, ISrsRequest *r);
    virtual srs_error_t on_publish(ISrsRequest *r);
    virtual void on_unpublish();
    virtual srs_error_t on_meta_data(SrsMediaPacket *metadata);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsFormat *format);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsFormat *format);
};

// Mock ISrsMediaEncoder for testing SrsOriginHub::assemble
class MockMediaEncoderForOriginHub : public ISrsMediaEncoder
{
public:
    int assemble_count_;

public:
    MockMediaEncoderForOriginHub();
    virtual ~MockMediaEncoderForOriginHub();
    virtual void assemble();
    virtual srs_error_t on_publish(ISrsRequest *req);
    virtual void on_unpublish();
    virtual srs_error_t cycle();
};

// Mock ISrsForwarder for testing SrsOriginHub::on_meta_data
class MockForwarderForOriginHub : public ISrsForwarder
{
public:
    int on_meta_data_count_;
    int on_audio_count_;
    int on_video_count_;

public:
    MockForwarderForOriginHub();
    virtual ~MockForwarderForOriginHub();
    virtual srs_error_t initialize(ISrsRequest *r, std::string ep);
    virtual void set_queue_size(srs_utime_t queue_size);
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_meta_data(SrsMediaPacket *shared_metadata);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video);
};

// Mock ISrsRtmpSource for testing SrsOriginHub::on_audio
class MockRtmpSourceForOriginHub : public ISrsRtmpSource
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    SrsRtmpFormat *format_;
    SrsMetaCache *meta_;

public:
    int on_source_id_changed_count_;
    int on_publish_count_;
    int on_unpublish_count_;
    int on_audio_count_;
    int on_video_count_;
    int on_aggregate_count_;
    int on_meta_data_count_;
    // Who published the source last.
    SrsStreamProtocol publisher_;
    // The errors the handlers return a copy of, owned by the mock.
    srs_error_t on_source_id_changed_error_;
    srs_error_t on_publish_error_;
    srs_error_t on_audio_error_;
    srs_error_t on_video_error_;
    srs_error_t on_aggregate_error_;
    srs_error_t on_meta_data_error_;

public:
    MockRtmpSourceForOriginHub();
    virtual ~MockRtmpSourceForOriginHub();
    virtual void on_consumer_destroy(SrsRtmpConsumer *consumer);
    virtual SrsContextId source_id();
    virtual SrsContextId pre_source_id();
    virtual SrsMetaCache *meta();
    virtual SrsRtmpFormat *format();
    virtual srs_error_t on_source_id_changed(SrsContextId id);
    virtual srs_error_t on_publish();
    virtual srs_error_t on_publish_by(SrsStreamProtocol publisher);
    virtual void on_unpublish();
    virtual srs_error_t on_audio(SrsRtmpCommonMessage *audio);
    virtual srs_error_t on_video(SrsRtmpCommonMessage *video);
    virtual srs_error_t on_aggregate(SrsRtmpCommonMessage *msg);
    virtual srs_error_t on_meta_data(SrsRtmpCommonMessage *msg, SrsOnMetaDataPacket *metadata);
};

// Mock ISrsStatistic for testing SrsOriginHub::on_video
class MockStatisticForOriginHub : public ISrsStatistic
{
public:
    int on_video_info_count_;
    int on_audio_info_count_;

public:
    MockStatisticForOriginHub();
    virtual ~MockStatisticForOriginHub();
    virtual void on_disconnect(std::string id, srs_error_t err);
    virtual srs_error_t on_client(std::string id, ISrsRequest *req, ISrsExpire *conn, SrsRtmpConnType type);
    virtual srs_error_t on_video_info(ISrsRequest *req, SrsVideoCodecId vcodec, int avc_profile, int avc_level, int width, int height);
    virtual srs_error_t on_audio_info(ISrsRequest *req, SrsAudioCodecId acodec, SrsAudioSampleRate asample_rate, SrsAudioChannels asound_type, SrsAacObjectType aac_object);
    virtual void on_stream_publish(ISrsRequest *req, std::string publisher_id);
    virtual void on_stream_close(ISrsRequest *req);
    virtual void kbps_add_delta(std::string id, ISrsKbpsDelta *delta);
    virtual void kbps_sample();
    virtual srs_error_t on_video_frames(ISrsRequest *req, int nb_frames);
    virtual srs_error_t on_audio_frames(ISrsRequest *req, int nb_frames);
    virtual std::string server_id();
    virtual std::string service_id();
    virtual std::string service_pid();
    virtual SrsStatisticVhost *find_vhost_by_id(std::string vid);
    virtual SrsStatisticStream *find_stream(std::string sid);
    virtual SrsStatisticStream *find_stream_by_url(std::string url);
    virtual SrsStatisticClient *find_client(std::string client_id);
    virtual srs_error_t dumps_vhosts(SrsJsonArray *arr);
    virtual srs_error_t dumps_streams(SrsJsonArray *arr, int start, int count);
    virtual srs_error_t dumps_clients(SrsJsonArray *arr, int start, int count);
    virtual srs_error_t dumps_forwards(SrsJsonArray *arr, std::string stream_id, int start, int count);
    virtual int count_forwards(std::string stream_id);
    virtual SrsStatisticForward *find_forward(std::string forward_id);
    virtual void on_forward_start(std::string id, ISrsRequest *req, std::string url);
    virtual void on_forward_state(std::string id, SrsForwardState state);
    virtual void on_forward_error(std::string id, std::string error);
    virtual void on_forward_send(std::string id, int64_t bytes);
    virtual void on_forward_stop(std::string id);
    virtual srs_error_t dumps_metrics(int64_t &send_bytes, int64_t &recv_bytes, int64_t &nstreams, int64_t &nclients, int64_t &total_nclients, int64_t &nerrs);
};

// Mock ISrsNgExec for testing SrsOriginHub::on_publish
class MockNgExecForOriginHub : public ISrsNgExec
{
public:
    int on_publish_count_;
    int assemble_count_;

public:
    MockNgExecForOriginHub();
    virtual ~MockNgExecForOriginHub();
    virtual void assemble();
    virtual srs_error_t on_publish(ISrsRequest *req);
    virtual void on_unpublish();
    virtual srs_error_t cycle();
};

// Mock config for testing SrsOriginHub::create_forwarders
// Mock HTTP hooks for testing SrsOriginHub::create_backend_forwarders
class MockHttpHooksForBackend : public MockHttpHooks
{
public:
    std::vector<std::string> backend_urls_;
    int on_forward_backend_count_;

public:
    MockHttpHooksForBackend();
    virtual ~MockHttpHooksForBackend();
    virtual srs_error_t on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls);
    void set_backend_urls(const std::vector<std::string> &urls);
};

// Mock ISrsHourGlass for testing SrsRtmpSourceManager::setup_ticks
class MockHourGlassForSourceManager : public ISrsHourGlass
{
public:
    int tick_event_;
    srs_utime_t tick_interval_;
    int tick_count_;
    int start_count_;
    srs_error_t tick_error_;
    srs_error_t start_error_;

public:
    MockHourGlassForSourceManager();
    virtual ~MockHourGlassForSourceManager();
    virtual srs_error_t start();
    virtual void stop();
    virtual srs_error_t tick(srs_utime_t interval);
    virtual srs_error_t tick(int event, srs_utime_t interval);
    virtual void untick(int event);
};

// Mock ISrsAppFactory for testing SrsRtmpSourceManager::fetch_or_create
class MockAppFactoryForSourceManager : public SrsAppFactory
{
public:
    int create_rtmp_source_count_;
    // Each created source's initialize fails with a copy of it, owned by the mock.
    srs_error_t rtmp_source_initialize_error_;
    // The last source created, owned by the caller once returned.
    MockRtmpSourceForQueue *rtmp_source_;
    int create_hourglass_count_;
    std::string hourglass_name_;
    ISrsHourGlassHandler *hourglass_handler_;
    srs_utime_t hourglass_interval_;
    // The timer returned by create_hourglass, owned by the caller once returned.
    MockHourGlassForSourceManager *hourglass_;

public:
    MockAppFactoryForSourceManager();
    virtual ~MockAppFactoryForSourceManager();
    virtual SrsRtmpSource *create_rtmp_source();
    virtual ISrsHourGlass *create_hourglass(const std::string &name, ISrsHourGlassHandler *handler, srs_utime_t interval);
};

// Mock ISrsStreamPublishTokenManager for testing SrsRtmpSourceManager::notify
class MockStreamPublishTokensForSourceManager : public ISrsStreamPublishTokenManager
{
public:
    // The stream URLs reported as acquired.
    std::set<std::string> acquired_urls_;
    // Every stream URL asked by is_acquired, in order.
    std::vector<std::string> is_acquired_urls_;

public:
    MockStreamPublishTokensForSourceManager();
    virtual ~MockStreamPublishTokensForSourceManager();
    virtual srs_error_t acquire_token(ISrsRequest *req, SrsStreamPublishToken *&token);
    virtual void release_token(const std::string &stream_url);
    virtual bool is_acquired(const std::string &stream_url);
};

// Mock ISrsAppFactory for testing SrsRtmpSource::initialize
class MockAppFactoryForRtmpSource : public SrsAppFactory
{
public:
    MockOriginHub *mock_hub_;
    int create_origin_hub_count_;

public:
    MockAppFactoryForRtmpSource();
    virtual ~MockAppFactoryForRtmpSource();
    virtual ISrsOriginHub *create_origin_hub();
};

#endif
