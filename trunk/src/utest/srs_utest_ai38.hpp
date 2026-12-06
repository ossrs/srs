//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI38_HPP
#define SRS_UTEST_AI38_HPP

/*
#include <srs_utest_ai38.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_factory.hpp>
#include <srs_app_process.hpp>
#include <srs_protocol_http_client.hpp>
#include <srs_protocol_http_stack.hpp>
#include <srs_utest_ai14.hpp>
#include <srs_utest_ai18.hpp>
#include <srs_utest_ai19.hpp>
#include <srs_utest_ai34.hpp>
#include <srs_utest_manual_coworkers.hpp>
#include <srs_utest_manual_mock.hpp>

#include <string>
#include <vector>

// Mock ISrsProcess for SrsFFMPEG: records the binary and argv it is started with, and never forks.
class MockProcessForFFMPEG : public ISrsProcess
{
public:
    bool started_;
    std::string binary_;
    std::vector<std::string> argv_;
    int initialize_count_;
    int start_count_;
    int cycle_count_;
    int stop_count_;
    int fast_stop_count_;
    int fast_kill_count_;
    // The errors the calls return a copy of, owned by the mock.
    srs_error_t initialize_error_;
    srs_error_t start_error_;
    srs_error_t cycle_error_;

public:
    MockProcessForFFMPEG();
    virtual ~MockProcessForFFMPEG();

public:
    virtual int get_pid();
    virtual bool started();
    virtual srs_error_t initialize(std::string binary, std::vector<std::string> argv);
    virtual srs_error_t start();
    virtual srs_error_t cycle();
    virtual void stop();
    virtual void fast_stop();
    virtual void fast_kill();
};

// Mock ISrsAppConfig for SrsIngester: the output of an ingest without engines, and the FFmpeg log.
class MockAppConfigForIngesterLog : public MockAppConfigForIngester
{
public:
    std::string default_output_;
    bool ff_log_enabled_;
    std::string ff_log_dir_;

public:
    MockAppConfigForIngesterLog();
    virtual ~MockAppConfigForIngesterLog();

public:
    virtual std::string get_engine_output(SrsConfDirective *conf);
    virtual bool get_ff_log_enabled();
    virtual std::string get_ff_log_dir();
};

// Mock ISrsAppFactory for SrsIngester, whose FFmpegs record how they are set up.
class MockAppFactoryForIngesterSetup : public MockAppFactoryForIngester
{
public:
    // Owned by the ingesters they are handed to.
    std::vector<MockFFMPEGForEncoder *> ffmpegs_;
    std::vector<std::string> ffmpeg_bins_;

public:
    MockAppFactoryForIngesterSetup();
    virtual ~MockAppFactoryForIngesterSetup();

public:
    virtual ISrsFFMPEG *create_ffmpeg(std::string ffmpeg_bin);
};

#endif
