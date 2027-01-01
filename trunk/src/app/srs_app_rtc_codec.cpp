//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_app_rtc_codec.hpp>

#include <string.h>

#include <srs_kernel_codec.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_log.hpp>

static const AVCodec *srs_find_decoder_by_id(SrsAudioCodecId id)
{
    if (id == SrsAudioCodecIdAAC) {
        return avcodec_find_decoder_by_name("aac");
    } else if (id == SrsAudioCodecIdMP3) {
        return avcodec_find_decoder_by_name("mp3");
    } else if (id == SrsAudioCodecIdOpus) {
#ifdef SRS_FFMPEG_OPUS
        // TODO: FIXME: Note that the audio might be corrupted, see https://github.com/ossrs/srs/issues/3140
        return avcodec_find_decoder_by_name("opus");
#else
        return avcodec_find_decoder_by_name("libopus");
#endif
    }
    return NULL;
}

static const AVCodec *srs_find_encoder_by_id(SrsAudioCodecId id)
{
    if (id == SrsAudioCodecIdAAC) {
        return avcodec_find_encoder_by_name("aac");
    } else if (id == SrsAudioCodecIdOpus) {
#ifdef SRS_FFMPEG_OPUS
        // TODO: FIXME: Note that the audio might be corrupted, see https://github.com/ossrs/srs/issues/3140
        return avcodec_find_encoder_by_name("opus");
#else
        return avcodec_find_encoder_by_name("libopus");
#endif
    }
    return NULL;
}

SrsFFmpegLogHelper::SrsFFmpegLogHelper()
{
    av_log_set_callback(ffmpeg_log_callback);
    av_log_set_level(AV_LOG_TRACE);
}
SrsFFmpegLogHelper::~SrsFFmpegLogHelper()
{
    av_log_set_callback(NULL);
}

bool SrsFFmpegLogHelper::disabled_ = false;

void SrsFFmpegLogHelper::disable_ffmpeg_log()
{
    disabled_ = true;
}

void SrsFFmpegLogHelper::ffmpeg_log_callback(void *, int level, const char *fmt, va_list vl)
{
    if (disabled_) {
        return;
    }

    static char buf[4096] = {0};
    int nbytes = vsnprintf(buf, sizeof(buf), fmt, vl);
    if (nbytes > 0 && nbytes < (int)sizeof(buf)) {
        // The SRS log adds its own newline.
        if (buf[nbytes - 1] == '\n') {
            buf[nbytes - 1] = '\0';
        }
        switch (level) {
        case AV_LOG_PANIC:
        case AV_LOG_FATAL:
        case AV_LOG_ERROR:
            srs_error("%s", buf);
            break;
        case AV_LOG_WARNING:
            srs_warn("%s", buf);
            break;
        case AV_LOG_INFO:
            srs_trace("%s", buf);
            break;
        case AV_LOG_VERBOSE:
        case AV_LOG_DEBUG:
        case AV_LOG_TRACE:
        default:
            srs_verbose("%s", buf);
            break;
        }
    }
}

ISrsAudioTranscoder::ISrsAudioTranscoder()
{
}

ISrsAudioTranscoder::~ISrsAudioTranscoder()
{
}

SrsAudioTranscoder::SrsAudioTranscoder()
{
    dec_ = NULL;
    dec_frame_ = NULL;
    dec_packet_ = NULL;
    enc_ = NULL;
    enc_frame_ = NULL;
    enc_packet_ = NULL;
    swr_ = NULL;
#if LIBAVCODEC_VERSION_MAJOR >= 61
    memset(&swr_in_layout_, 0, sizeof(swr_in_layout_));
#else
    swr_in_layout_ = 0;
#endif
    swr_in_format_ = 0;
    swr_in_rate_ = 0;
    swr_data_ = NULL;
    fifo_ = NULL;
    new_pkt_pts_ = AV_NOPTS_VALUE;
    next_out_pts_ = AV_NOPTS_VALUE;
}

