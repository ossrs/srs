//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai63.hpp>

#include <srs_app_http_api.hpp>
#include <srs_app_listener.hpp>
#include <srs_app_rtc_api.hpp>
#include <srs_app_rtc_conn.hpp>
#include <srs_app_rtc_dtls.hpp>
#include <srs_app_rtc_server.hpp>
#include <srs_app_rtc_source.hpp>
#include <srs_app_statistic.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_resource.hpp>
#include <srs_kernel_rtc_rtcp.hpp>
#include <srs_kernel_rtc_rtp.hpp>
#include <srs_protocol_http_stack.hpp>
#include <srs_protocol_st.hpp>
#include <srs_protocol_utility.hpp>
#include <srs_utest_ai17.hpp>
#include <srs_utest_ai32.hpp>
#include <srs_utest_ai36.hpp>
#include <srs_utest_ai37.hpp>
#include <srs_utest_ai41.hpp>
#include <srs_utest_ai42.hpp>
#include <srs_utest_manual_config.hpp>
#include <srs_utest_manual_http.hpp>
#include <srs_utest_manual_mock.hpp>
#include <srs_utest_manual_service.hpp>

using namespace std;

extern bool srs_is_rtp_or_rtcp(const uint8_t *data, size_t len);
extern bool srs_is_rtcp(const uint8_t *data, size_t len);
extern bool srs_is_dtls(const uint8_t *data, size_t len);

class MockRtcApiServerForSession : public ISrsRtcApiServer
{
public:
    SrsRtcSessionManager *sessions_;

public:
    MockRtcApiServerForSession()
    {
        sessions_ = NULL;
    }
    virtual ~MockRtcApiServerForSession()
    {
    }

public:
    virtual srs_error_t create_rtc_session(SrsRtcUserConfig *ruc, SrsSdp &local_sdp, ISrsRtcConnection **psession)
    {
        return sessions_->create_rtc_session(ruc, local_sdp, psession);
    }
    virtual ISrsRtcConnection *find_rtc_session_by_username(const std::string &ufrag)
    {
        return sessions_->find_rtc_session_by_username(ufrag);
    }
};

class MockResponseWriterForSession : public MockResponseWriter
{
public:
    std::string location_;

public:
    virtual srs_error_t filter(SrsHttpHeader *h)
    {
        location_ = h->get("Location");
        return MockResponseWriter::filter(h);
    }
};

class MockRtcClientForSession
{
public:
    srs_netfd_t fd_;

    std::string location_;
    std::string username_;
    std::string server_pwd_;
    std::string cid_;

public:
    MockRtcClientForSession()
    {
        fd_ = NULL;
    }
    ~MockRtcClientForSession()
    {
        srs_close_stfd(fd_);
    }

public:
    vector<string> recv_all()
    {
        vector<string> packets;

        char buf[1500];
        int n = 0;
        while ((n = srs_recvfrom(fd_, buf, sizeof(buf), NULL, NULL, 0)) > 0) {
            packets.push_back(string(buf, n));
        }

        return packets;
    }
};

static std::string mock_sdp_attribute(const std::string &sdp, const std::string &name)
{
    size_t pos = sdp.find("a=" + name + ":");
    if (pos == string::npos) {
        return "";
    }

    pos += name.length() + 3;
    size_t end = sdp.find("\r\n", pos);
    return sdp.substr(pos, end - pos);
}

class MockCallerForSession;

// The WHIP and WHEP API, the session manager, the connection manager with its coroutine, and a real UDP port.
class MockRtcServerForSession
{
public:
    MockSrsConfig conf_;
    SrsResourceManager *manager_;
    SrsRtcSourceManager *sources_;
    SrsRtcSessionManager *sessions_;

    MockRtcApiServerForSession api_server_;
    SrsGoApiRtcWhip *api_;

    int port_;
    srs_netfd_t fd_;
    SrsUdpMuxSocket *skt_;

