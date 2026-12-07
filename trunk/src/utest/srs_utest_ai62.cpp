//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai62.hpp>

#include <srs_app_rtmp_source.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_packet.hpp>
#include <srs_utest_ai14.hpp>
#include <srs_utest_manual_config.hpp>
#include <srs_utest_manual_coworkers.hpp>
#include <srs_utest_manual_mock.hpp>

using namespace std;

// H.264 sequence header of a 768x320 stream, as an FLV video tag, with 4-byte NALU lengths.
static const uint8_t ai62_avc_sh[] = {
    0x17, 0x00, 0x00, 0x00, 0x00, 0x01, 0x64, 0x00, 0x20, 0xff, 0xe1, 0x00, 0x19, 0x67, 0x64, 0x00, 0x20, 0xac,
    0xd9, 0x40, 0xc0, 0x29, 0xb0, 0x11, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0x0f, 0x18,
    0x31, 0x96, 0x01, 0x00, 0x05, 0x68, 0xeb, 0xec, 0xb2, 0x2c};

// An H.264 inter frame of one slice NALU of size bytes, as an FLV video tag, the NALU after its 4-byte length.
static string ai62_ibmf_inter_tag(int size)
{
    string tag("\x27\x01\x00\x00\x00", 5);
    tag.push_back((char)(size >> 24));
    tag.push_back((char)(size >> 16));
    tag.push_back((char)(size >> 8));
    tag.push_back((char)size);
    tag.push_back((char)0x41);
    tag += string(size - 1, (char)0xaa);
    return tag;
}

// The RTMP source of a stream on the vhost of the config, as a publisher gets it.
class Ai62RtmpSource
{
public:
    MockSrsConfig config_;
    MockAppFactoryForRtmpSource factory_;
    MockSrsRequest req_;

    SrsRtmpSource *source_;
    SrsSharedPtr<SrsRtmpSource> wrapper_;

public:
    Ai62RtmpSource() : req_("__defaultVhost__", "live", "livestream")
    {
        source_ = new SrsRtmpSource();
        source_->config_ = &config_;
        source_->app_factory_ = &factory_;
        source_->assemble();
        wrapper_ = SrsSharedPtr<SrsRtmpSource>(source_);
    }
    virtual ~Ai62RtmpSource()
    {
        wrapper_ = SrsSharedPtr<SrsRtmpSource>();
    }

public:
    srs_error_t initialize(string conf)
    {
        srs_error_t err = srs_success;

        if ((err = config_.mock_parse(string(_MIN_OK_CONF) + conf)) != srs_success) {
            return srs_error_wrap(err, "config");
        }

        if ((err = source_->initialize(wrapper_, &req_)) != srs_success) {
            return srs_error_wrap(err, "source");
        }

        return source_->format_->on_video(0, (char *)ai62_avc_sh, sizeof(ai62_avc_sh));
    }

    srs_error_t video(uint32_t timestamp, const string &tag)
    {
        return source_->format_->on_video(timestamp, (char *)tag.data(), (int)tag.size());
    }
};

// An RTMP publisher, such as ffmpeg at a low bitrate, whose first frame after the sequence header has a slice of 256
// to 511 bytes: its 4-byte length is 00 00 01 xx, which is also an AnnexB start code. With the vhost's defaults the
// frame is IBMF, as every frame of the stream, which plays on.
VOID TEST(Ai62AvcPayloadFormatTest, NaluLengthLikeStartCodeIsIbmfByDefault)
{
    srs_error_t err;

    Ai62RtmpSource s;
    HELPER_ASSERT_SUCCESS(s.initialize(""));

    HELPER_ASSERT_SUCCESS(s.video(40, ai62_ibmf_inter_tag(300)));
    EXPECT_EQ(SrsAvcPayloadFormatIbmf, s.source_->format_->vcodec_->payload_format_);
    ASSERT_EQ(1, s.source_->format_->video_->nb_samples_);
    EXPECT_EQ(300, s.source_->format_->video_->samples_[0].size_);

    HELPER_ASSERT_SUCCESS(s.video(80, ai62_ibmf_inter_tag(1000)));
    ASSERT_EQ(1, s.source_->format_->video_->nb_samples_);
    EXPECT_EQ(1000, s.source_->format_->video_->samples_[0].size_);
}

// An encoder that publishes H.264 over RTMP in AnnexB, each NALU after a 4-byte start code, which as an IBMF length
// is 1. Tried as IBMF first, the frame is AnnexB, and has only its own NALUs, not the 1-byte NALU of that length.
VOID TEST(Ai62AvcPayloadFormatTest, AnnexbFrameTriedAsIbmfFirstKeepsOnlyItsNalus)
{
    srs_error_t err;

    Ai62RtmpSource s;
    HELPER_ASSERT_SUCCESS(s.initialize("vhost __defaultVhost__ { publish { try_annexb_first off; } }"));

    string slice("\x41\x9a\x21\x6c\x42", 5);
    string tag = string("\x27\x01\x00\x00\x00", 5) + string("\x00\x00\x00\x01", 4) + slice;
    HELPER_ASSERT_SUCCESS(s.video(40, tag));

    EXPECT_EQ(SrsAvcPayloadFormatAnnexb, s.source_->format_->vcodec_->payload_format_);
    ASSERT_EQ(1, s.source_->format_->video_->nb_samples_);
    SrsNaluSample *sample = &s.source_->format_->video_->samples_[0];
    EXPECT_EQ(slice, string(sample->bytes_, sample->size_));
}