SrsAudioTranscoder::~SrsAudioTranscoder()
{
    if (dec_) {
        avcodec_free_context(&dec_);
    }

    if (dec_frame_) {
        av_frame_free(&dec_frame_);
    }

    if (dec_packet_) {
        av_packet_free(&dec_packet_);
    }

    if (swr_) {
        swr_free(&swr_);
    }
#if LIBAVCODEC_VERSION_MAJOR >= 61
    av_channel_layout_uninit(&swr_in_layout_);
#endif

    free_swr_samples();

    if (enc_) {
        avcodec_free_context(&enc_);
    }

    if (enc_frame_) {
        av_frame_free(&enc_frame_);
    }

    if (enc_packet_) {
        av_packet_free(&enc_packet_);
    }

    if (fifo_) {
        av_audio_fifo_free(fifo_);
        fifo_ = NULL;
    }
}

srs_error_t SrsAudioTranscoder::initialize(SrsAudioCodecId src_codec, SrsAudioCodecId dst_codec, int dst_channels, int dst_samplerate, int dst_bit_rate)
{
    srs_error_t err = srs_success;

    if ((err = init_dec(src_codec)) != srs_success) {
        return srs_error_wrap(err, "dec init codec:%d", src_codec);
    }

    if ((err = init_enc(dst_codec, dst_channels, dst_samplerate, dst_bit_rate)) != srs_success) {
        return srs_error_wrap(err, "enc init codec:%d, channels:%d, samplerate:%d, bitrate:%d",
                              dst_codec, dst_channels, dst_samplerate, dst_bit_rate);
    }

    if ((err = init_fifo()) != srs_success) {
        return srs_error_wrap(err, "fifo init");
    }

    return err;
}

srs_error_t SrsAudioTranscoder::transcode(SrsParsedAudioPacket *in_pkt, std::vector<SrsParsedAudioPacket *> &out_pkts)
{
    srs_error_t err = srs_success;

    if ((err = decode_and_resample(in_pkt)) != srs_success) {
        return srs_error_wrap(err, "decode and resample");
    }

    if ((err = encode(out_pkts)) != srs_success) {
        return srs_error_wrap(err, "encode");
    }

    return err;
}

void SrsAudioTranscoder::free_frames(std::vector<SrsParsedAudioPacket *> &frames)
{
    for (std::vector<SrsParsedAudioPacket *>::iterator it = frames.begin(); it != frames.end(); ++it) {
        SrsParsedAudioPacket *p = *it;

        for (int i = 0; i < p->nb_samples_; i++) {
            char *pa = p->samples_[i].bytes_;
            srs_freepa(pa);
        }

        srs_freep(p);
    }
}

void SrsAudioTranscoder::aac_codec_header(uint8_t **data, int *len)
{
    // srs_assert(dst_codec == SrsAudioCodecIdAAC);
    *len = enc_->extradata_size;
    *data = enc_->extradata;
}

srs_error_t SrsAudioTranscoder::init_dec(SrsAudioCodecId src_codec)
{
    const AVCodec *codec = srs_find_decoder_by_id(src_codec);
    if (!codec) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Codec not found by %d", src_codec);
    }

    dec_ = avcodec_alloc_context3(codec);
    if (!dec_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio codec context");
    }

    if (avcodec_open2(dec_, codec, NULL) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not open codec");
    }

#if LIBAVCODEC_VERSION_MAJOR >= 61
    if (dec_->ch_layout.nb_channels <= 0) {
        av_channel_layout_default(&dec_->ch_layout, 2);
    }
#else
    dec_->channel_layout = av_get_default_channel_layout(dec_->channels);
#endif

    dec_frame_ = av_frame_alloc();
    if (!dec_frame_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio decode out frame");
    }

    dec_packet_ = av_packet_alloc();
    if (!dec_packet_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio decode in packet");
    }

    new_pkt_pts_ = AV_NOPTS_VALUE;
    return srs_success;
}

srs_error_t SrsAudioTranscoder::init_enc(SrsAudioCodecId dst_codec, int dst_channels, int dst_samplerate, int dst_bit_rate)
{
    const AVCodec *codec = srs_find_encoder_by_id(dst_codec);
    if (!codec) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Codec not found by %d", dst_codec);
    }

    enc_ = avcodec_alloc_context3(codec);
    if (!enc_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio codec context %d", dst_codec);
    }

    enc_->sample_rate = dst_samplerate;
