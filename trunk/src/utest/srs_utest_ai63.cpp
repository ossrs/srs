//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai63.hpp>

#include <st.h>

#include <srs_app_http_api.hpp>
#include <srs_app_listener.hpp>
#include <srs_app_rtc_api.hpp>
#include <srs_app_rtc_conn.hpp>
#include <srs_app_rtc_dtls.hpp>
#include <srs_app_rtc_network.hpp>
#include <srs_app_rtc_server.hpp>
#include <srs_app_rtc_source.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_app_st.hpp>
#include <srs_app_statistic.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_resource.hpp>
#include <srs_kernel_rtc_rtcp.hpp>
#include <srs_kernel_rtc_rtp.hpp>
#include <srs_protocol_conn.hpp>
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
extern bool srs_is_stun(const uint8_t *data, size_t size);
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
    SrsOriginHubManager *hubs_;
    SrsRtmpSourceManager *rtmp_sources_;
    SrsRtcSourceManager *sources_;
    SrsRtcSessionManager *sessions_;

    MockRtcApiServerForSession api_server_;
    SrsGoApiRtcWhip *api_;

    int port_;
    srs_netfd_t fd_;
    SrsUdpMuxSocket *skt_;

    SrsConfig *saved_config_;
    SrsResourceManager *saved_manager_;
    SrsOriginHubManager *saved_hubs_;
    SrsRtmpSourceManager *saved_rtmp_sources_;
    SrsRtcSourceManager *saved_sources_;

public:
    MockRtcServerForSession()
    {
        manager_ = NULL;
        hubs_ = NULL;
        rtmp_sources_ = NULL;
        sources_ = NULL;
        sessions_ = NULL;

        api_ = NULL;

        port_ = 0;
        fd_ = NULL;
        skt_ = NULL;

        saved_config_ = _srs_config;
        saved_manager_ = _srs_conn_manager;
        saved_hubs_ = _srs_origin_hubs;
        saved_rtmp_sources_ = _srs_rtmp_sources;
        saved_sources_ = _srs_rtc_sources;
    }
    ~MockRtcServerForSession()
    {
        close(); // void

        srs_freep(api_);
        srs_freep(skt_);
        srs_close_stfd(fd_);

        // The sessions left queue their hooks on the session manager when they are freed.
        srs_freep(manager_);
        srs_freep(sessions_);
        srs_freep(sources_);
        srs_freep(rtmp_sources_);
        srs_freep(hubs_);

        _srs_config = saved_config_;
        _srs_conn_manager = saved_manager_;
        _srs_origin_hubs = saved_hubs_;
        _srs_rtmp_sources = saved_rtmp_sources_;
        _srs_rtc_sources = saved_sources_;
    }

