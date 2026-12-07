//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai61.hpp>

#include <srs_app_http_source.hpp>
#include <srs_app_http_stream.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_core_autofree.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_packet.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_utest_ai16.hpp>
#include <srs_utest_ai54.hpp>
#include <srs_utest_manual_http.hpp>
#include <srs_utest_manual_mock.hpp>

#include <string.h>

using namespace std;

// The connection of a viewer of an HTTP stream, which the stream expires to end it.
class Ai61Viewer : public ISrsExpire
{
public:
    int nb_expires_;

public:
    Ai61Viewer()
    {
        nb_expires_ = 0;
    }
    virtual ~Ai61Viewer()
    {
    }

public:
    virtual void expire()
    {
        nb_expires_++;
    }
};

// The HTTP stream server of an SRS that mounts each stream of the default vhost by a mount template, and the HTTP
// source of live/livestream, which asks the server to mount and unmount the stream as it publishes and unpublishes,
// as SrsServer does.
class Ai61StreamServer : public ISrsHttpSourceHandler
{
public:
    SrsHttpStreamServer server_;
    MockRequest req_;

    MockAppConfigForHttpSource config_;
    SrsHttpSourceManager http_sources_;
    SrsSharedPtr<SrsHttpSource> http_source_;

public:
    Ai61StreamServer(string mount = "[vhost]/[app]/[stream].flv") : req_("__defaultVhost__", "live", "livestream")
    {
        server_.templateHandlers_["__defaultVhost__"] = new SrsLiveEntry(mount);
    }
    virtual ~Ai61StreamServer()
    {
    }

public:
    srs_error_t initialize()
    {
        srs_error_t err = srs_success;

        if ((err = http_sources_.fetch_or_create(&req_, http_source_)) != srs_success) {
            return srs_error_wrap(err, "http source");
        }

        http_source_->config_ = &config_;
        http_source_->handler_ = this;

        return err;
    }
    virtual srs_error_t http_mount(ISrsRequest *r)
    {
        return server_.http_mount(r);
    }
    virtual void http_unmount(ISrsRequest *r)
    {
        server_.http_unmount(r);
    }
    // The entry of the stream, or NULL when it is not mounted.
    SrsLiveEntry *entry()
    {
        std::map<std::string, SrsLiveEntry *>::iterator it = server_.streamHandlers_.find(req_.get_stream_url());
        return (it == server_.streamHandlers_.end()) ? NULL : it->second;
    }
    SrsLiveStream *stream()
    {
        SrsLiveEntry *e = entry();
        return e ? dynamic_cast<SrsLiveStream *>(e->stream_) : NULL;
    }
    // The encoder of a stream with no viewer stops, and the stream's teardown, on a coroutine of its own, frees it.
    void tear_down()
    {
        server_.http_unmount(&req_);
        srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    }
};

// An AAC frame of the encoder, whose last byte marks the publish it belongs to.
static SrsMediaPacket *ai61_audio(int publish)
{
    char *payload = new char[4];
    payload[0] = (char)0xaf;
    payload[1] = 0x01;
    payload[2] = 0x21;
    payload[3] = (char)publish;

    SrsMediaPacket *msg = new SrsMediaPacket();
    msg->wrap(payload, 4);
    msg->message_type_ = SrsFrameTypeAudio;
    return msg;
}

// The encoder of a publish sends an AAC frame, as the RTMP source passes it to the HTTP source.
static srs_error_t ai61_send_audio(SrsHttpSource *source, int publish)
{
    SrsUniquePtr<SrsMediaPacket> msg(ai61_audio(publish));
    return source->on_audio(msg.get(), false, false);
}

// The publishes of the frames in a player's queue, in order, such as "12".
static string ai61_dump(ISrsMediaConsumer *consumer)
{
    SrsMessageArray msgs(32);
    int count = 0;
    srs_error_t err = consumer->dump_packets(&msgs, count);
    EXPECT_TRUE(err == srs_success) << srs_error_desc(err);
    srs_freep(err);

    string publishes;
    for (int i = 0; i < count; i++) {
        SrsMediaPacket *msg = msgs.msgs_[i];
        publishes += (char)('0' + msg->payload()[3]);
    }

    msgs.free(count);
    return publishes;
}