#if LIBAVCODEC_VERSION_MAJOR >= 61
    av_channel_layout_default(&enc_->ch_layout, dst_channels);
#else
    enc_->channels = dst_channels;
    enc_->channel_layout = av_get_default_channel_layout(dst_channels);
#endif
    enc_->bit_rate = dst_bit_rate;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
    const void *supported_sample_fmts = NULL;
    int nb_supported_sample_fmts = 0;
    if (avcodec_get_supported_config(enc_, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                     &supported_sample_fmts, &nb_supported_sample_fmts) < 0 ||
        !supported_sample_fmts || nb_supported_sample_fmts <= 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not get supported sample format");
    }
    enc_->sample_fmt = ((const enum AVSampleFormat *)supported_sample_fmts)[0];
#else
    enc_->sample_fmt = codec->sample_fmts[0];
#endif
    enc_->time_base.num = 1;
    enc_->time_base.den = dst_samplerate;
    if (dst_codec == SrsAudioCodecIdOpus) {
        // TODO: for more level setting
        enc_->compression_level = 1;
        enc_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;

#ifdef SRS_FFMPEG_OPUS
        av_opt_set(enc_->priv_data, "opus_delay", "25", 0);
#endif
    } else if (dst_codec == SrsAudioCodecIdAAC) {
        enc_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    }

    // TODO: FIXME: Show detail error.
    if (avcodec_open2(enc_, codec, NULL) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not open codec");
    }

    enc_frame_ = av_frame_alloc();
    if (!enc_frame_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio encode in frame");
    }
    enc_frame_->format = enc_->sample_fmt;
    enc_frame_->nb_samples = enc_->frame_size;
#if LIBAVCODEC_VERSION_MAJOR >= 61
    if (av_channel_layout_copy(&enc_frame_->ch_layout, &enc_->ch_layout) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not copy channel layout");
    }
#else
    enc_frame_->channel_layout = enc_->channel_layout;
#endif

    if (av_frame_get_buffer(enc_frame_, 0) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not get audio frame buffer");
    }

    enc_packet_ = av_packet_alloc();
    if (!enc_packet_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate audio encode out packet");
    }

    next_out_pts_ = AV_NOPTS_VALUE;
    return srs_success;
}

srs_error_t SrsAudioTranscoder::init_swr(AVFrame *frame)
{
    int error;
    char err_buf[AV_ERROR_MAX_STRING_SIZE] = {0};

#if LIBAVCODEC_VERSION_MAJOR >= 61
    av_channel_layout_uninit(&swr_in_layout_);
    if (frame->ch_layout.nb_channels > 0) {
        if ((error = av_channel_layout_copy(&swr_in_layout_, &frame->ch_layout)) < 0) {
            return srs_error_new(ERROR_RTC_RTP_MUXER, "copy swr in layout(%d:%s)", error,
                                 av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
        }
    } else {
        av_channel_layout_default(&swr_in_layout_, 2);
    }
    swr_in_format_ = frame->format;
    swr_in_rate_ = frame->sample_rate;

    error = swr_alloc_set_opts2(&swr_, &enc_->ch_layout, enc_->sample_fmt, enc_->sample_rate,
                                &swr_in_layout_, (AVSampleFormat)swr_in_format_, swr_in_rate_, 0, NULL);
    if (error < 0 || !swr_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "alloc swr(%d:%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }
#else
    swr_in_layout_ = frame->channel_layout ? frame->channel_layout : av_get_default_channel_layout(frame->channels);
    swr_in_format_ = frame->format;
    swr_in_rate_ = frame->sample_rate;

    swr_ = swr_alloc_set_opts(NULL, enc_->channel_layout, enc_->sample_fmt, enc_->sample_rate,
                              swr_in_layout_, (AVSampleFormat)swr_in_format_, swr_in_rate_, 0, NULL);
    if (!swr_) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "alloc swr");
    }
#endif

    if ((error = swr_init(swr_)) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "open swr(%d:%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }

    // For interleaved formats, only the first channel pointer is used.
#if LIBAVCODEC_VERSION_MAJOR >= 61
    int channels = enc_->ch_layout.nb_channels;
#else
    int channels = enc_->channels;
#endif
    if (!(swr_data_ = (uint8_t **)calloc(channels, sizeof(*swr_data_)))) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "alloc swr buffer");
    }

    // FFmpeg puts all channels in one block at swr_data_[0], so freeing it frees them all.
    if ((error = av_samples_alloc(swr_data_, NULL, channels, enc_->frame_size, enc_->sample_fmt, 0)) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "alloc swr buffer(%d:%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }

    return srs_success;
}

