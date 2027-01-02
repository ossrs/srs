//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_app_forward.hpp>

#include <stdlib.h>
#include <string.h>

using namespace std;

#include <srs_app_config.hpp>
#include <srs_app_factory.hpp>
#include <srs_app_rtmp_conn.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_app_st.hpp>
#include <srs_app_statistic.hpp>
#include <srs_app_utility.hpp>
#include <srs_core_autofree.hpp>
#include <srs_kernel_codec.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_kbps.hpp>
#include <srs_kernel_log.hpp>
#include <srs_kernel_pithy_print.hpp>
#include <srs_kernel_utility.hpp>
#include <srs_protocol_amf0.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_protocol_utility.hpp>

ISrsForwarder::ISrsForwarder()
{
}

ISrsForwarder::~ISrsForwarder()
{
}

SrsForwarder::SrsForwarder(ISrsOriginHub *h, ISrsRequest *req)
{
    hub_ = h;

    SrsRand rand;
    id_ = "fwd-" + rand.gen_str(7);

    req_ = NULL;
    stream_req_ = req->copy();
    metadata_ = sh_video_ = sh_audio_ = NULL;
    wait_keyframe_ = false;

    sdk_ = NULL;
    trd_ = new SrsDummyCoroutine();
    queue_ = new SrsMessageQueue();
    jitter_ = new SrsRtmpJitter();

    app_factory_ = _srs_app_factory;
    config_ = _srs_config;
    stat_ = _srs_stat;
}

SrsForwarder::~SrsForwarder()
{
    srs_freep(sdk_);
    srs_freep(trd_);
    srs_freep(queue_);
    srs_freep(jitter_);

    srs_freep(metadata_);
    srs_freep(sh_video_);
    srs_freep(sh_audio_);

    srs_freep(req_);
    srs_freep(stream_req_);

    app_factory_ = NULL;
    config_ = NULL;
    stat_ = NULL;
}

srs_error_t SrsForwarder::initialize(ISrsRequest *r, string ep)
{
    srs_error_t err = srs_success;

    req_ = r->copy();

    ep_forward_ = ep;

    if (ep_forward_.find("rtmps://") != string::npos) {
        return srs_error_new(ERROR_NOT_SUPPORTED, "forward does not support RTMPS destination=%s", ep_forward_.c_str());
    }

    source_cid_ = _srs_context->get_id();

    return err;
}

void SrsForwarder::set_queue_size(srs_utime_t queue_size)
{
    queue_->set_queue_size(queue_size);
}

srs_error_t SrsForwarder::on_publish()
{
    srs_error_t err = srs_success;

    stat_->on_forward_start(id_, stream_req_, destination_url());

    srs_freep(trd_);
    trd_ = new SrsSTCoroutine("forward", this);
    if ((err = trd_->start()) != srs_success) {
        return srs_error_wrap(err, "start thread");
    }

    return err;
}

void SrsForwarder::on_unpublish()
{
    trd_->stop();
    if (sdk_)
        sdk_->close();

    stat_->on_forward_stop(id_);
}

srs_error_t SrsForwarder::on_meta_data(SrsMediaPacket *shared_metadata)
{
    srs_error_t err = srs_success;

    SrsMediaPacket *metadata = shared_metadata->copy();

    // TODO: FIXME: config the jitter of Forwarder.
    if ((err = jitter_->correct(metadata, SrsRtmpJitterAlgorithmOFF)) != srs_success) {
        return srs_error_wrap(err, "jitter");
    }

    srs_freep(metadata_);
    metadata_ = metadata->copy();

    if ((err = enqueue(metadata)) != srs_success) {
        return srs_error_wrap(err, "enqueue metadata");
    }

    return err;
}

srs_error_t SrsForwarder::on_audio(SrsMediaPacket *shared_audio)
{
    srs_error_t err = srs_success;

    SrsMediaPacket *msg = shared_audio->copy();

    // TODO: FIXME: config the jitter of Forwarder.
    if ((err = jitter_->correct(msg, SrsRtmpJitterAlgorithmOFF)) != srs_success) {
        return srs_error_wrap(err, "jitter");
    }

    if (SrsFlvAudio::sh(msg->payload(), msg->size())) {
        srs_freep(sh_audio_);
        sh_audio_ = msg->copy();
    }

    if ((err = enqueue(msg)) != srs_success) {
        return srs_error_wrap(err, "enqueue audio");
    }

    return err;
}

