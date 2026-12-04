//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI54_HPP
#define SRS_UTEST_AI54_HPP

/*
#include <srs_utest_ai54.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_http_source.hpp>
#include <srs_utest_ai53.hpp>

// The config of a vhost that remuxes its streams to HTTP, as http_remux turns it on.
class MockAppConfigForHttpSource : public MockAppConfigForStreamBridges
{
public:
    bool http_remux_;
    bool reduce_sequence_header_;

public:
    MockAppConfigForHttpSource();
    virtual ~MockAppConfigForHttpSource();

public:
    virtual bool get_vhost_http_remux_enabled(std::string vhost);
    virtual bool get_reduce_sequence_header(std::string vhost);
};

// The HTTP server, which mounts the HTTP stream of a source when it publishes.
class MockHttpSourceHandler : public ISrsHttpSourceHandler
{
public:
    int nb_mounts_;
    int nb_unmounts_;

public:
    MockHttpSourceHandler();
    virtual ~MockHttpSourceHandler();

public:
    virtual srs_error_t http_mount(ISrsRequest *r);
    virtual void http_unmount(ISrsRequest *r);
};

// The HTTP source the RTMP bridge feeds, which records each call and its flags.
class MockHttpSourceForRtmpBridge : public SrsHttpSource
{
public:
    int nb_publishes_;
    int nb_unpublishes_;
    srs_error_t publish_error_;
    SrsMediaPacket *metadata_;
    bool metadata_drop_;
    SrsMediaPacket *audio_;
    bool audio_sh_;
    bool audio_drop_;
    SrsMediaPacket *video_;
    bool video_sh_;
    bool video_drop_;
    bool cache_;
    int gop_cache_max_frames_;

public:
    MockHttpSourceForRtmpBridge();
    virtual ~MockHttpSourceForRtmpBridge();

public:
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_meta_data(SrsMediaPacket *shared_metadata, bool drop_for_reduce);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, bool is_sequence_header, bool drop_for_reduce);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, bool is_sequence_header, bool drop_for_reduce);
    virtual void set_cache(bool enabled);
    virtual void set_gop_cache_max_frames(int v);
};

#endif