    SrsConfig *saved_config_;
    SrsResourceManager *saved_manager_;
    SrsRtcSourceManager *saved_sources_;

public:
    MockRtcServerForSession()
    {
        manager_ = NULL;
        sources_ = NULL;
        sessions_ = NULL;

        api_ = NULL;

        port_ = 0;
        fd_ = NULL;
        skt_ = NULL;

        saved_config_ = _srs_config;
        saved_manager_ = _srs_conn_manager;
        saved_sources_ = _srs_rtc_sources;
    }
    ~MockRtcServerForSession()
    {
        srs_freep(api_);
        srs_freep(skt_);
        srs_close_stfd(fd_);

        // The sessions left queue their hooks on the session manager when they are freed.
        srs_freep(manager_);
        srs_freep(sessions_);
        srs_freep(sources_);

        _srs_config = saved_config_;
        _srs_conn_manager = saved_manager_;
        _srs_rtc_sources = saved_sources_;
    }

public:
    srs_error_t initialize()
    {
        srs_error_t err = srs_success;

        string conf = string(_MIN_OK_CONF) + "rtc_server { enabled on; listen 8000; candidate 127.0.0.1; } " +
                      "vhost __defaultVhost__ { rtc { enabled on; } } ";
        if ((err = conf_.mock_parse(conf)) != srs_success) {
            return srs_error_wrap(err, "parse");
        }
        _srs_config = &conf_;

        manager_ = new SrsResourceManager("utest-rtc");
        manager_->assemble(); // void
        if ((err = manager_->start()) != srs_success) {
            return srs_error_wrap(err, "manager");
        }
        _srs_conn_manager = manager_;

        sources_ = new SrsRtcSourceManager();
        _srs_rtc_sources = sources_;

        sessions_ = new SrsRtcSessionManager();
        api_server_.sessions_ = sessions_;
        api_ = new SrsGoApiRtcWhip(&api_server_);

        if ((err = srs_utest_udp_listen("127.0.0.1", &port_, &fd_)) != srs_success) {
            return srs_error_wrap(err, "listen");
        }
        skt_ = new SrsUdpMuxSocket(fd_);

        // Let the manager wait for a removal.
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);

        return err;
    }

    std::string request(uint8_t method, std::string url, std::string body, std::string *location)
    {
        MockHttpMessageForRtcApi message;
        srs_error_t err = message.set_url(url, false);
        srs_freep(err);
        message.query_params_ = message.query_;
        message.set_method(method); // void
        message.body_content_ = body;
        message.mock_conn_->remote_ip_ = "127.0.0.1";

        MockResponseWriterForSession writer;
        err = api_->serve_http(&writer, &message);
        srs_freep(err);

        *location = writer.location_;
        return string(writer.io.out_buffer.bytes(), writer.io.out_buffer.length());
    }

    srs_error_t offer(MockRtcClientForSession *c, std::string api, std::string offer, std::string query)
    {
        srs_error_t err = srs_success;

        // Each HTTP connection has its own id, which its session takes.
        SrsContextRestore(_srs_context->get_id());
        _srs_context->set_id(_srs_context->generate_id());

        string url = "http://127.0.0.1:1985/rtc/v1/" + api + "/?app=live&stream=livestream" + query;
        string response = request(SRS_CONSTS_HTTP_POST, url, offer, &c->location_);
        if (response.find("HTTP/1.1 201 ") != 0) {
            return srs_error_new(ERROR_RTC_SDP_EXCHANGE, "offer refused: %s", response.c_str());
        }

        string answer = response.substr(response.find("\r\n\r\n") + 4);
        c->username_ = mock_sdp_attribute(answer, "ice-ufrag") + ":" + mock_sdp_attribute(offer, "ice-ufrag");
        c->server_pwd_ = mock_sdp_attribute(answer, "ice-pwd");

        ISrsRtcConnection *session = sessions_->find_rtc_session_by_username(c->username_);
        if (!session) {
            return srs_error_new(ERROR_RTC_NO_SESSION, "no session %s", c->username_.c_str());
        }
        c->cid_ = session->get_id().c_str();

        if ((err = srs_udp_listen("127.0.0.1", 0, &c->fd_)) != srs_success) {
            return srs_error_wrap(err, "client");
        }

        return err;
    }

    std::string remove(MockRtcClientForSession *c)
    {
        string location;
        return request(SRS_CONSTS_HTTP_DELETE, "http://127.0.0.1:1985" + c->location_, "", &location);
    }

    srs_error_t send(MockRtcClientForSession *c, std::string packet)
    {
        sockaddr_in to;
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(port_);
        to.sin_addr.s_addr = inet_addr("127.0.0.1");

        int n = srs_sendto(c->fd_, (void *)packet.data(), (int)packet.size(), (sockaddr *)&to, sizeof(to), SRS_UTIME_NO_TIMEOUT);
        if (n != (int)packet.size()) {
            return srs_error_new(ERROR_SOCKET_WRITE, "sendto %d", n);
        }

        return srs_success;
    }

    srs_error_t recv(SrsUdpMuxSocket *skt)
    {
        int n = skt->recvfrom(SRS_UTIME_SECONDS);
        if (n <= 0) {
            return srs_error_new(ERROR_SOCKET_READ, "recvfrom %d", n);
        }

        return srs_success;
    }

    // The caller, if any, becomes runnable when the listener has read the packet, so it runs at the first switch inside
    // the session.
    srs_error_t handle(MockRtcClientForSession *c, std::string packet, MockCallerForSession *caller = NULL);

    std::string ice_check(MockRtcClientForSession *c)
    {
        return stun_controlling_binding_request(c->username_, c->server_pwd_, true);
    }

    // The stats drop a client when its session's stream is freed.
    bool is_freed(MockRtcClientForSession *c)
    {
        return !_srs_stat->find_client(c->cid_);
    }
};

