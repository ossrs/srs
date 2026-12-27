//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_app_rtsp_conn.hpp>

using namespace std;


#include <sstream>

#include <srs_app_config.hpp>
#include <srs_app_factory.hpp>
#include <srs_app_http_hooks.hpp>
#ifdef SRS_RTSP
#include <srs_app_rtsp_source.hpp>
#endif
#include <srs_app_security.hpp>
#include <srs_app_statistic.hpp>
#include <srs_app_utility.hpp>
#include <srs_core_autofree.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_kbps.hpp>
#include <srs_kernel_log.hpp>
#include <srs_kernel_pithy_print.hpp>
#include <srs_kernel_rtc_rtp.hpp>
#ifdef SRS_RTSP
#include <srs_protocol_rtsp_stack.hpp>
#endif
#include <srs_protocol_st.hpp>
#include <srs_protocol_utility.hpp>

extern SrsPps *_srs_pps_snack;
extern SrsPps *_srs_pps_snack2;
extern SrsPps *_srs_pps_snack3;
extern SrsPps *_srs_pps_snack4;

extern SrsPps *_srs_pps_rnack;
extern SrsPps *_srs_pps_rnack2;

extern SrsPps *_srs_pps_pub;
extern SrsPps *_srs_pps_conn;

#define SRS_RTSP_REQUEST_TIMEOUT (60 * SRS_UTIME_SECONDS)
#define SRS_RTSP_SEND_TIMEOUT (30 * SRS_UTIME_SECONDS)

ISrsRtspPlayStream::ISrsRtspPlayStream()
{
}

ISrsRtspPlayStream::~ISrsRtspPlayStream()
{
}

SrsRtspPlayStream::SrsRtspPlayStream(ISrsRtspConnection *s, const SrsContextId &cid) : source_(new SrsRtspSource())
{
    cid_ = cid;
    trd_ = NULL;

    req_ = NULL;

    is_started = false;
    session_ = s;

    cache_ssrc0_ = cache_ssrc1_ = cache_ssrc2_ = 0;
    cache_track0_ = cache_track1_ = cache_track2_ = NULL;

    app_factory_ = _srs_app_factory;
    stat_ = _srs_stat;
    rtsp_sources_ = _srs_rtsp_sources;
}

SrsRtspPlayStream::~SrsRtspPlayStream()
{
    srs_freep(trd_);
    srs_freep(req_);

    if (true) {
        std::map<uint32_t, ISrsRtspSendTrack *>::iterator it;
        for (it = audio_tracks_.begin(); it != audio_tracks_.end(); ++it) {
            srs_freep(it->second);
        }
    }

    if (true) {
        std::map<uint32_t, ISrsRtspSendTrack *>::iterator it;
        for (it = video_tracks_.begin(); it != video_tracks_.end(); ++it) {
            srs_freep(it->second);
        }
    }

    // TODO: FIXME: Should finger out the err.
    stat_->on_disconnect(cid_.c_str(), srs_success);

    app_factory_ = NULL;
    stat_ = NULL;
    rtsp_sources_ = NULL;
}

srs_error_t SrsRtspPlayStream::initialize(ISrsRequest *req, std::map<uint32_t, SrsRtcTrackDescription *> sub_relations)
{
    srs_error_t err = srs_success;

    req_ = req->copy();

    // We must do stat the client before hooks, because hooks depends on it.
    if ((err = stat_->on_client(cid_.c_str(), req_, session_, SrsRtspConnPlay)) != srs_success) {
        return srs_error_wrap(err, "RTSP: stat client");
    }

    if ((err = rtsp_sources_->fetch_or_create(req_, source_)) != srs_success) {
        return srs_error_wrap(err, "RTSP: fetch source failed");
    }

    for (map<uint32_t, SrsRtcTrackDescription *>::iterator it = sub_relations.begin(); it != sub_relations.end(); ++it) {
        uint32_t ssrc = it->first;
        SrsRtcTrackDescription *desc = it->second;

        if (desc->type_ == "audio") {
            ISrsRtspSendTrack *track = app_factory_->create_rtsp_audio_send_track(session_, desc);
            audio_tracks_.insert(make_pair(ssrc, track));
        }

        if (desc->type_ == "video") {
            ISrsRtspSendTrack *track = app_factory_->create_rtsp_video_send_track(session_, desc);
            video_tracks_.insert(make_pair(ssrc, track));
        }
    }

    return err;
}