srs_error_t SrsForwarder::on_video(SrsMediaPacket *shared_video)
{
    srs_error_t err = srs_success;

    SrsMediaPacket *msg = shared_video->copy();

    // TODO: FIXME: config the jitter of Forwarder.
    if ((err = jitter_->correct(msg, SrsRtmpJitterAlgorithmOFF)) != srs_success) {
        return srs_error_wrap(err, "jitter");
    }

    bool is_sh = SrsFlvVideo::sh(msg->payload(), msg->size());
    if (is_sh) {
        srs_freep(sh_video_);
        sh_video_ = msg->copy();
    }

    if (wait_keyframe_ && msg->is_video() && !is_sh) {
        if (!SrsFlvVideo::keyframe(msg->payload(), msg->size())) {
            srs_freep(msg);
            return err;
        }
        wait_keyframe_ = false;
    }

    if ((err = enqueue(msg)) != srs_success) {
        return srs_error_wrap(err, "enqueue video");
    }

    return err;
}

srs_error_t SrsForwarder::enqueue(SrsMediaPacket *msg)
{
    srs_error_t err = srs_success;

    bool is_overflow = false;
    if ((err = queue_->enqueue(msg, &is_overflow)) != srs_success) {
        return srs_error_wrap(err, "enqueue");
    }

    // On overflow, the queue drops all but the sequence headers.
    if (is_overflow) {
        wait_keyframe_ = true;
    }

    return err;
}

#define SRS_FORWARDER_CIMS (3 * SRS_UTIME_SECONDS)

srs_error_t SrsForwarder::cycle()
{
    srs_error_t err = srs_success;

    srs_trace("Forwarder: Start forward %s of source=[%s] to %s",
              req_->get_stream_url().c_str(), source_cid_.c_str(), ep_forward_.c_str());

    while (true) {
        // @see https://github.com/ossrs/srs/issues/1634#issuecomment-597571561
        if ((err = trd_->pull()) != srs_success) {
            return srs_error_wrap(err, "forwarder");
        }

        if ((err = do_cycle()) != srs_success) {
            srs_warn("Forwarder: Ignore error, %s", srs_error_desc(err).c_str());
            stat_->on_forward_error(id_, err);
            srs_freep(err);
        }
        sdk_->close();

        stat_->on_forward_state(id_, SrsForwardStateRetrying);

        // @see https://github.com/ossrs/srs/pull/2284
        if ((err = trd_->pull()) != srs_success) {
            return srs_error_wrap(err, "forwarder");
        }

        srs_usleep(SRS_FORWARDER_CIMS);
    }

    return err;
}

srs_error_t SrsForwarder::do_cycle()
{
    srs_error_t err = srs_success;

    stat_->on_forward_state(id_, SrsForwardStateConnecting);

    std::string url = destination_url();

    srs_freep(sdk_);
    srs_utime_t cto = SRS_FORWARDER_CIMS;
    srs_utime_t sto = SRS_CONSTS_RTMP_TIMEOUT;
    sdk_ = app_factory_->create_rtmp_client(url, cto, sto);

    if ((err = sdk_->connect()) != srs_success) {
        return srs_error_wrap(err, "sdk connect url=%s, cto=%dms, sto=%dms.", url.c_str(), srsu2msi(cto), srsu2msi(sto));
    }

    // The vhost went in the tcUrl at connect, so the stream name goes without it.
    string stream;
    if ((err = sdk_->publish(config_->get_chunk_size(req_->vhost_), false, &stream)) != srs_success) {
        return srs_error_wrap(err, "sdk publish");
    }

    if ((err = hub_->on_forwarder_start(this)) != srs_success) {
        return srs_error_wrap(err, "notify hub start");
    }

    // Start from live, not from the media queued before the publish.
    queue_->clear();
    wait_keyframe_ = true;

    stat_->on_forward_state(id_, SrsForwardStateForwarding);

    if ((err = forward()) != srs_success) {
        return srs_error_wrap(err, "forward");
    }

    srs_trace("forward publish url %s, stream=%s%s as %s", url.c_str(), req_->stream_.c_str(), req_->param_.c_str(), stream.c_str());

    return err;
}

std::string SrsForwarder::destination_url()
{
    std::string server;
    int port = SRS_CONSTS_RTMP_DEFAULT_PORT;

    srs_net_split_hostport(ep_forward_, server, port);

    return srs_net_url_encode_rtmp_url(server, port, req_->host_, req_->vhost_, req_->app_, req_->stream_, req_->param_);
}