static std::string mock_video_packet(uint16_t seq)
{
    uint8_t idr[] = {0x65, 0x88, 0x84, 0x00, 0x33, 0xff, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

    SrsRtpPacket pkt;
    pkt.header_.set_ssrc(2002);
    pkt.header_.set_payload_type(96);
    pkt.header_.set_sequence(seq);
    pkt.header_.set_timestamp(90000 + seq * 3000);
    pkt.header_.set_marker(true);

    SrsRtpRawPayload *raw = new SrsRtpRawPayload();
    raw->payload_ = (char *)idr;
    raw->nn_payload_ = sizeof(idr);
    pkt.set_payload(raw, SrsRtpPacketPayloadTypeRaw);

    char buf[kRtpPacketSize];
    SrsBuffer stream(buf, sizeof(buf));
    srs_error_t err = pkt.encode(&stream);
    srs_freep(err);
    return string(buf, stream.pos());
}

static std::string mock_nack_for_video(const vector<string> &packets, int *nn_seqs)
{
    SrsRtcpNack nack(0x1234);

    for (int i = 0; i < (int)packets.size(); i++) {
        const string &packet = packets.at(i);
        const uint8_t *p = (const uint8_t *)packet.data();
        int size = (int)packet.size();
        if (size < 12 || !srs_is_rtp_or_rtcp(p, size) || srs_is_rtcp(p, size) || (p[1] & 0x7f) != 96) {
            continue;
        }

        nack.set_media_ssrc(srs_rtp_fast_parse_ssrc((char *)p, size));
        nack.add_lost_sn(srs_rtp_fast_parse_seq((char *)p, size));
        (*nn_seqs)++;
    }

    char buf[kRtpPacketSize];
    SrsBuffer stream(buf, sizeof(buf));
    srs_error_t err = nack.encode(&stream);
    srs_freep(err);
    return string(buf, stream.pos());
}

// OpenSSL answers a cipher suite it does not know with a fatal handshake_failure alert.
static std::string mock_client_hello_unknown_cipher()
{
    string body;
    body.append("\xfe\xfd", 2);         // client_version, DTLS 1.2
    body.append(string(32, 'Z'));       // random
    body.append(1, '\0');               // session_id
    body.append(1, '\0');               // cookie
    body.append("\x00\x02\x13\x37", 4); // cipher_suites
    body.append("\x01\x00", 2);         // compression_methods

    string length("\x00\x00", 2);
    length.append(1, (char)body.size());

    string handshake;
    handshake.append(1, '\x01');         // client_hello
    handshake.append(length);            // length
    handshake.append("\x00\x00", 2);     // message_seq
    handshake.append("\x00\x00\x00", 3); // fragment_offset
    handshake.append(length);            // fragment_length
    handshake.append(body);

    string record;
    record.append(1, '\x16');       // handshake
    record.append("\xfe\xff", 2);   // record version, DTLS 1.0
    record.append(string(8, '\0')); // epoch and sequence_number
    record.append(1, '\0');         // length
    record.append(1, (char)handshake.size());
    record.append(handshake);
    return record;
}

// Another coroutine of the server, which runs at the first switch after release().
class MockCallerForSession : public ISrsCoroutineHandler
{
public:
    MockRtcServerForSession *server_;
    MockRtcClientForSession *client_;

    srs_cond_t cond_;
    bool released_;
    bool done_;
    SrsSTCoroutine *trd_;

public:
    MockCallerForSession(MockRtcServerForSession *server, MockRtcClientForSession *client)
    {
        server_ = server;
        client_ = client;

        cond_ = srs_cond_new();
        released_ = false;
        done_ = false;
        trd_ = new SrsSTCoroutine("caller", this);
    }
    virtual ~MockCallerForSession()
    {
        srs_freep(trd_);
        srs_cond_destroy(cond_);
    }

public:
    srs_error_t start()
    {
        srs_error_t err = trd_->start();
        srs_usleep(0);
        return err;
    }
    void release()
    {
        released_ = true;
        srs_cond_signal(cond_);
    }
    virtual srs_error_t cycle()
    {
        srs_error_t err = srs_success;

        while (!released_) {
            if ((err = trd_->pull()) != srs_success) {
                return err;
            }
            srs_cond_wait(cond_);
        }

        call(); // void
        done_ = true;
        return err;
    }
    virtual void call()
    {
        server_->remove(client_);
    }
};

srs_error_t MockRtcServerForSession::handle(MockRtcClientForSession *c, std::string packet, MockCallerForSession *caller)
{
    srs_error_t err = srs_success;

    if ((err = send(c, packet)) != srs_success) {
        return srs_error_wrap(err, "send");
    }
    if ((err = recv(skt_)) != srs_success) {
        return srs_error_wrap(err, "recv");
    }

    if (caller) {
        caller->release(); // void
    }
    return sessions_->on_udp_packet(skt_);
}

class MockListenerForSession : public MockCallerForSession
{
public:
    SrsUdpMuxSocket skt_;
    srs_error_t err_;

public:
    MockListenerForSession(MockRtcServerForSession *server, MockRtcClientForSession *client)
        : MockCallerForSession(server, client), skt_(server->fd_)
    {
        err_ = srs_success;
    }
    virtual ~MockListenerForSession()
    {
        srs_freep(err_);
    }

public:
    virtual void call()
    {
        if ((err_ = server_->recv(&skt_)) == srs_success) {
            err_ = server_->sessions_->on_udp_packet(&skt_);
        }
        server_->remove(client_);
    }
};

class MockKickerForSession : public MockCallerForSession
{
public:
    SrsHttpServeMux mux_;
    std::string response_;

public:
    MockKickerForSession(MockRtcServerForSession *server, MockRtcClientForSession *client)
        : MockCallerForSession(server, client)
    {
        srs_error_t err = mux_.handle("/api/v1/clients/", new SrsGoApiClients());
        srs_freep(err);
    }

public:
    virtual void call()
    {
        SrsHttpMessage r(NULL, NULL);
        r.set_basic(HTTP_REQUEST, HTTP_DELETE, (llhttp_status_t)200, -1);
        srs_error_t err = r.set_url("http://127.0.0.1:1985/api/v1/clients/" + client_->cid_, true);
        srs_freep(err);

        MockBufferIO io;
        SrsHttpResponseWriter w(&io);
        err = mux_.serve_http(&w, &r);
        srs_freep(err);
        response_ = string(io.out_buffer.bytes(), io.out_buffer.length());
    }
};

// Without DTLS, each stream starts on its first ICE check.
static srs_error_t mock_publish_and_play(MockRtcServerForSession *s, MockRtcClientForSession *pub, MockRtcClientForSession *play, int nn_packets)
{
    srs_error_t err = srs_success;

    MockSdpFactory sdp;
    string query = "&dtls=false&encrypt=false";
    if ((err = s->offer(pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), query)) != srs_success) {
        return srs_error_wrap(err, "whip");
    }
    if ((err = s->handle(pub, s->ice_check(pub))) != srs_success) {
        return srs_error_wrap(err, "publisher ice");
    }

    if ((err = s->offer(play, "whep", sdp.create_chrome_player_offer_with_h264(), query)) != srs_success) {
        return srs_error_wrap(err, "whep");
    }
    if ((err = s->handle(play, s->ice_check(play))) != srs_success) {
        return srs_error_wrap(err, "player ice");
    }
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    for (int i = 0; i < nn_packets; i++) {
        if ((err = s->handle(pub, mock_video_packet(1000 + i))) != srs_success) {
            return srs_error_wrap(err, "rtp");
        }
        srs_usleep(0);
    }
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    return err;
}

