//
// Copyright (c) 2013-2025 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_RTC_PLAYSTREAM_HPP
#define SRS_UTEST_RTC_PLAYSTREAM_HPP

/*
#include <srs_utest_rtc_playstream.hpp>
*/
#include <srs_utest.hpp>

#include <srs_utest_manual_mock.hpp>

#include <string>
#include <vector>

class MockRtcPacketSenderWithPackets : public MockRtcPacketSender
{
public:
    std::vector<std::string> sent_packets_;

public:
    MockRtcPacketSenderWithPackets();
    virtual ~MockRtcPacketSenderWithPackets();

public:
    virtual srs_error_t do_send_packet(SrsRtpPacket *pkt);
};

class MockRtcPacketSenderStalled : public MockRtcPacketSenderWithPackets
{
public:
    bool stalled_;

public:
    MockRtcPacketSenderStalled();
    virtual ~MockRtcPacketSenderStalled();

public:
    virtual srs_error_t do_send_packet(SrsRtpPacket *pkt);
};

#endif