public:
    srs_error_t initialize(std::string vhost = "rtc { enabled on; }")
    {
        srs_error_t err = srs_success;

        string conf = string(_MIN_OK_CONF) + "rtc_server { enabled on; listen 8000; candidate 127.0.0.1; } " +
                      "vhost __defaultVhost__ { " + vhost + " } ";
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

        hubs_ = new SrsOriginHubManager();
        _srs_origin_hubs = hubs_;
        rtmp_sources_ = new SrsRtmpSourceManager();
        _srs_rtmp_sources = rtmp_sources_;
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

    // End the sessions left, and let the manager free them.
    void close()
    {
        if (!manager_) {
            return;
        }

        for (int i = 0; i < (int)manager_->size(); i++) {
            ISrsRtcConnection *session = dynamic_cast<ISrsRtcConnection *>(manager_->at(i));
            if (session) {
                session->expire();
            }
        }

        for (int i = 0; i < 500 && !manager_->empty(); i++) {
            srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        }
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

    srs_error_t offer(MockRtcClientForSession *c, std::string api, std::string offer, std::string query, std::string stream = "livestream")
    {
        srs_error_t err = srs_success;

        // Each HTTP connection has its own id, which its session takes.
        SrsContextRestore(_srs_context->get_id());
        _srs_context->set_id(_srs_context->generate_id());

        string url = "http://127.0.0.1:1985/rtc/v1/" + api + "/?app=live&stream=" + stream + query;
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

    // The caller, if any, becomes runnable after the session got the packet, so it runs at the first switch inside the
    // session.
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

static int mock_count_stun(const vector<string> &packets)
{
    int count = 0;

    for (int i = 0; i < (int)packets.size(); i++) {
        const string &packet = packets.at(i);
        if (srs_is_stun((const uint8_t *)packet.data(), packet.size())) {
            count++;
        }
    }

    return count;
}

static int mock_count_rtp(const vector<string> &packets)
{
    int count = 0;

    for (int i = 0; i < (int)packets.size(); i++) {
        const string &packet = packets.at(i);
        const uint8_t *p = (const uint8_t *)packet.data();
        int size = (int)packet.size();
        if (srs_is_rtp_or_rtcp(p, size) && !srs_is_rtcp(p, size)) {
            count++;
        }
    }

    return count;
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

    if ((err = sessions_->on_udp_packet(skt_)) != srs_success) {
        return srs_error_wrap(err, "packet");
    }

    if (caller) {
        caller->release(); // void
    }
    return err;
}

// Until the caller is done, and the manager freed what it removed.
static void mock_wait_done(MockCallerForSession *caller)
{
    for (int i = 0; i < 500 && !caller->done_; i++) {
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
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
    srs_usleep(10 * SRS_UTIME_MILLISECONDS);
    vector<string> answers = c.recv_all();
    EXPECT_EQ(20, (int)answers.size());

    HELPER_EXPECT_SUCCESS(s.handle(&c, mock_client_hello_unknown_cipher()));

    srs_usleep(20 * SRS_UTIME_MILLISECONDS);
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

    mock_wait_done(&deleter);
    EXPECT_TRUE(deleter.done_);
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));

    // The resend went on after its first switch.
    EXPECT_LT(21, (int)play.recv_all().size());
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
    HELPER_EXPECT_SUCCESS(s.sessions_->on_udp_packet(s.skt_));
    listener.release();

    mock_wait_done(&listener);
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

    mock_wait_done(&deleter);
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

    mock_wait_done(&kicker);
    EXPECT_TRUE(kicker.done_);
    EXPECT_NE(string::npos, kicker.response_.find("\"code\":0"));
    EXPECT_TRUE(s.is_freed(&play));
    EXPECT_FALSE(s.is_freed(&pub));
}

// The coroutine that reads the UDP port and serves every session on it.
class MockUdpListenerForSession : public ISrsCoroutineHandler
{
public:
    MockRtcServerForSession *server_;
    SrsUdpMuxSocket skt_;
    SrsSTCoroutine *trd_;

public:
    MockUdpListenerForSession(MockRtcServerForSession *server) : skt_(server->fd_)
    {
        server_ = server;
        trd_ = new SrsSTCoroutine("udp", this);
    }
    virtual ~MockUdpListenerForSession()
    {
        srs_freep(trd_);
    }

public:
    virtual srs_error_t cycle()
    {
        srs_error_t err = srs_success;

        while (true) {
            if ((err = trd_->pull()) != srs_success) {
                return err;
            }

            if (skt_.recvfrom(SRS_UTIME_NO_TIMEOUT) > 0) {
                err = server_->sessions_->on_udp_packet(&skt_);
                srs_freep(err);
            }
        }
    }
};

class MockHooksForSlowBackend : public MockHttpHooks
{
public:
    srs_utime_t delay_;
    int calls_;
    ISrsHttpHooks *saved_hooks_;

public:
    MockHooksForSlowBackend()
    {
        delay_ = 0;
        calls_ = 0;

        saved_hooks_ = _srs_hooks;
        _srs_hooks = this;
    }
    virtual ~MockHooksForSlowBackend()
    {
        _srs_hooks = saved_hooks_;
    }

public:
    virtual srs_error_t on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls)
    {
        calls_++;
        srs_usleep(delay_);
        return srs_success;
    }

    void wait_calls(int calls)
    {
        for (int i = 0; i < 2000 && calls_ < calls; i++) {
            srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        }
    }
};

static std::string mock_slow_backend_vhost()
{
    return "rtc { enabled on; rtc_to_rtmp on; } forward { enabled on; backend http://127.0.0.1:8085/api/v1/forward; }";
}

// A publisher starts by asking the forward backend, which may take seconds to answer.
VOID TEST(RtcSessionCoroutineTest, SlowBackendOfPublisher_OtherClientAnswered)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockHooksForSlowBackend hooks;
    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize(mock_slow_backend_vhost()));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    string query = "&dtls=false&encrypt=false";
    MockRtcClientForSession other, pub;
    HELPER_ASSERT_SUCCESS(s.offer(&other, "whip", sdp.create_chrome_publisher_offer_with_h264(), query, "other"));
    HELPER_ASSERT_SUCCESS(s.send(&other, s.ice_check(&other)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, mock_count_stun(other.recv_all()));

    hooks.delay_ = 200 * SRS_UTIME_MILLISECONDS;
    HELPER_ASSERT_SUCCESS(s.offer(&pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.send(&pub, s.ice_check(&pub)));
    hooks.wait_calls(2); // void
    EXPECT_EQ(2, hooks.calls_);

    HELPER_ASSERT_SUCCESS(s.send(&other, s.ice_check(&other)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, mock_count_stun(other.recv_all())) << "another client waits for the backend of this publisher";
}

// Both publishers leave while one of them still waits for the backend.
VOID TEST(RtcSessionCoroutineTest, SlowBackendOfPublisher_OtherSessionFreed)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockHooksForSlowBackend hooks;
    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize(mock_slow_backend_vhost()));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    string query = "&dtls=false&encrypt=false";
    MockRtcClientForSession other, pub;
    HELPER_ASSERT_SUCCESS(s.offer(&other, "whip", sdp.create_chrome_publisher_offer_with_h264(), query, "other"));
    HELPER_ASSERT_SUCCESS(s.send(&other, s.ice_check(&other)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);

    hooks.delay_ = 200 * SRS_UTIME_MILLISECONDS;
    HELPER_ASSERT_SUCCESS(s.offer(&pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.send(&pub, s.ice_check(&pub)));
    hooks.wait_calls(2); // void
    EXPECT_EQ(2, hooks.calls_);

    s.remove(&pub);
    s.remove(&other);
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_FALSE(s.is_freed(&pub));
    EXPECT_TRUE(s.is_freed(&other)) << "another session waits for the backend of this publisher";

    srs_usleep(250 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.is_freed(&pub));
}

// As a NAT rebinding: the media follows the first check from the new port, before SRS answers it.
VOID TEST(RtcSessionCoroutineTest, PublisherMovesToAnotherPort_NoMediaLost)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    string query = "&dtls=false&encrypt=false";
    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(s.offer(&pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.offer(&play, "whep", sdp.create_chrome_player_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.send(&play, s.ice_check(&play)));
    HELPER_ASSERT_SUCCESS(s.send(&pub, s.ice_check(&pub)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    HELPER_ASSERT_SUCCESS(s.send(&pub, mock_video_packet(1000)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, mock_count_rtp(play.recv_all()));

    srs_close_stfd(pub.fd_);
    HELPER_ASSERT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &pub.fd_));
    HELPER_ASSERT_SUCCESS(s.send(&pub, s.ice_check(&pub)));
    for (int i = 1; i <= 5; i++) {
        HELPER_ASSERT_SUCCESS(s.send(&pub, mock_video_packet(1000 + i)));
    }
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(5, mock_count_rtp(play.recv_all()));
}

// The client sends media right after its last handshake packet, while the publish still waits for the backend.
VOID TEST(RtcSessionCoroutineTest, MediaDuringSlowBackend_PlayedInOrder)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockHooksForSlowBackend hooks;
    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize(mock_slow_backend_vhost()));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    string query = "&dtls=false&encrypt=false";
    MockRtcClientForSession pub, play;
    HELPER_ASSERT_SUCCESS(s.offer(&pub, "whip", sdp.create_chrome_publisher_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.offer(&play, "whep", sdp.create_chrome_player_offer_with_h264(), query));
    HELPER_ASSERT_SUCCESS(s.send(&play, s.ice_check(&play)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    play.recv_all();

    hooks.delay_ = 200 * SRS_UTIME_MILLISECONDS;
    HELPER_ASSERT_SUCCESS(s.send(&pub, s.ice_check(&pub)));
    hooks.wait_calls(1); // void
    EXPECT_EQ(1, mock_count_stun(pub.recv_all()));

    for (int i = 0; i < 30; i++) {
        HELPER_ASSERT_SUCCESS(s.send(&pub, mock_video_packet(1000 + i)));
    }
    srs_usleep(300 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, hooks.calls_);

    vector<uint16_t> seqs;
    vector<string> packets = play.recv_all();
    for (int i = 0; i < (int)packets.size(); i++) {
        string packet = packets.at(i);
        if (!srs_is_rtcp((uint8_t *)packet.data(), packet.size())) {
            seqs.push_back(srs_rtp_fast_parse_seq((char *)packet.data(), (int)packet.size()));
        }
    }
    ASSERT_EQ(30, (int)seqs.size());
    uint16_t first = seqs.at(0);
    for (int i = 0; i < (int)seqs.size(); i++) {
        uint16_t seq = seqs.at(i);
        EXPECT_EQ(first + i, (int)seq);
    }
}

VOID TEST(RtcSessionCoroutineTest, SilentClient_SessionFreedAtTimeout)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize("rtc { enabled on; stun_timeout 0.4; }"));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));

    // Each check keeps the session for another 400ms.
    for (int i = 0; i < 3; i++) {
        srs_usleep(200 * SRS_UTIME_MILLISECONDS);
        HELPER_ASSERT_SUCCESS(s.send(&c, s.ice_check(&c)));
    }
    srs_usleep(200 * SRS_UTIME_MILLISECONDS);
    s.sessions_->srs_update_rtc_sessions(); // void
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_FALSE(s.is_freed(&c));

    srs_usleep(400 * SRS_UTIME_MILLISECONDS);
    s.sessions_->srs_update_rtc_sessions(); // void
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.is_freed(&c));
}

