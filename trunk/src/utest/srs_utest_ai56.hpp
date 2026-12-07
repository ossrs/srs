//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI56_HPP
#define SRS_UTEST_AI56_HPP

/*
#include <srs_utest_ai56.hpp>
*/
#include <srs_utest.hpp>

#include <vector>

#include <srs_app_factory.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_utest_manual_mock.hpp>

// An origin hub that counts what the RTMP source's bridge feeds it, and keeps the format it is given.
class MockOriginHubForBridge : public MockOriginHub
{
public:
    int nb_publishes_;
    int nb_unpublishes_;
    int nb_metadata_;
    int nb_audios_;
    int nb_videos_;
    int nb_video_shs_;
    SrsRtmpFormat *format_;

public:
    MockOriginHubForBridge();
    virtual ~MockOriginHubForBridge();

public:
    virtual srs_error_t on_publish();
    virtual void on_unpublish();
    virtual srs_error_t on_meta_data(SrsMediaPacket *shared_metadata);
    virtual srs_error_t on_audio(SrsMediaPacket *shared_audio, SrsRtmpFormat *format);
    virtual srs_error_t on_video(SrsMediaPacket *shared_video, SrsRtmpFormat *format, bool is_sequence_header);
};

// Makes each origin hub as a counting mock, or the hub the test gives it next, and keeps a pointer to each hub it
// made, which its taker owns.
class MockAppFactoryForOriginHubs : public SrsAppFactory
{
public:
    std::vector<MockOriginHubForBridge *> hubs_;
    ISrsOriginHub *next_;
    int nb_creates_;

public:
    MockAppFactoryForOriginHubs();
    virtual ~MockAppFactoryForOriginHubs();

public:
    virtual ISrsOriginHub *create_origin_hub();
};

#endif