VOID TEST(RtcSessionFreeTest, RefusedClientHelloGetsAlert)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));

    // The UDP socket switches coroutines on every 21st send to a client, which is the alert here.
    for (int i = 0; i < 20; i++) {
        HELPER_ASSERT_SUCCESS(s.handle(&c, s.ice_check(&c)));
    }
    vector<string> answers = c.recv_all();
    EXPECT_EQ(20, (int)answers.size());

    HELPER_EXPECT_FAILED(s.handle(&c, mock_client_hello_unknown_cipher()));

    srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.is_freed(&c));

    vector<string> alerts = c.recv_all();
    ASSERT_EQ(1, (int)alerts.size());
    string alert = alerts.at(0);
    EXPECT_EQ(string("\x15"), alert.substr(0, 1));
}

VOID TEST(RtcSessionFreeTest, PlayerDeletedDuringNackResend)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(mock_publish_and_play(&s, &pub, &play, 300));

    int nn_seqs = 0;
    string nack = mock_nack_for_video(play.recv_all(), &nn_seqs);
    ASSERT_LE(200, nn_seqs);

    MockCallerForSession deleter(&s, &play);
    HELPER_ASSERT_SUCCESS(deleter.start());
    HELPER_EXPECT_SUCCESS(s.handle(&play, nack, &deleter));

    srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(deleter.done_);
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));
}