// The session ends and is freed, as every connection does when its coroutine is interrupted.
VOID TEST(RtcSessionCoroutineTest, CoroutineInterrupted_SessionFreed)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize());
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));
    HELPER_ASSERT_SUCCESS(s.send(&c, s.ice_check(&c)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, mock_count_stun(c.recv_all()));

    SrsRtcConnection *session = dynamic_cast<SrsRtcConnection *>(s.sessions_->find_rtc_session_by_username(c.username_));
    ASSERT_TRUE(session != NULL);
    session->owner_coroutine_->interrupt(); // void
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.is_freed(&c));
}

// While a session is busy, such as in a slow hook, it keeps a limited number of packets, but never misses that its TCP
// connection closed.
VOID TEST(RtcSessionCoroutineTest, BusySession_PacketsLimited)
{
    MockRtcAsyncTaskExecutor exec;
    SrsUniquePtr<SrsRtcConnection> session(new SrsRtcConnection(&exec, SrsContextId()));

    string rtp = mock_video_packet(1000);
    MockUdpMuxSocket skt;
    skt.data_ = (char *)rtp.data();
    skt.size_ = (int)rtp.size();
    for (int i = 0; i < SRS_RTC_SESSION_MAX_PACKETS + 10; i++) {
        session->enqueue(SrsRtcSessionPacket::create_udp(&skt));
    }
    EXPECT_EQ(SRS_RTC_SESSION_MAX_PACKETS, (int)session->packets_.size());

    SrsRtcTcpConn conn;
    session->enqueue(SrsRtcSessionPacket::create_tcp_closed(&conn));
    EXPECT_EQ(SRS_RTC_SESSION_MAX_PACKETS + 1, (int)session->packets_.size());

    session->expire();
    session->enqueue(SrsRtcSessionPacket::create_udp(&skt));
    session->enqueue(SrsRtcSessionPacket::create_tcp_closed(&conn));
    EXPECT_EQ(SRS_RTC_SESSION_MAX_PACKETS + 1, (int)session->packets_.size());

    skt.data_ = NULL;
}