// TODO: Remove it for RTSP?
void SrsRtspPlayStream::on_stream_change(SrsRtcSourceDescription *desc)
{
    if (!desc)
        return;

    // The maps are re-keyed to the new publisher's SSRCs below, so the fast cache, which holds
    // the old ones, starts over; otherwise every packet of the new stream misses it from now on.
    cache_ssrc0_ = cache_ssrc1_ = cache_ssrc2_ = 0;
    cache_track0_ = cache_track1_ = cache_track2_ = NULL;

    // TODO: FIXME: Match by label?
    if (desc && desc->audio_track_desc_ && audio_tracks_.size() == 1) {
        if (!audio_tracks_.empty()) {
            uint32_t ssrc = desc->audio_track_desc_->ssrc_;
            ISrsRtspSendTrack *track = audio_tracks_.begin()->second;

            if (track->track_desc()->media_->pt_of_publisher_ != desc->audio_track_desc_->media_->pt_) {
                track->track_desc()->media_->pt_of_publisher_ = desc->audio_track_desc_->media_->pt_;
            }

            if (desc->audio_track_desc_->red_ && track->track_desc()->red_ &&
                track->track_desc()->red_->pt_of_publisher_ != desc->audio_track_desc_->red_->pt_) {
                track->track_desc()->red_->pt_of_publisher_ = desc->audio_track_desc_->red_->pt_;
            }

            audio_tracks_.clear();
            audio_tracks_.insert(make_pair(ssrc, track));
        }
    }

    // TODO: FIXME: Match by label?
    if (desc && desc->video_track_descs_.size() == 1) {
        if (!video_tracks_.empty()) {
            SrsRtcTrackDescription *vdesc = desc->video_track_descs_.at(0);
            uint32_t ssrc = vdesc->ssrc_;
            ISrsRtspSendTrack *track = video_tracks_.begin()->second;

            if (track->track_desc()->media_->pt_of_publisher_ != vdesc->media_->pt_) {
                track->track_desc()->media_->pt_of_publisher_ = vdesc->media_->pt_;
            }

            if (vdesc->red_ && track->track_desc()->red_ &&
                track->track_desc()->red_->pt_of_publisher_ != vdesc->red_->pt_) {
                track->track_desc()->red_->pt_of_publisher_ = vdesc->red_->pt_;
            }

            video_tracks_.clear();
            video_tracks_.insert(make_pair(ssrc, track));
        }
    }
}

const SrsContextId &SrsRtspPlayStream::context_id()
{
    return cid_;
}

srs_error_t SrsRtspPlayStream::start()
{
    srs_error_t err = srs_success;

    if (is_started) {
        return err;
    }

    srs_freep(trd_);
    trd_ = app_factory_->create_coroutine("rtsp_sender", this, cid_);

    if ((err = trd_->start()) != srs_success) {
        return srs_error_wrap(err, "rtsp_sender");
    }

    is_started = true;

    return err;
}

void SrsRtspPlayStream::stop()
{
    if (trd_) {
        trd_->stop();
    }
}

srs_error_t SrsRtspPlayStream::cycle()
{
    srs_error_t err = do_cycle();

    bool stopped = srs_error_code(err) == ERROR_THREAD_INTERRUPED;
    if (err != srs_success && !stopped) {
        srs_warn("RTSP: close player, err: %s", srs_error_desc(err).c_str());
        session_->expire();
    }

    return err;
}

srs_error_t SrsRtspPlayStream::do_cycle()
{
    srs_error_t err = srs_success;

    SrsSharedPtr<SrsRtspSource> &source = source_;
    srs_assert(source.get());

    SrsRtspConsumer *consumer_raw = NULL;
    if ((err = source->create_consumer(consumer_raw)) != srs_success) {
        return srs_error_wrap(err, "create consumer, source=%s", req_->get_stream_url().c_str());
    }

    srs_assert(consumer_raw);
    SrsUniquePtr<SrsRtspConsumer> consumer(consumer_raw);

    consumer->set_handler(this);

    // TODO: FIXME: Dumps the SPS/PPS from gop cache, without other frames.
    if ((err = source->consumer_dumps(consumer.get())) != srs_success) {
        return srs_error_wrap(err, "dumps consumer, url=%s", req_->get_stream_url().c_str());
    }

    // TODO: FIXME: Add cost in ms.
    SrsContextId cid = source->source_id();
    srs_trace("RTSP: start play url=%s, source_id=%s/%s", req_->get_stream_url().c_str(),
              cid.c_str(), source->pre_source_id().c_str());

    SrsUniquePtr<SrsErrorPithyPrint> epp(new SrsErrorPithyPrint());

    // For RTSP, donot use merged write: the consumer wakes when it holds more than mw_msgs packets, so 0 sends each
    // packet at once.
    int mw_msgs = 0;
    while (true) {
        if ((err = trd_->pull()) != srs_success) {
            return srs_error_wrap(err, "RTSP sender thread");
        }

        SrsRtpPacket *pkt = NULL;
        consumer->dump_packet(&pkt);
        if (!pkt) {
            // TODO: FIXME: We should check the quit event.
            consumer->wait(mw_msgs);
            continue;
        }

        err = send_packet(pkt);
        srs_freep(pkt);

        if (srs_is_client_gracefully_close(err) || srs_error_code(err) == ERROR_SOCKET_TIMEOUT) {
            return srs_error_wrap(err, "send packet");
        }

        if (err != srs_success) {
            uint32_t nn = 0;
            if (epp->can_print(err, &nn)) {
                srs_warn("play send packets=%u, nn=%u/%u, err: %s", 1, epp->nn_count_, nn, srs_error_desc(err).c_str());
            }
            srs_freep(err);
        }
    }
}