#define SYS_MAX_FORWARD_SEND_MSGS 128
srs_error_t SrsForwarder::forward()
{
    srs_error_t err = srs_success;

    sdk_->set_recv_timeout(SRS_CONSTS_RTMP_PULSE);

    SrsUniquePtr<SrsPithyPrint> pprint(SrsPithyPrint::create_forwarder());

    SrsMessageArray msgs(SYS_MAX_FORWARD_SEND_MSGS);

    // TODO: FIXME: maybe need to zero the sequence header timestamp.
    if (metadata_) {
        if ((err = sdk_->send_and_free_message(metadata_->copy())) != srs_success) {
            return srs_error_wrap(err, "send metadata");
        }
    }
    if (sh_video_) {
        if ((err = sdk_->send_and_free_message(sh_video_->copy())) != srs_success) {
            return srs_error_wrap(err, "send video sh");
        }
    }
    if (sh_audio_) {
        if ((err = sdk_->send_and_free_message(sh_audio_->copy())) != srs_success) {
            return srs_error_wrap(err, "send audio sh");
        }
    }

    while (true) {
        if ((err = trd_->pull()) != srs_success) {
            return srs_error_wrap(err, "thread quit");
        }

        pprint->elapse();

        if (true) {
            SrsRtmpCommonMessage *msg_raw = NULL;
            err = sdk_->recv_message(&msg_raw);
            SrsUniquePtr<SrsRtmpCommonMessage> msg(msg_raw);

            if (err != srs_success && srs_error_code(err) != ERROR_SOCKET_TIMEOUT) {
                return srs_error_wrap(err, "receive control message");
            }
            srs_freep(err);

            if (msg.get() && (err = check_publish_refused(msg.get())) != srs_success) {
                return srs_error_wrap(err, "check publish");
            }
        }

        // SrsMessageArray does not free its messages; send_and_free_messages() does.
        int count = 0;
        if ((err = queue_->dump_packets(msgs.max_, msgs.msgs_, count)) != srs_success) {
            return srs_error_wrap(err, "dump packets");
        }

        if (pprint->can_print()) {
            sdk_->kbps_sample(SRS_CONSTS_LOG_FOWARDER, pprint->age(), count);
        }

        if (count <= 0) {
            continue;
        }

        if ((err = sdk_->send_and_free_messages(msgs.msgs_, count)) != srs_success) {
            return srs_error_wrap(err, "send messages");
        }
    }

    return err;
}

// The codes of a refused publish start with it, such as NetStream.Publish.BadName of nginx-rtmp, or
// NetStream.publish.Unauthorized of Node-Media-Server.
#define SRS_FORWARD_PUBLISH_CODES "NetStream.Publish."

srs_error_t SrsForwarder::check_publish_refused(SrsRtmpCommonMessage *msg)
{
    srs_error_t err = srs_success;

    if (!msg->header_.is_amf0_command() && !msg->header_.is_amf3_command()) {
        return err;
    }

    SrsRtmpCommand *packet_raw = NULL;
    err = sdk_->decode_message(msg, &packet_raw);
    SrsUniquePtr<SrsRtmpCommand> packet(packet_raw);
    if (err != srs_success) {
        srs_freep(err);
        return err;
    }

    SrsCallPacket *call = dynamic_cast<SrsCallPacket *>(packet.get());
    if (!call || call->command_name_ != RTMP_AMF0_COMMAND_ON_STATUS) {
        return err;
    }
    if (!call->arguments_ || !call->arguments_->is_object()) {
        return err;
    }

    SrsAmf0Object *status = call->arguments_->to_object();
    SrsAmf0Any *level = status->ensure_property_string(StatusLevel);
    SrsAmf0Any *code = status->ensure_property_string(StatusCode);
    SrsAmf0Any *description = status->ensure_property_string(StatusDescription);

    // An error with another code is not about the publish, such as NetStream.Record.Failed of nginx-rtmp, which still
    // serves the stream.
    if (!level || level->to_str() != StatusLevelError || !code) {
        return err;
    }
    string prefix = code->to_str().substr(0, strlen(SRS_FORWARD_PUBLISH_CODES));
    if (strcasecmp(prefix.c_str(), SRS_FORWARD_PUBLISH_CODES) != 0) {
        return err;
    }

    return srs_error_new(ERROR_RTMP_PUBLISH_REFUSED, "refused, code=%s, description=%s", code->to_str().c_str(),
                         description ? description->to_str().c_str() : "");
}