// The WebRTC TCP port, whose connections run as the server runs them.
class MockTcpPortForSession
{
public:
    MockRtcServerForSession *server_;
    srs_netfd_t lfd_;
    int port_;

public:
    MockTcpPortForSession(MockRtcServerForSession *server)
    {
        server_ = server;
        lfd_ = NULL;
        port_ = 0;
    }
    virtual ~MockTcpPortForSession()
    {
        srs_close_stfd(lfd_);
    }

public:
    srs_error_t listen()
    {
        return srs_utest_tcp_listen("127.0.0.1", &port_, &lfd_);
    }

    srs_error_t connect(srs_netfd_t *client)
    {
        srs_error_t err = srs_success;

        if ((err = srs_tcp_connect("127.0.0.1", port_, SRS_UTIME_SECONDS, client)) != srs_success) {
            return srs_error_wrap(err, "connect");
        }
        srs_netfd_t fd = srs_accept(lfd_, NULL, NULL, SRS_UTIME_SECONDS);
        if (!fd) {
            return srs_error_new(ERROR_SOCKET_ACCEPT, "accept");
        }

        SrsContextRestore(_srs_context->get_id());
        _srs_context->set_id(_srs_context->generate_id());

        SrsRtcTcpConn *conn = new SrsRtcTcpConn(new SrsTcpConnection(fd), "127.0.0.1", 50000);
        conn->assemble();

        SrsSharedResource<ISrsRtcTcpConn> *wrapper = new SrsSharedResource<ISrsRtcTcpConn>(conn);
        SrsExecutorCoroutine *executor = new SrsExecutorCoroutine(server_->manager_, wrapper, conn, conn);
        executor->assemble();
        conn->setup_owner(wrapper, executor, executor);

        server_->manager_->add(executor);
        return executor->start();
    }