srs_error_t SrsRtspPlayStream::send_packet(SrsRtpPacket *&pkt)
{
    srs_error_t err = srs_success;

    uint32_t ssrc = pkt->header_.get_ssrc();

    ISrsRtspSendTrack *track = NULL;
    if (cache_ssrc0_ == ssrc) {
        track = cache_track0_;
    } else if (cache_ssrc1_ == ssrc) {
        track = cache_track1_;
    } else if (cache_ssrc2_ == ssrc) {
        track = cache_track2_;
    }

    if (!track) {
        if (pkt->is_audio()) {
            map<uint32_t, ISrsRtspSendTrack *>::iterator it = audio_tracks_.find(ssrc);
            if (it != audio_tracks_.end()) {
                track = it->second;
            }
        } else {
            map<uint32_t, ISrsRtspSendTrack *>::iterator it = video_tracks_.find(ssrc);
            if (it != video_tracks_.end()) {
                track = it->second;
            }
        }

        if (track && !cache_ssrc2_) {
            if (!cache_ssrc0_) {
                cache_ssrc0_ = ssrc;
                cache_track0_ = track;
            } else if (!cache_ssrc1_) {
                cache_ssrc1_ = ssrc;
                cache_track1_ = track;
            } else if (!cache_ssrc2_) {
                cache_ssrc2_ = ssrc;
                cache_track2_ = track;
            }
        }
    }

    if (!track) {
        srs_warn("RTSP: Drop for ssrc %u not found", ssrc);
        return err;
    }

    if ((err = track->on_rtp(pkt)) != srs_success) {
        return srs_error_wrap(err, "audio track, SSRC=%u, SEQ=%u", ssrc, pkt->header_.get_sequence());
    }

    return err;
}

void SrsRtspPlayStream::set_all_tracks_status(bool status)
{
    std::ostringstream merged_log;

    if (true) {
        std::map<uint32_t, ISrsRtspSendTrack *>::iterator it;
        for (it = video_tracks_.begin(); it != video_tracks_.end(); ++it) {
            ISrsRtspSendTrack *track = it->second;

            bool previous = track->set_track_status(status);
            merged_log << "{track: " << track->get_track_id() << ", is_active: " << previous << "=>" << status << "},";
        }
    }

    if (true) {
        std::map<uint32_t, ISrsRtspSendTrack *>::iterator it;
        for (it = audio_tracks_.begin(); it != audio_tracks_.end(); ++it) {
            ISrsRtspSendTrack *track = it->second;

            bool previous = track->set_track_status(status);
            merged_log << "{track: " << track->get_track_id() << ", is_active: " << previous << "=>" << status << "},";
        }
    }

    srs_trace("RTSP: Init tracks %s ok", merged_log.str().c_str());
}

ISrsRtspConnection::ISrsRtspConnection()
{
}

ISrsRtspConnection::~ISrsRtspConnection()
{
}

SrsRtspConnection::SrsRtspConnection(ISrsProtocolReadWriter *skt, std::string cip, int port)
{
    owner_coroutine_ = NULL;

    request_ = new SrsRequest();
    request_->ip_ = cip;
    ip_ = cip;
    port_ = port;
    rtsp_ = new SrsRtspStack(skt);
    rand_ = new SrsRand();

    skt_ = skt;
    write_lock_ = srs_mutex_new();
    source_ = NULL;
    player_ = NULL;
    on_play_passed_ = false;
    request_timeout_ = SRS_RTSP_REQUEST_TIMEOUT;

    cache_iov_ = new iovec();
    cache_iov_->iov_base = new char[kRtpPacketSize];
    cache_iov_->iov_len = kRtpPacketSize;
    cache_buffer_ = new SrsBuffer((char *)cache_iov_->iov_base, kRtpPacketSize);

    delta_ = new SrsEphemeralDelta();
    security_ = new SrsEnhancedSecurity();

    stat_ = _srs_stat;
    config_ = _srs_config;
    rtsp_sources_ = _srs_rtsp_sources;
    hooks_ = _srs_hooks;
    context_ = _srs_context;
}

void SrsRtspConnection::assemble()
{
    cid_ = context_->generate_id();
    context_->set_id(cid_);
}

SrsRtspConnection::~SrsRtspConnection()
{
    srs_freep(request_);
    srs_freep(rtsp_);
    srs_freep(rand_);

    for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = tracks_.begin(); it != tracks_.end(); ++it) {
        srs_freep(it->second);
    }
    tracks_.clear();

    for (std::map<uint32_t, ISrsStreamWriter *>::iterator it = networks_.begin(); it != networks_.end(); ++it) {
        srs_freep(it->second);
    }
    networks_.clear();

    srs_freep(delta_);
    srs_freep(security_);
    srs_freep(player_);

    if (true) {
        char *iov_base = (char *)cache_iov_->iov_base;
        srs_freepa(iov_base);
        srs_freep(cache_iov_);
    }
    srs_freep(cache_buffer_);

    srs_mutex_destroy(write_lock_);

    // The connection owns the client's socket, which the stack and the TCP networks only borrow, so
    // free it after them; this closes the TCP connection.
    srs_freep(skt_);

    stat_ = NULL;
    config_ = NULL;
    rtsp_sources_ = NULL;
    hooks_ = NULL;
    context_ = NULL;
}

void SrsRtspConnection::setup_owner(ISrsInterruptable *owner_coroutine)
{
    owner_coroutine_ = owner_coroutine;
}