// With reuseport, several listeners serve one session, and one may leave it while another is still inside.
VOID TEST(RtcSessionFreeTest, PlayerDeletedAfterOneOfTwoListenersLeft)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(mock_publish_and_play(&s, &pub, &play, 300));

    int nn_seqs = 0;
    string nack = mock_nack_for_video(play.recv_all(), &nn_seqs);
    ASSERT_LE(200, nn_seqs);

    MockListenerForSession listener(&s, &play);
    HELPER_ASSERT_SUCCESS(listener.start());

    HELPER_ASSERT_SUCCESS(s.send(&play, nack));
    HELPER_ASSERT_SUCCESS(s.recv(s.skt_));
    HELPER_ASSERT_SUCCESS(s.send(&play, s.ice_check(&play)));
    listener.release();
    HELPER_EXPECT_SUCCESS(s.sessions_->on_udp_packet(s.skt_));

    srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(listener.done_);
    HELPER_EXPECT_SUCCESS(srs_error_copy(listener.err_));
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));
}

VOID TEST(RtcSessionFreeTest, PlayerDeletedWhileDtlsClientFinishes)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    MockSdpFactory sdp;
    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(s.offer(&pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), "&dtls=false&encrypt=false"));
    HELPER_ASSERT_SUCCESS(s.handle(&pub, s.ice_check(&pub)));

    // The client is the DTLS server, so SRS is the DTLS client.
    string offer = srs_strings_replace(sdp.create_chrome_player_offer_with_h264(), "a=setup:actpass", "a=setup:passive");
    HELPER_ASSERT_SUCCESS(s.offer(&play, "whep", offer, ""));

    MockDtlsCallbackForHandshake callback;
    SrsDtls dtls(&callback);
    HELPER_ASSERT_SUCCESS(dtls.initialize("passive", "dtls1.2"));
    HELPER_ASSERT_SUCCESS(dtls.start_active_handshake());

    MockCallerForSession deleter(&s, &play);
    HELPER_ASSERT_SUCCESS(deleter.start());

    HELPER_ASSERT_SUCCESS(s.handle(&play, s.ice_check(&play)));

    for (int round = 0; round < 32 && !deleter.released_; round++) {
        vector<string> packets = play.recv_all();
        for (int i = 0; i < (int)packets.size(); i++) {
            string packet = packets.at(i);
            if (srs_is_dtls((uint8_t *)packet.data(), packet.size())) {
                HELPER_ASSERT_SUCCESS(dtls.on_dtls((char *)packet.data(), (int)packet.size()));
            }
        }

        vector<string> flight;
        flight.swap(callback.packets_);
        if (flight.empty()) {
            srs_usleep(5 * SRS_UTIME_MILLISECONDS);
        }

        // SRS finishes its handshake on the last record of the last flight.
        for (int i = 0; i < (int)flight.size(); i++) {
            string record = flight.at(i);
            bool last = callback.handshake_done_count_ && i == (int)flight.size() - 1;
            err = s.handle(&play, record, last ? &deleter : NULL);
            srs_freep(err);
        }
    }
    EXPECT_TRUE(deleter.released_);

    srs_usleep(5 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(deleter.done_);
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));
}

VOID TEST(RtcSessionFreeTest, PlayerKickedOffWhileFreed)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(mock_publish_and_play(&s, &pub, &play, 10));

    MockKickerForSession kicker(&s, &play);
    HELPER_ASSERT_SUCCESS(kicker.start());

    // The kickoff runs while the freed player waits for its sender to stop.
    string response = s.remove(&play);
    EXPECT_EQ(0, (int)response.find("HTTP/1.1 200 "));
    kicker.release();

    srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(kicker.done_);
    EXPECT_NE(string::npos, kicker.response_.find("\"code\":0"));
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));
}