    static bool send(srs_netfd_t fd, std::string packet)
    {
        string frame;
        frame.append(1, (char)(packet.size() >> 8));
        frame.append(1, (char)(packet.size() & 0xff));
        frame.append(packet);
        return st_write((st_netfd_t)fd, frame.data(), frame.size(), SRS_UTIME_SECONDS) == (ssize_t)frame.size();
    }

    static bool is_answered(srs_netfd_t fd)
    {
        char buf[1500];
        return srs_read(fd, buf, sizeof(buf), 100 * SRS_UTIME_MILLISECONDS) > 0;
    }
};

static std::string mock_check_with_wrong_password(MockRtcClientForSession *c)
{
    return stun_controlling_binding_request(c->username_, "not-the-password-of-the-answer", true);
}

// The publisher is gone, and another host that saw its username goes on with checks it can't sign.
VOID TEST(RtcSessionCoroutineTest, PublisherGoneChecksRefused_StreamFreed)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize("rtc { enabled on; stun_timeout 0.4; }"));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));
    HELPER_ASSERT_SUCCESS(s.send(&c, s.ice_check(&c)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(1, mock_count_stun(c.recv_all()));

    MockRtcClientForSession stranger;
    HELPER_ASSERT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &stranger.fd_));
    for (int i = 0; i < 8; i++) {
        HELPER_ASSERT_SUCCESS(s.send(&stranger, mock_check_with_wrong_password(&c)));
        srs_usleep(100 * SRS_UTIME_MILLISECONDS);
        s.sessions_->srs_update_rtc_sessions(); // void
    }
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(0, (int)stranger.recv_all().size());
    EXPECT_TRUE(s.is_freed(&c));

    MockRtcClientForSession next;
    HELPER_EXPECT_SUCCESS(s.offer(&next, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));
}

VOID TEST(RtcSessionCoroutineTest, TcpChecksRefused_StreamFreed)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize("rtc { enabled on; stun_timeout 0.4; }"));
    MockTcpPortForSession tcp(&s);
    HELPER_ASSERT_SUCCESS(tcp.listen());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));

    for (int i = 0; i < 8; i++) {
        srs_netfd_t fd = NULL;
        HELPER_ASSERT_SUCCESS(tcp.connect(&fd));
        EXPECT_TRUE(tcp.send(fd, mock_check_with_wrong_password(&c)));
        EXPECT_FALSE(tcp.is_answered(fd));
        srs_close_stfd(fd);
        srs_usleep(100 * SRS_UTIME_MILLISECONDS);
        s.sessions_->srs_update_rtc_sessions(); // void
    }
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(s.is_freed(&c));

    MockRtcClientForSession next;
    HELPER_EXPECT_SUCCESS(s.offer(&next, "whip", sdp.create_chrome_publisher_offer_with_h264(), ""));
}