srs_error_t SrsRtspConnection::do_send_packet(SrsRtpPacket *pkt)
{
    srs_error_t err = srs_success;

    uint32_t ssrc = pkt->header_.get_ssrc();
    // Look up without inserting: this runs for every RTP packet, and operator[] would default-insert
    // a NULL entry on each miss.
    std::map<uint32_t, ISrsStreamWriter *>::iterator it = networks_.find(ssrc);
    ISrsStreamWriter *network = (it == networks_.end()) ? NULL : it->second;
    if (!network) {
        return srs_error_new(ERROR_RTSP_NO_TRACK, "network not found for ssrc: %u", ssrc);
    }

    iovec *iov = cache_iov_;
    cache_buffer_->skip(-1 * cache_buffer_->pos());

    if (true) {
        if ((err = pkt->encode(cache_buffer_)) != srs_success) {
            return srs_error_wrap(err, "encode packet");
        }
        iov->iov_len = cache_buffer_->pos();
    }

    SrsLocker(&write_lock_);

    ssize_t write = 0;
    if ((err = network->write(iov->iov_base, iov->iov_len, &write)) != srs_success) {
        return srs_error_wrap(err, "send rtp packet");
    }

    delta_->add_delta(0, write);

    return err;
}

ISrsKbpsDelta *SrsRtspConnection::delta()
{
    return delta_;
}

std::string SrsRtspConnection::desc()
{
    return "Rtsp";
}

const SrsContextId &SrsRtspConnection::get_id()
{
    return cid_;
}

std::string SrsRtspConnection::remote_ip()
{
    return ip_;
}

void SrsRtspConnection::expire()
{
    if (owner_coroutine_)
        owner_coroutine_->interrupt();
}

srs_error_t SrsRtspConnection::cycle()
{
    srs_error_t err = srs_success;

    err = do_cycle();

    stat_->kbps_add_delta(get_id().c_str(), delta());

    do_teardown();

    if (err == srs_success) {
        srs_trace("RTSP: client finished.");
        return err;
    }

    if (srs_error_code(err) == ERROR_SUCCESS) {
        srs_trace("RTSP: client finished%s.", srs_error_summary(err).c_str());
        srs_freep(err);
        return err;
    }

    // TODO: FIXME: Only reset the error when client closed it.
    if (srs_is_client_gracefully_close(err)) {
        srs_warn("RTSP: client disconnect peer. ret=%d", srs_error_code(err));
    } else if (srs_is_server_gracefully_close(err)) {
        srs_warn("RTSP: server disconnect. ret=%d", srs_error_code(err));
    } else {
        srs_error("RTSP: serve error %s", srs_error_desc(err).c_str());
    }

    srs_freep(err);
    return srs_success;
}

void SrsRtspConnection::on_executor_done(ISrsInterruptable *executor)
{
    owner_coroutine_ = NULL;
}

srs_error_t SrsRtspConnection::do_cycle()
{
    srs_error_t err = srs_success;
    srs_trace("RTSP: client ip=%s, port=%d", ip_.c_str(), port_);

    skt_->set_send_timeout(SRS_RTSP_SEND_TIMEOUT);

    while (true) {
        if ((err = owner_coroutine_->pull()) != srs_success) {
            return srs_error_wrap(err, "rtsp cycle");
        }

        skt_->set_recv_timeout(player_ ? SRS_UTIME_NO_TIMEOUT : request_timeout_);

        SrsRtspRequest *req_raw = NULL;
        if ((err = rtsp_->recv_message(&req_raw)) != srs_success) {
            return srs_error_wrap(err, "recv message");
        }

        if ((err = on_rtsp_request(req_raw)) != srs_success) {
            return srs_error_wrap(err, "on rtsp request");
        }
    }

    return err;
}