// An encoder stops while an HTTP player plays its stream. The stream stays mounted and enabled, and the player is not
// expired, so it waits for the next publish, as an RTMP player does; no teardown starts.
VOID TEST(HttpStreamUnpublishTest, UnpublishWithViewer_StreamKept)
{
    srs_error_t err;

    Ai61StreamServer s;
    HELPER_ASSERT_SUCCESS(s.server_.http_mount(&s.req_));
    SrsLiveStream *stream = s.stream();
    ASSERT_TRUE(stream != NULL);

    Ai61Viewer viewer;
    stream->viewers_.push_back(&viewer);

    s.server_.http_unmount(&s.req_);
    srs_usleep(10 * SRS_UTIME_MILLISECONDS);

    SrsLiveEntry *entry = s.entry();
    ASSERT_TRUE(entry != NULL);
    EXPECT_TRUE(entry->unpublished_);
    EXPECT_FALSE(entry->disposing_);
    EXPECT_TRUE(stream->entry_->enabled);
    EXPECT_EQ(0, viewer.nb_expires_);
    EXPECT_TRUE(s.server_.destroyers_.empty());

    stream->viewers_.clear();
    s.tear_down();
    EXPECT_TRUE(s.entry() == NULL);
}

// Mock HTTP hooks whose on_play stands for the round trip of a viewer to the hook server, during which the encoder of
// the stream stops. It samples the stream's entry then.
class Ai61UnpublishOnPlayHooks : public MockHttpHooksForLiveStream
{
public:
    Ai61StreamServer *server_;
    // Whether the stream was kept for the viewer, mounted and not torn down.
    bool kept_;

public:
    Ai61UnpublishOnPlayHooks(Ai61StreamServer *server)
    {
        server_ = server;
        kept_ = false;
    }

public:
    virtual srs_error_t on_play(std::string url, ISrsRequest *req, SrsRtmpConnType type)
    {
        server_->server_.http_unmount(&server_->req_);

        SrsLiveEntry *entry = server_->entry();
        kept_ = entry && entry->unpublished_ && !entry->disposing_;

        return MockHttpHooksForLiveStream::on_play(url, req, type);
    }
};

// An encoder stops while the only viewer of its stream waits for its on_play hook, which then refuses the viewer. The
// stream is kept while the viewer is there; once the viewer has left, the stream is torn down and unmounted, so the
// next publish mounts it anew.
VOID TEST(HttpStreamUnpublishTest, LastViewerLeavesUnpublishedStream_TornDown)
{
    srs_error_t err;

    Ai61StreamServer s;
    HELPER_ASSERT_SUCCESS(s.server_.http_mount(&s.req_));
    SrsLiveStream *stream = s.stream();
    ASSERT_TRUE(stream != NULL);

    MockStatisticForLiveStream stat;
    MockAppConfigForLiveStreamHooks config;
    config.http_hooks_enabled_ = true;
    config.on_play_directive_ = new SrsConfDirective();
    config.on_play_directive_->name_ = "on_play";
    config.on_play_directive_->args_.push_back("http://127.0.0.1:8085/api/v1/play");

    Ai61UnpublishOnPlayHooks hooks(&s);
    hooks.on_play_error_ = srs_error_new(ERROR_RESPONSE_CODE, "http: response object code 403");

    stream->stat_ = &stat;
    srs_freep(stream->security_);
    stream->security_ = new MockSecurity();
    stream->config_ = &config;
    stream->hooks_ = &hooks;

    SrsUniquePtr<MockHttpMessageForLiveStream> message(new MockHttpMessageForLiveStream());
    MockResponseWriter writer;
    err = stream->serve_http(&writer, message.get());
    EXPECT_EQ(ERROR_SYSTEM_AUTH, srs_error_code(err));
    srs_freep(err);
    EXPECT_TRUE(hooks.kept_);

    srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.entry() == NULL);

    HELPER_EXPECT_SUCCESS(s.server_.http_mount(&s.req_));
    ASSERT_TRUE(s.entry() != NULL);
    EXPECT_FALSE(s.entry()->unpublished_);
    s.tear_down();
}