// The session is in a slow hook when a TCP connection that can't sign its check comes before the client's.
VOID TEST(RtcSessionCoroutineTest, TcpCheckRefusedWhileBusy_ClientConnects)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockHooksForSlowBackend hooks;
    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize(mock_slow_backend_vhost()));
    MockUdpListenerForSession listener(&s);
    HELPER_ASSERT_SUCCESS(listener.trd_->start());
    MockTcpPortForSession tcp(&s);
    HELPER_ASSERT_SUCCESS(tcp.listen());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), "&dtls=false&encrypt=false"));
    hooks.delay_ = 300 * SRS_UTIME_MILLISECONDS;
    HELPER_ASSERT_SUCCESS(s.send(&c, s.ice_check(&c)));
    hooks.wait_calls(1); // void
    EXPECT_EQ(1, hooks.calls_);

    srs_netfd_t stranger = NULL, client = NULL;
    HELPER_ASSERT_SUCCESS(tcp.connect(&stranger));
    EXPECT_TRUE(tcp.send(stranger, mock_check_with_wrong_password(&c)));
    srs_usleep(50 * SRS_UTIME_MILLISECONDS);

    HELPER_ASSERT_SUCCESS(tcp.connect(&client));
    EXPECT_TRUE(tcp.send(client, s.ice_check(&c)));
    srs_usleep(300 * SRS_UTIME_MILLISECONDS);
    EXPECT_TRUE(tcp.is_answered(client));

    srs_close_stfd(stranger);
    srs_close_stfd(client);
}

// The client sends more packets over TCP than a session keeps, while the session is in a slow hook, or in one burst.
static void mock_publish_over_tcp(srs_utime_t backend, int nn_packets)
{
    srs_error_t err;

    SrsContextRestore(_srs_context->get_id());

    MockHooksForSlowBackend hooks;
    MockRtcServerForSession s;
    HELPER_ASSERT_SUCCESS(s.initialize(mock_slow_backend_vhost()));
    MockTcpPortForSession tcp(&s);
    HELPER_ASSERT_SUCCESS(tcp.listen());

    MockSdpFactory sdp;
    MockRtcClientForSession c;
    HELPER_ASSERT_SUCCESS(s.offer(&c, "whip", sdp.create_chrome_publisher_offer_with_h264(), "&dtls=false&encrypt=false"));

    SrsRtcConnection *session = dynamic_cast<SrsRtcConnection *>(s.sessions_->find_rtc_session_by_username(c.username_));
    ASSERT_TRUE(session != NULL);
    SrsSharedPtr<SrsRtcSource> source = s.sources_->fetch(session->req_);
    ISrsRtcConsumer *consumer_raw = NULL;
    HELPER_ASSERT_SUCCESS(source->create_consumer(consumer_raw));
    SrsUniquePtr<SrsRtcConsumer> consumer(dynamic_cast<SrsRtcConsumer *>(consumer_raw));

    hooks.delay_ = backend;
    srs_netfd_t fd = NULL;
    HELPER_ASSERT_SUCCESS(tcp.connect(&fd));
    EXPECT_TRUE(tcp.send(fd, s.ice_check(&c)));
    hooks.wait_calls(1); // void
    EXPECT_EQ(1, hooks.calls_);

    for (int i = 0; i < nn_packets; i++) {
        EXPECT_TRUE(tcp.send(fd, mock_video_packet(1000 + i)));
    }
    srs_usleep(backend + 300 * SRS_UTIME_MILLISECONDS);

    int nn_received = 0;
    while (true) {
        SrsRtpPacket *pkt = NULL;
        HELPER_ASSERT_SUCCESS(consumer->dump_packet(&pkt));
        if (!pkt) {
            break;
        }
        EXPECT_EQ((uint16_t)(1000 + nn_received), pkt->header_.get_sequence());
        nn_received++;
        srs_freep(pkt);
    }
    EXPECT_EQ(nn_packets, nn_received);

    srs_close_stfd(fd);
}

VOID TEST(RtcSessionCoroutineTest, TcpMediaDuringSlowBackend_NoneLost)
{
    mock_publish_over_tcp(300 * SRS_UTIME_MILLISECONDS, SRS_RTC_SESSION_MAX_PACKETS + 1000);
}

VOID TEST(RtcSessionCoroutineTest, TcpMediaInOneBurst_NoneLost)
{
    mock_publish_over_tcp(0, SRS_RTC_SESSION_MAX_PACKETS + 1000);
}