srs_error_t SrsAudioTranscoder::init_fifo()
{
#if LIBAVCODEC_VERSION_MAJOR >= 61
    int channels = enc_->ch_layout.nb_channels;
#else
    int channels = enc_->channels;
#endif
    if (!(fifo_ = av_audio_fifo_alloc(enc_->sample_fmt, channels, 1))) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not allocate FIFO");
    }
    return srs_success;
}

srs_error_t SrsAudioTranscoder::decode_and_resample(SrsParsedAudioPacket *pkt)
{
    srs_error_t err = srs_success;

    dec_packet_->data = (uint8_t *)pkt->samples_[0].bytes_;
    dec_packet_->size = pkt->samples_[0].size_;

    // Ignore empty packet, see https://github.com/ossrs/srs/pull/2757#discussion_r759797651
    if (!dec_packet_->data || !dec_packet_->size) {
        return err;
    }

    char err_buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    int error = avcodec_send_packet(dec_, dec_packet_);
    if (error < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "submit to dec(%d,%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }

    new_pkt_pts_ = pkt->dts_ + pkt->cts_;
    while (error >= 0) {
        error = avcodec_receive_frame(dec_, dec_frame_);
        if (error == AVERROR(EAGAIN) || error == AVERROR_EOF) {
            return err;
        } else if (error < 0) {
            return srs_error_new(ERROR_RTC_RTP_MUXER, "Error during decoding(%d,%s)", error,
                                 av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
        }

        // The decoded audio may change, such as AAC from stereo to mono, so rebuild the resampler for it, which
        // otherwise reads a channel the frame does not have.
#if LIBAVCODEC_VERSION_MAJOR >= 61
        bool layout_changed = false;
        if (swr_) {
            layout_changed = av_channel_layout_compare(&dec_frame_->ch_layout, &swr_in_layout_) != 0;
        }
        if (swr_ && (layout_changed || dec_frame_->format != swr_in_format_ || dec_frame_->sample_rate != swr_in_rate_)) {
#else
        uint64_t layout = dec_frame_->channel_layout ? dec_frame_->channel_layout : av_get_default_channel_layout(dec_frame_->channels);
        if (swr_ && (layout != swr_in_layout_ || dec_frame_->format != swr_in_format_ || dec_frame_->sample_rate != swr_in_rate_)) {
#endif
            swr_free(&swr_);
            free_swr_samples();
        }

        // The input format is known only from a decoded frame.
        if (!swr_ && (err = init_swr(dec_frame_)) != srs_success) {
            return srs_error_wrap(err, "resample init");
        }

        int in_samples = dec_frame_->nb_samples;
        const uint8_t **in_data = (const uint8_t **)dec_frame_->extended_data;
        do {
            int frame_size = swr_convert(swr_, swr_data_, enc_->frame_size, in_data, in_samples);
            if ((error = frame_size) < 0) {
                return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not convert input samples(%d,%s)", error,
                                     av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
            }

            in_data = NULL;
            in_samples = 0;
            if ((err = add_samples_to_fifo(swr_data_, frame_size)) != srs_success) {
                return srs_error_wrap(err, "write samples");
            }
        } while (swr_get_out_samples(swr_, in_samples) >= enc_->frame_size);
    }

    return err;
}

srs_error_t SrsAudioTranscoder::encode(std::vector<SrsParsedAudioPacket *> &pkts)
{
    char err_buf[AV_ERROR_MAX_STRING_SIZE] = {0};

    // The new_pkt_pts_ is in ms, while next_out_pts_ is in the encoder's time base, samples of 1/sample_rate.
    if (new_pkt_pts_ == AV_NOPTS_VALUE) {
        // No packet decoded yet, so no time to start from.
    } else if (next_out_pts_ == AV_NOPTS_VALUE) {
        next_out_pts_ = av_rescale(new_pkt_pts_, enc_->time_base.den, 1000);
    } else {
        int64_t diff = llabs(new_pkt_pts_ - av_rescale(next_out_pts_, 1000, enc_->time_base.den));
        if (diff > 1000) {
            srs_trace("time diff to large=%lld, next out=%lld, new pkt=%lld, set to new pkt",
                      diff, next_out_pts_, new_pkt_pts_);
            next_out_pts_ = av_rescale(new_pkt_pts_, enc_->time_base.den, 1000);
        }
    }

    while (av_audio_fifo_size(fifo_) >= enc_->frame_size) {
        if (av_frame_make_writable(enc_frame_) < 0) {
            return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not make writable frame");
        }

        if (av_audio_fifo_read(fifo_, (void **)enc_frame_->data, enc_->frame_size) < enc_->frame_size) {
            return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not read data from FIFO");
        }

        enc_frame_->pts = next_out_pts_;
        next_out_pts_ += enc_->frame_size;
        int error = avcodec_send_frame(enc_, enc_frame_);
        if (error < 0) {
            return srs_error_new(ERROR_RTC_RTP_MUXER, "Error sending the frame to the encoder(%d,%s)", error,
                                 av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
        }

#if LIBAVCODEC_VERSION_MAJOR >= 61
        av_packet_unref(enc_packet_);
#else
        av_init_packet(enc_packet_);
        enc_packet_->data = NULL;
        enc_packet_->size = 0;
#endif
        // One frame may give any number of packets.
        while (error >= 0) {
            error = avcodec_receive_packet(enc_, enc_packet_);
            if (error == AVERROR(EAGAIN) || error == AVERROR_EOF) {
                break;
            } else if (error < 0) {
                free_frames(pkts);
                return srs_error_new(ERROR_RTC_RTP_MUXER, "Error during decoding(%d,%s)", error,
                                     av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
            }

            enc_packet_->dts = av_rescale(enc_packet_->dts, 1000, enc_->time_base.den);
            enc_packet_->pts = av_rescale(enc_packet_->pts, 1000, enc_->time_base.den);

            SrsParsedAudioPacket *out_frame = new SrsParsedAudioPacket;
            char *buf = new char[enc_packet_->size];
            memcpy(buf, enc_packet_->data, enc_packet_->size);
            out_frame->add_sample(buf, enc_packet_->size);
            out_frame->dts_ = enc_packet_->dts;
            out_frame->cts_ = enc_packet_->pts - enc_packet_->dts;
            pkts.push_back(out_frame);
        }
    }

    return srs_success;
}

srs_error_t SrsAudioTranscoder::add_samples_to_fifo(uint8_t **samples, int frame_size)
{
    char err_buf[AV_ERROR_MAX_STRING_SIZE] = {0};

    int error;

    if ((error = av_audio_fifo_realloc(fifo_, av_audio_fifo_size(fifo_) + frame_size)) < 0) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not reallocate FIFO(%d,%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }

    if ((error = av_audio_fifo_write(fifo_, (void **)samples, frame_size)) < frame_size) {
        return srs_error_new(ERROR_RTC_RTP_MUXER, "Could not write data to FIFO(%d,%s)", error,
                             av_make_error_string(err_buf, AV_ERROR_MAX_STRING_SIZE, error));
    }

    return srs_success;
}

void SrsAudioTranscoder::free_swr_samples()
{
    if (swr_data_) {
        av_freep(&swr_data_[0]);
        free(swr_data_);
        swr_data_ = NULL;
    }
}