// One viewer plays a stream while another joins and leaves, refused by the security rules: the stream tells its
// handler nothing, as a viewer is still there. Once alone, a viewer that joins and leaves is the last one, and the
// stream tells its handler.
VOID TEST(HttpStreamUnpublishTest, LastViewerLeaves_HandlerTold)
{
    srs_error_t err;

    MockRequest request("test.vhost", "live", "stream1");
    MockBufferCache cache;
    MockLiveStreamHandler handler;
    SrsLiveStream stream(&request, &cache, &handler);

    MockStatisticForLiveStream stat;
    MockSecurity security;
    security.check_error_ = srs_error_new(ERROR_SYSTEM_SECURITY_DENY, "deny");
    stream.stat_ = &stat;
    srs_freep(stream.security_);
    stream.security_ = &security;
    stream.entry_ = new SrsHttpMuxEntry();
    stream.entry_->pattern = "/live/stream1.flv";

    Ai61Viewer playing;
    stream.viewers_.push_back(&playing);

    SrsUniquePtr<MockHttpMessageForLiveStream> message(new MockHttpMessageForLiveStream());
    MockResponseWriter writer;
    err = stream.serve_http(&writer, message.get());
    EXPECT_EQ(ERROR_SYSTEM_SECURITY_DENY, srs_error_code(err));
    srs_freep(err);
    EXPECT_TRUE(handler.last_viewer_left_.empty());

    stream.viewers_.clear();
    MockResponseWriter writer2;
    err = stream.serve_http(&writer2, message.get());
    EXPECT_EQ(ERROR_SYSTEM_SECURITY_DENY, srs_error_code(err));
    srs_freep(err);
    EXPECT_EQ(1, (int)handler.last_viewer_left_.size());
    EXPECT_TRUE(!handler.last_viewer_left_.empty() && handler.last_viewer_left_.back() == &stream);

    stream.stat_ = NULL;
    stream.security_ = NULL;
    srs_freep(stream.entry_);
}

// An HTTP player plays a stream when its encoder stops, and the encoder publishes again. The new publish is accepted
// at once, on the mount the player still plays, and the player gets the media of the new publish.
VOID TEST(HttpStreamUnpublishTest, RepublishWithViewer_ViewerGetsNewPublish)
{
    srs_error_t err;

    Ai61StreamServer s;
    HELPER_ASSERT_SUCCESS(s.initialize());
    HELPER_ASSERT_SUCCESS(s.http_source_->on_publish());
    SrsLiveStream *stream = s.stream();
    ASSERT_TRUE(stream != NULL);

    Ai61Viewer viewer;
    stream->viewers_.push_back(&viewer);
    SrsHttpConsumer *consumer_raw = NULL;
    HELPER_ASSERT_SUCCESS(s.http_source_->create_consumer(consumer_raw));
    SrsUniquePtr<SrsHttpConsumer> consumer(consumer_raw);

    HELPER_EXPECT_SUCCESS(ai61_send_audio(s.http_source_.get(), 1));
    EXPECT_STREQ("1", ai61_dump(consumer.get()).c_str());

    s.http_source_->on_unpublish();
    HELPER_EXPECT_SUCCESS(s.http_source_->on_publish());
    EXPECT_TRUE(s.stream() == stream);
    EXPECT_TRUE(stream->entry_->enabled);
    EXPECT_FALSE(s.entry()->unpublished_);

    HELPER_EXPECT_SUCCESS(ai61_send_audio(s.http_source_.get(), 2));
    EXPECT_STREQ("2", ai61_dump(consumer.get()).c_str());
    EXPECT_EQ(0, viewer.nb_expires_);

    stream->viewers_.clear();
    s.http_source_->on_unpublish();
    srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.entry() == NULL);
}