srs_error_t SrsRtspConnection::on_rtsp_request(SrsRtspRequest *req_raw)
{
    srs_error_t err = srs_success;

    SrsUniquePtr<SrsRtspRequest> req(req_raw);

    if (req->is_options()) {
        srs_trace("RTSP: OPTIONS cseq=%ld, url=%s, client=%s:%d", req->seq_, req->uri_.c_str(), ip_.c_str(), port_);
        SrsUniquePtr<SrsRtspOptionsResponse> res(new SrsRtspOptionsResponse((int)req->seq_));
        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response option");
        }
    } else if (req->is_describe()) {
        if (session_id_.empty()) {
            session_id_ = rand_->gen_str(8);
        }

        // DESCRIBE asks on_play again, maybe of another stream, so it is not valid while a player
        // plays (RFC 2326, 455 Method Not Valid in This State): it would end the play's hooks and
        // stats while the player sends on. A TEARDOWN ends the play first.
        if (player_) {
            SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
            res->status_ = SRS_CONSTS_RTSP_MethodNotValidInThisState;
            res->session_ = session_id_;
            if ((err = send_response(res.get())) != srs_success) {
                return srs_error_wrap(err, "response describe");
            }
            srs_warn("RTSP: DESCRIBE cseq=%ld while playing, session=%s", req->seq_, session_id_.c_str());
            return err;
        }

        SrsUniquePtr<SrsRtspDescribeResponse> res(new SrsRtspDescribeResponse((int)req->seq_));
        res->session_ = session_id_;

        std::string sdp;
        if ((err = do_describe(req.get(), sdp)) != srs_success) {
            res->status_ = SRS_CONSTS_RTSP_InternalServerError;
            if (srs_error_code(err) == ERROR_RTSP_NO_TRACK) {
                res->status_ = SRS_CONSTS_RTSP_NotFound;
            } else if (srs_error_code(err) == ERROR_SYSTEM_SECURITY_DENY) {
                res->status_ = SRS_CONSTS_RTSP_Forbidden;
            } else if (srs_error_code(err) == ERROR_SYSTEM_AUTH) {
                res->status_ = SRS_CONSTS_RTSP_Unauthorized;
            }
            srs_warn("RTSP: DESCRIBE failed: %s", srs_error_desc(err).c_str());
            srs_freep(err);
        }

        res->sdp_ = sdp;
        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response describe");
        }

        std::string local_sdp_escaped = srs_strings_replace(sdp.c_str(), "\r\n", "\\r\\n");
        srs_trace("RTSP: DESCRIBE cseq=%ld, session=%s, sdp: %s", req->seq_, session_id_.c_str(), local_sdp_escaped.c_str());
    } else if (req->is_setup()) {
        // The player sends on another coroutine, which yields inside the writer of a track when the
        // client reads slowly, so a SETUP that replaces that writer is not valid while a player plays
        // (RFC 2326, 455 Method Not Valid in This State). A TEARDOWN ends the play first.
        if (player_) {
            SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
            res->status_ = SRS_CONSTS_RTSP_MethodNotValidInThisState;
            res->session_ = session_id_;
            if ((err = send_response(res.get())) != srs_success) {
                return srs_error_wrap(err, "response setup");
            }
            srs_warn("RTSP: SETUP cseq=%ld while playing, session=%s", req->seq_, session_id_.c_str());
            return err;
        }

        // The parser leaves the transport NULL when a client sends no Transport header. An assert
        // would end the server, and every session with it, on input any client can send.
        if (!req->transport_) {
            SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
            res->status_ = SRS_CONSTS_RTSP_BadRequest;
            res->session_ = session_id_;
            if ((err = send_response(res.get())) != srs_success) {
                return srs_error_wrap(err, "response setup");
            }
            srs_warn("RTSP: SETUP cseq=%ld without transport, session=%s", req->seq_, session_id_.c_str());
            return err;
        }

        SrsUniquePtr<SrsRtspSetupResponse> res(new SrsRtspSetupResponse((int)req->seq_));
        res->session_ = session_id_;

        uint32_t ssrc = 0;
        if ((err = do_setup(req.get(), &ssrc)) != srs_success) {
            if (srs_error_code(err) == ERROR_RTSP_TRANSPORT_NOT_SUPPORTED) {
                res->status_ = SRS_CONSTS_RTSP_UnsupportedTransport;
                srs_warn("RTSP: SETUP failed: %s", srs_error_summary(err).c_str());
            } else {
                res->status_ = SRS_CONSTS_RTSP_InternalServerError;
                srs_warn("RTSP: SETUP failed: %s", srs_error_desc(err).c_str());
            }
            srs_freep(err);
        }

        res->transport_->copy(req->transport_);
        res->session_ = session_id_;
        res->ssrc_ = srs_strconv_format_int(ssrc);
        res->client_port_min_ = req->transport_->client_port_min_;
        res->client_port_max_ = req->transport_->client_port_max_;
        // TODO: FIXME: listen local port
        res->local_port_min_ = 0;
        res->local_port_max_ = 0;
        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response setup");
        }
        srs_trace("RTSP: SETUP cseq=%ld, session=%s, transport=%s/%s/%s, ssrc=%u, client_port=%d-%d",
                  req->seq_, session_id_.c_str(), req->transport_->transport_.c_str(), req->transport_->profile_.c_str(),
                  req->transport_->lower_transport_.c_str(), ssrc, req->transport_->client_port_min_, req->transport_->client_port_max_);
    } else if (req->is_play()) {
        SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
        res->session_ = session_id_;

        // PLAY is valid only once a track is set up (RFC 2326, 455 Method Not Valid in This State).
        // Without one, the player would have nothing to send on.
        if (!has_setup_track()) {
            res->status_ = SRS_CONSTS_RTSP_MethodNotValidInThisState;
            if ((err = send_response(res.get())) != srs_success) {
                return srs_error_wrap(err, "response play");
            }
            srs_warn("RTSP: PLAY cseq=%ld without SETUP, session=%s", req->seq_, session_id_.c_str());
            return err;
        }

        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response record");
        }

        if ((err = do_play(req.get(), this)) != srs_success) {
            return srs_error_wrap(err, "prepare play");
        }
        srs_trace("RTSP: PLAY cseq=%ld, session=%s, streaming started", req->seq_, session_id_.c_str());
    } else if (req->is_teardown()) {
        SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
        res->session_ = session_id_;
        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response teardown");
        }

        if ((err = do_teardown()) != srs_success) {
            return srs_error_wrap(err, "teardown");
        }
        srs_trace("RTSP: TEARDOWN cseq=%ld, session=%s, streaming stopped", req->seq_, session_id_.c_str());
    } else {
        // Answer a method SRS doesn't serve, such as the GET_PARAMETER keep-alive, with 501 Not
        // Implemented (RFC 2326), or the client waits for an answer until its timeout.
        SrsUniquePtr<SrsRtspResponse> res(new SrsRtspResponse((int)req->seq_));
        res->status_ = SRS_CONSTS_RTSP_NotImplemented;
        res->session_ = session_id_;
        if ((err = send_response(res.get())) != srs_success) {
            return srs_error_wrap(err, "response %s", req->method_.c_str());
        }
        srs_warn("RTSP: %s cseq=%ld not implemented, session=%s", req->method_.c_str(), req->seq_, session_id_.c_str());
    }

    return err;
}