// An encoder stops while nobody plays its stream: the stream is torn down at once and unmounted, so the encoder can
// publish it again.
VOID TEST(HttpStreamUnpublishTest, UnpublishWithoutViewer_TornDown)
{
    srs_error_t err;

    Ai61StreamServer s;
    HELPER_ASSERT_SUCCESS(s.server_.http_mount(&s.req_));
    SrsLiveEntry *entry = s.entry();
    ASSERT_TRUE(entry != NULL);

    s.server_.http_unmount(&s.req_);
    EXPECT_TRUE(entry->disposing_);
    EXPECT_FALSE(entry->unpublished_);
    EXPECT_EQ(1, (int)s.server_.destroyers_.size());

    srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.entry() == NULL);

    HELPER_EXPECT_SUCCESS(s.server_.http_mount(&s.req_));
    EXPECT_TRUE(s.entry() != NULL);
    s.tear_down();
}

// A player asks for a stream nobody has published yet, which mounts the stream, and leaves, refused by the security
// rules. The stream was never unpublished, so it stays mounted for the publish to come.
VOID TEST(HttpStreamUnpublishTest, PlayerBeforePublishLeaves_StreamStaysMounted)
{
    srs_error_t err;

    Ai61StreamServer s;
    HELPER_ASSERT_SUCCESS(s.server_.http_mount(&s.req_));
    SrsLiveStream *stream = s.stream();
    ASSERT_TRUE(stream != NULL);

    MockStatisticForLiveStream stat;
    MockSecurity *security = new MockSecurity();
    security->check_error_ = srs_error_new(ERROR_SYSTEM_SECURITY_DENY, "deny");
    stream->stat_ = &stat;
    srs_freep(stream->security_);
    stream->security_ = security;

    SrsUniquePtr<MockHttpMessageForLiveStream> message(new MockHttpMessageForLiveStream());
    MockResponseWriter writer;
    err = stream->serve_http(&writer, message.get());
    EXPECT_EQ(ERROR_SYSTEM_SECURITY_DENY, srs_error_code(err));
    srs_freep(err);
    srs_usleep(10 * SRS_UTIME_MILLISECONDS);

    SrsLiveEntry *entry = s.entry();
    ASSERT_TRUE(entry != NULL);
    EXPECT_TRUE(entry->stream_ == stream);
    EXPECT_FALSE(entry->disposing_);
    EXPECT_TRUE(s.server_.destroyers_.empty());

    s.tear_down();
    EXPECT_TRUE(s.entry() == NULL);
}

// An AAC stream with fast_cache keeps the last seconds of its audio for a player that joins. When its encoder stops
// while a player plays, and publishes again, the cache has none of the audio of the publish before, so a player that
// joins then does not get it.
VOID TEST(HttpStreamUnpublishTest, RepublishWithViewer_FastCacheHasNoOldAudio)
{
    srs_error_t err;

    Ai61StreamServer s("[vhost]/[app]/[stream].aac");
    HELPER_ASSERT_SUCCESS(s.server_.http_mount(&s.req_));
    SrsLiveStream *stream = s.stream();
    ASSERT_TRUE(stream != NULL);
    SrsBufferCache *cache = dynamic_cast<SrsBufferCache *>(s.entry()->cache_);
    ASSERT_TRUE(cache != NULL);

    Ai61Viewer viewer;
    stream->viewers_.push_back(&viewer);
    HELPER_EXPECT_SUCCESS(cache->queue_->enqueue(ai61_audio(1)));
    EXPECT_EQ(1, cache->queue_->size());

    s.server_.http_unmount(&s.req_);
    HELPER_EXPECT_SUCCESS(s.server_.http_mount(&s.req_));
    EXPECT_EQ(0, cache->queue_->size());

    stream->viewers_.clear();
    s.tear_down();
    EXPECT_TRUE(s.entry() == NULL);
}