srs_error_t SrsRtspConnection::send_response(SrsRtspResponse *res)
{
    srs_error_t err = srs_success;

    if (srs_mutex_lock(write_lock_) != 0) {
        return srs_error_new(ERROR_THREAD_INTERRUPED, "wait for write lock");
    }

    err = rtsp_->send_message(res);
    srs_mutex_unlock(write_lock_);

    return err;
}

srs_error_t SrsRtspConnection::do_describe(SrsRtspRequest *req, std::string &sdp)
{
    srs_error_t err = srs_success;

    // Each DESCRIBE asks on_play again, maybe of another stream, so stop the play of the last one
    // first: each on_play gets its on_stop, while request_ still names its stream. A client with no
    // player leaves the stats with it, for this DESCRIBE adds it again, maybe to another stream.
    http_hooks_on_stop();
    if (!player_) {
        stat_->on_disconnect(cid_.c_str(), srs_success);
    }

    // Each DESCRIBE rebuilds the track set from the source, so drop the previous one first, before
    // anything can fail: a DESCRIBE that fails, such as one on_play refuses, leaves no track of the
    // last stream to SETUP or PLAY. The track ids restart at 0 below, so a stale entry would also
    // collide on that id in get_ssrc_by_stream_id() and bind SETUP to an SSRC no longer published.
    for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = tracks_.begin(); it != tracks_.end(); ++it) {
        SrsRtcTrackDescription *track = it->second;
        srs_freep(track);
    }
    tracks_.clear();

    srs_net_url_parse_rtmp_url(req->uri_, request_->tcUrl_, request_->stream_);

    srs_net_url_parse_tcurl(request_->tcUrl_, request_->schema_, request_->host_, request_->vhost_,
                            request_->app_, request_->stream_, request_->port_, request_->param_);

    SrsConfDirective *parsed_vhost = config_->get_vhost(request_->vhost_);
    if (parsed_vhost) {
        request_->vhost_ = parsed_vhost->arg0();
    }

    if ((err = security_->check(SrsRtspConnPlay, ip_, request_)) != srs_success) {
        return srs_error_wrap(err, "RTSP: security check");
    }

    // The hooks depend on the stat of the client. The client stays until it leaves, at TEARDOWN or
    // the end of the connection; the player PLAY makes is this client.
    if ((err = stat_->on_client(cid_.c_str(), request_, this, SrsRtspConnPlay)) != srs_success) {
        return srs_error_wrap(err, "RTSP: stat client");
    }

    // Transform to ERROR_SYSTEM_AUTH, so that DESCRIBE answers 401 instead of 500, see
    // on_rtsp_request(). A refused viewer is not a server fault, and it leaves the stats, for it
    // will not play.
    if ((err = http_hooks_on_play(request_)) != srs_success) {
        stat_->on_disconnect(cid_.c_str(), err);
        return srs_error_transform(ERROR_SYSTEM_AUTH, err, "RTSP: http_hooks_on_play");
    }
    on_play_passed_ = true;

    if ((err = rtsp_sources_->fetch_or_create(request_, source_)) != srs_success) {
        return srs_error_wrap(err, "create source");
    }

    SrsSdp local_sdp;
    local_sdp.version_ = "0";
    local_sdp.username_ = "SRS RTSP Server";
    local_sdp.session_id_ = "0";
    local_sdp.session_version_ = "0";
    local_sdp.nettype_ = "IN";
    local_sdp.addrtype_ = "IP4";
    local_sdp.unicast_address_ = "0.0.0.0";
    local_sdp.session_name_ = "Play";
    local_sdp.control_ = req->uri_;
    local_sdp.ice_lite_ = ""; // No a=ice-lite line.

    uint32_t track_id = 0;
    SrsRtcTrackDescription *audio_desc = source_->audio_desc();
    if (audio_desc) {
        SrsRtcTrackDescription *audio_track_desc = audio_desc->copy();
        audio_track_desc->id_ = srs_strconv_format_int(track_id);
        tracks_.insert(std::make_pair(audio_track_desc->ssrc_, audio_track_desc));

        SrsMediaDesc media_audio("audio");
        media_audio.port_ = 0;           // Port 0 indicates no UDP transport available
        media_audio.protos_ = "RTP/AVP"; // MUST be RTP/AVP
        media_audio.control_ = req->uri_ + "/trackID=" + srs_strconv_format_int(track_id);
        media_audio.recvonly_ = true;
        media_audio.rtcp_mux_ = true;

        media_audio.payload_types_.push_back(SrsMediaPayloadType(audio_track_desc->media_->pt_));
        SrsMediaPayloadType &ps_audio = media_audio.payload_types_.at(0);
        ps_audio.encoding_name_ = audio_track_desc->media_->name_;
        ps_audio.clock_rate_ = audio_track_desc->media_->sample_;

        SrsAudioPayload *ap = dynamic_cast<SrsAudioPayload *>(audio_track_desc->media_);
        if (ap) {
            ps_audio.encoding_param_ = srs_strconv_format_int(ap->channel_);

            if (ap->name_ == "MPEG4-GENERIC" && !ap->aac_config_hex_.empty()) {
                // streamtype=5 - Mandatory (indicates audio stream)
                // mode=AAC-hbr - Mandatory (AAC High Bit Rate mode)
                // sizelength=13 - Mandatory, defaults to 13 bits for AAC
                // indexlength=3 - Mandatory, defaults to 3 bits
                // profile-level-id=1 - Optional, defaults to 1 (AAC Main Profile)
                // indexdeltalength=3 - Optional, defaults to 3 bits
                ps_audio.format_specific_param_ = "streamtype=5;mode=AAC-hbr;sizelength=13;indexlength=3";
                ps_audio.format_specific_param_ += ";config=" + ap->aac_config_hex_;
                srs_trace("RTSP: Added AAC fmtp: %s", ps_audio.format_specific_param_.c_str());
            }
        }

        local_sdp.media_descs_.push_back(media_audio);
        track_id++;
    }

    SrsRtcTrackDescription *video_desc = source_->video_desc();
    if (video_desc) {
        SrsRtcTrackDescription *video_track_desc = video_desc->copy();
        video_track_desc->id_ = srs_strconv_format_int(track_id);
        tracks_.insert(std::make_pair(video_track_desc->ssrc_, video_track_desc));

        SrsMediaDesc media_video("video");
        media_video.port_ = 0;           // Port 0 indicates no UDP transport available
        media_video.protos_ = "RTP/AVP"; // MUST be RTP/AVP
        media_video.control_ = req->uri_ + "/trackID=" + srs_strconv_format_int(track_id);
        media_video.recvonly_ = true;
        media_video.rtcp_mux_ = true;

        media_video.payload_types_.push_back(SrsMediaPayloadType(video_track_desc->media_->pt_));
        SrsMediaPayloadType &ps_video = media_video.payload_types_.at(0);
        ps_video.encoding_name_ = video_track_desc->media_->name_;
        ps_video.clock_rate_ = video_track_desc->media_->sample_;

        local_sdp.media_descs_.push_back(media_video);
        track_id++;
    }

    // Free the network a SETUP gave a track this DESCRIBE dropped, such as the old SSRC of a
    // publisher that came back with a new one; a track it still has keeps its network.
    for (std::map<uint32_t, ISrsStreamWriter *>::iterator it = networks_.begin(); it != networks_.end();) {
        uint32_t ssrc = it->first;
        ISrsStreamWriter *network = it->second;
        if (tracks_.find(ssrc) != tracks_.end()) {
            ++it;
            continue;
        }
        srs_freep(network);
        networks_.erase(it++);
    }

    if (track_id == 0) {
        return srs_error_new(ERROR_RTSP_NO_TRACK, "no track found");
    }

    std::ostringstream ss;
    if ((err = local_sdp.encode(ss)) != srs_success) {
        return srs_error_wrap(err, "encode sdp");
    }

    sdp = ss.str();
    return srs_success;
}

srs_error_t SrsRtspConnection::do_setup(SrsRtspRequest *req, uint32_t *pssrc)
{
    srs_error_t err = srs_success;

    uint32_t ssrc = 0;
    if ((err = get_ssrc_by_stream_id(req->stream_id_, &ssrc)) != srs_success) {
        return srs_error_wrap(err, "get ssrc by stream_id");
    }

    // TCP only: it passes firewalls and NAT, and needs no UDP port allocation.
    if (req->transport_->lower_transport_ != "TCP") {
        return srs_error_new(ERROR_RTSP_TRANSPORT_NOT_SUPPORTED,
                             "UDP transport not supported, only TCP/interleaved mode is supported");
    }

    // A client may re-SETUP a track, for instance to move it to another interleaved channel. The
    // writer installed by the previous SETUP is owned here, so free it before taking the new one.
    SrsRtspTcpNetwork *network = new SrsRtspTcpNetwork(skt_, req->transport_->interleaved_min_);
    ISrsStreamWriter *&slot = networks_[ssrc];
    srs_freep(slot);
    networks_[ssrc] = network;

    *pssrc = ssrc;

    return srs_success;
}

srs_error_t SrsRtspConnection::do_play(SrsRtspRequest *req, SrsRtspConnection *conn)
{
    srs_error_t err = srs_success;

    srs_freep(player_);
    player_ = new SrsRtspPlayStream(conn, cid_);

    if ((err = player_->initialize(request_, tracks_)) != srs_success) {
        srs_freep(player_);
        return srs_error_wrap(err, "SrsRtspPlayStream init");
    }
    player_->set_all_tracks_status(true);
    if ((err = player_->start()) != srs_success) {
        return srs_error_wrap(err, "start play");
    }

    srs_trace("RTSP: Subscriber url=%s established", req->uri_.c_str());

    return err;
}

srs_error_t SrsRtspConnection::do_teardown()
{
    // Stop the player first, so it sends nothing after its on_stop, but free it after, so the
    // on_stop still counts it in the stream's clients, as every other player's does.
    if (player_) {
        player_->stop();
    }

    // If the player interrupts this coroutine while it is not waiting, ST keeps the interrupt and fails the
    // next wait, which is the on_stop hook. Sleep to take the interrupt here, or the hook is lost.
    srs_usleep(0);

    // A TEARDOWN, or the end of the connection: the client closed it, or SRS dropped it.
    http_hooks_on_stop();

    // The player leaves the stats when freed; a client that never played leaves them here.
    srs_freep(player_);
    stat_->on_disconnect(cid_.c_str(), srs_success);

    // TEARDOWN ends the session (RFC 2326), so its tracks and their networks go with the player: a
    // PLAY after it is not valid until a new DESCRIBE and SETUP, which ask on_play again.
    for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = tracks_.begin(); it != tracks_.end(); ++it) {
        SrsRtcTrackDescription *track = it->second;
        srs_freep(track);
    }
    tracks_.clear();

    for (std::map<uint32_t, ISrsStreamWriter *>::iterator it = networks_.begin(); it != networks_.end(); ++it) {
        ISrsStreamWriter *network = it->second;
        srs_freep(network);
    }
    networks_.clear();

    return srs_success;
}

srs_error_t SrsRtspConnection::http_hooks_on_play(ISrsRequest *req)
{
    srs_error_t err = srs_success;

    if (!config_->get_vhost_http_hooks_enabled(req->vhost_)) {
        return err;
    }

    // The hooks switch coroutines, during which the directive may be freed, so copy its URLs first.
    // @see https://github.com/ossrs/srs/issues/475
    std::vector<std::string> hooks;

    if (true) {
        SrsConfDirective *conf = config_->get_vhost_on_play(req->vhost_);

        if (!conf) {
            return err;
        }

        hooks = conf->args_;
    }

    for (int i = 0; i < (int)hooks.size(); i++) {
        std::string url = hooks.at(i);
        if ((err = hooks_->on_play(url, req, SrsRtspConnPlay)) != srs_success) {
            return srs_error_wrap(err, "on_play %s", url.c_str());
        }
    }

    return err;
}

void SrsRtspConnection::http_hooks_on_stop()
{
    if (!on_play_passed_) {
        return;
    }
    on_play_passed_ = false;

    ISrsRequest *req = request_;
    if (!config_->get_vhost_http_hooks_enabled(req->vhost_)) {
        return;
    }

    // The hooks switch context, so copy the URLs, for a reload may free the directive.
    std::vector<std::string> hooks;

    if (true) {
        SrsConfDirective *conf = config_->get_vhost_on_stop(req->vhost_);

        if (!conf) {
            return;
        }

        hooks = conf->args_;
    }

    SrsStatisticStreamSnapshot stream(stat_, req);
    for (int i = 0; i < (int)hooks.size(); i++) {
        std::string url = hooks.at(i);
        hooks_->on_stop(url, req, SrsRtspConnPlay, stream);
    }
}

srs_error_t SrsRtspConnection::get_ssrc_by_stream_id(uint32_t stream_id, uint32_t *ssrc)
{
    for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = tracks_.begin(); it != tracks_.end(); ++it) {
        if (it->second->id_ == srs_strconv_format_int(stream_id)) {
            *ssrc = it->second->ssrc_;
            return srs_success;
        }
    }
    return srs_error_new(ERROR_RTSP_NO_TRACK, "track not found for stream_id: %u", stream_id);
}

bool SrsRtspConnection::has_setup_track()
{
    for (std::map<uint32_t, SrsRtcTrackDescription *>::iterator it = tracks_.begin(); it != tracks_.end(); ++it) {
        if (networks_.find(it->first) != networks_.end()) {
            return true;
        }
    }
    return false;
}

SrsRtspTcpNetwork::SrsRtspTcpNetwork(ISrsProtocolReadWriter *skt, int ch) : skt_(skt), channel_(ch)
{
}

SrsRtspTcpNetwork::~SrsRtspTcpNetwork()
{
}

srs_error_t SrsRtspTcpNetwork::write(void *buf, size_t size, ssize_t *nwrite)
{
    srs_error_t err = srs_success;

    srs_assert(size <= 65535);

    const int kRtpTcpPacketHeaderSize = 4;
    char header[kRtpTcpPacketHeaderSize];

    SrsBuffer hb(header, kRtpTcpPacketHeaderSize);
    hb.write_1bytes(0x24); // Magic byte '$'
    hb.write_1bytes(uint8_t(channel_));
    hb.write_2bytes(uint16_t(size));

    if ((err = skt_->write(header, kRtpTcpPacketHeaderSize, NULL)) != srs_success) {
        return srs_error_wrap(err, "RTSP tcp write len(%d)", size);
    }

    if ((err = skt_->write(buf, size, nwrite)) != srs_success) {
        return srs_error_wrap(err, "RTSP send rtp packet");
    }

    *nwrite += kRtpTcpPacketHeaderSize;

    return err;
}
