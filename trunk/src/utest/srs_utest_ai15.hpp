//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI15_HPP
#define SRS_UTEST_AI15_HPP

/*
#include <srs_utest_ai15.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_coworkers.hpp>
#include <srs_app_factory.hpp>
#include <srs_app_heartbeat.hpp>
#include <srs_app_http_conn.hpp>
#include <srs_app_ingest.hpp>
#include <srs_app_mpegts_udp.hpp>
#include <srs_app_rtc_server.hpp>
#include <srs_app_rtmp_conn.hpp>
#include <srs_app_security.hpp>
#include <srs_app_server.hpp>
#include <srs_app_srt_server.hpp>
#include <srs_kernel_hourglass.hpp>
#include <srs_protocol_http_stack.hpp>
#include <srs_utest_ai11.hpp>

// Mock config for testing SrsServer::listen()
class MockAppConfigForServerListen : public MockAppConfig
{
public:
    std::vector<std::string> rtmp_listens_;
    bool rtmps_enabled_;
    std::vector<std::string> rtmps_listens_;
    bool http_api_enabled_;
    std::vector<std::string> http_api_listens_;
    bool https_api_enabled_;
    std::vector<std::string> https_api_listens_;
    bool http_stream_enabled_;
    std::vector<std::string> http_stream_listens_;
    bool https_stream_enabled_;
    std::vector<std::string> https_stream_listens_;
    bool rtc_server_tcp_enabled_;
    std::vector<std::string> rtc_server_tcp_listens_;
    std::string rtc_server_protocol_;
    bool rtsp_server_enabled_;
    std::vector<std::string> rtsp_server_listens_;
    bool exporter_enabled_;
    std::string exporter_listen_;
    std::vector<std::string> rtc_server_listens_;
    int rtc_server_reuseport_;
    std::vector<std::string> srt_listens_;
    // The stream caster directives, not owned.
    std::vector<SrsConfDirective *> stream_casters_;

public:
    MockAppConfigForServerListen();
    virtual ~MockAppConfigForServerListen();

public:
    virtual std::vector<std::string> get_listens();
    virtual bool get_rtmps_enabled();
    virtual std::vector<std::string> get_rtmps_listen();
    virtual bool get_http_api_enabled();
    virtual std::vector<std::string> get_http_api_listens();
    virtual bool get_https_api_enabled();
    virtual std::vector<std::string> get_https_api_listens();
    virtual bool get_http_stream_enabled();
    virtual std::vector<std::string> get_http_stream_listens();
    virtual bool get_https_stream_enabled();
    virtual std::vector<std::string> get_https_stream_listens();
    virtual bool get_rtc_server_tcp_enabled();
    virtual std::vector<std::string> get_rtc_server_tcp_listens();
    virtual std::string get_rtc_server_protocol();
    virtual bool get_rtsp_server_enabled();
    virtual std::vector<std::string> get_rtsp_server_listens();
    virtual bool get_exporter_enabled();
    virtual std::string get_exporter_listen();
    virtual std::vector<std::string> get_rtc_server_listens();
    virtual int get_rtc_server_reuseport();
    virtual std::vector<std::string> get_srt_listens();
    virtual std::vector<SrsConfDirective *> get_stream_casters();
    virtual bool get_stream_caster_enabled(SrsConfDirective *conf);
    virtual std::string get_stream_caster_engine(SrsConfDirective *conf);
};

// Mock PID file locker for testing SrsServer::initialize()
class MockPidFileLocker : public ISrsPidFileLocker
{
public:
    int acquire_count_;
    // The error acquire() returns, owned by the caller once returned.
    srs_error_t acquire_error_;

public:
    MockPidFileLocker();
    virtual ~MockPidFileLocker();

public:
    virtual srs_error_t acquire();
};

// Mock ISrsLog for testing SrsServer::on_signal()
class MockLogForSignal : public ISrsLog
{
public:
    int reopen_count_;
    // The error logs, the tag of the last one, and the text of each.
    int error_count_;
    std::string last_error_tag_;
    std::vector<std::string> errors_;
    // The warning logs, the tag of the last one, and the text of each.
    int warn_count_;
    std::string last_warn_tag_;
    std::vector<std::string> warns_;
    // The text of each trace log.
    std::vector<std::string> traces_;

public:
    MockLogForSignal();
    virtual ~MockLogForSignal();

public:
    virtual srs_error_t initialize();
    virtual void reopen();
    virtual void log(SrsLogLevel level, const char *tag, const SrsContextId &context_id, const char *fmt, va_list args);
};

// Mock ISrsAppConfig for testing SrsServer::on_signal()
class MockAppConfigForSignal : public MockAppConfig
{
public:
    bool force_grace_quit_;

public:
    MockAppConfigForSignal();
    virtual ~MockAppConfigForSignal();

public:
    virtual bool is_force_grace_quit();
};

// Mock ISrsAppConfig for testing SrsPidFileLocker with a pid file.
class MockAppConfigForPidFile : public MockAppConfig
{
public:
    std::string pid_file_;

public:
    MockAppConfigForPidFile(std::string pid_file);
    virtual ~MockAppConfigForPidFile();

public:
    virtual std::string get_pid_file();
};

// Mock ISrsAppConfig for testing SrsServer::do2_cycle()
class MockAppConfigForDo2Cycle : public MockAppConfig
{
public:
    srs_error_t reload_error_;
    srs_error_t persistence_error_;
    int reload_count_;
    int persistence_count_;
    SrsReloadState reload_state_;

public:
    MockAppConfigForDo2Cycle();
    virtual ~MockAppConfigForDo2Cycle();

public:
    virtual srs_error_t reload(SrsReloadState *pstate);
    virtual srs_error_t persistence();
    void reset();
};

// Mock ISrsReloadStatus for testing SrsServer::do2_cycle() and SrsGoApiRaw::serve_http()
class MockReloadStatusForServer : public ISrsReloadStatus
{
public:
    // When set, each call records how many reloads the config had done by then.
    MockAppConfigForDo2Cycle *config_;
    int reset_count_;
    int reload_count_at_reset_;
    int update_count_;
    int reload_count_at_update_;
    SrsReloadState update_state_;
    int update_error_code_;
    // What the getters answer.
    SrsReloadState state_;
    srs_error_t err_;
    std::string id_;

public:
    MockReloadStatusForServer();
    virtual ~MockReloadStatusForServer();

public:
    virtual void reset();
    virtual void update(SrsReloadState state, srs_error_t err);
    virtual SrsReloadState state();
    virtual srs_error_t error();
    virtual std::string id();
};

// Mock ISrsRtcBlackhole for testing SrsServer::initialize()
class MockRtcBlackholeForServer : public ISrsRtcBlackhole
{
public:
    int initialize_count_;
    // The error initialize() returns, owned by the caller once returned.
    srs_error_t initialize_error_;

public:
    MockRtcBlackholeForServer();
    virtual ~MockRtcBlackholeForServer();

public:
    virtual srs_error_t initialize();
    virtual void sendto(void *data, int len);
};

// Mock ISrsSrtEventLoop for testing SrsServer::initialize()
class MockSrtEventLoopForServer : public ISrsSrtEventLoop
{
public:
    // The calls in order, such as "initialize,start".
    std::string calls_;
    // The errors initialize() and start() return, owned by the caller once returned.
    srs_error_t initialize_error_;
    srs_error_t start_error_;
    // The poller poller() returns, not owned.
    ISrsSrtPoller *poller_;

public:
    MockSrtEventLoopForServer();
    virtual ~MockSrtEventLoopForServer();

public:
    virtual srs_error_t initialize();
    virtual srs_error_t start();
    virtual ISrsSrtPoller *poller();
};

// Mock multiple TCP listeners for testing which listeners SrsServer::listen() starts and dispose() closes.
class MockTcpListenersForServer : public SrsMultipleTcpListeners
{
public:
    int add_count_;
    std::vector<std::string> endpoints_;
    std::string label_;
    int listen_count_;
    int close_count_;
    // The error listen() returns, owned by the caller once returned.
    srs_error_t listen_error_;

public:
    MockTcpListenersForServer();
    virtual ~MockTcpListenersForServer();

public:
    virtual ISrsIpListener *add(const std::vector<std::string> &endpoints);
    virtual ISrsListener *set_label(const std::string &label);
    virtual srs_error_t listen();
    virtual void close();
};

// Mock TCP listener for testing how SrsServer::listen() starts the exporter and dispose() closes it.
class MockTcpListenerForServer : public SrsTcpListener
{
public:
    std::string endpoint_ip_;
    int endpoint_port_;
    std::string set_label_;
    int listen_count_;
    int close_count_;
    // The error listen() returns, owned by the caller once returned.
    srs_error_t listen_error_;

public:
    MockTcpListenerForServer();
    virtual ~MockTcpListenerForServer();

public:
    virtual ISrsListener *set_endpoint(const std::string &i, int p);
    virtual ISrsListener *set_label(const std::string &label);
    virtual srs_error_t listen();
    virtual void close();
};

// Mock MPEG-TS over UDP stream caster for testing how SrsServer::listen() starts it and dispose() closes it.
class MockUdpCasterListenerForServer : public SrsUdpCasterListener
{
public:
    int assemble_count_;
    int initialize_count_;
    SrsConfDirective *initialize_conf_;
    int listen_count_;
    int close_count_;
    // The error initialize() returns, owned by the caller once returned.
    srs_error_t initialize_error_;
    // The error listen() returns, owned by the caller once returned.
    srs_error_t listen_error_;

public:
    MockUdpCasterListenerForServer();
    virtual ~MockUdpCasterListenerForServer();

public:
    virtual void assemble();
    virtual srs_error_t initialize(SrsConfDirective *conf);
    virtual srs_error_t listen();
    virtual void close();
};

// Build a stream_caster directive with the given engine and enabled switch, owned by the caller.
extern SrsConfDirective *mock_server_stream_caster_conf(const std::string &engine, bool enabled);

class MockAppFactoryForServerRtcUdp;

// Mock WebRTC UDP listener for testing how SrsServer::listen_rtc_udp() creates, starts and frees it.
class MockUdpMuxListenerForServer : public ISrsUdpMuxListener
{
public:
    // The factory that created it, which records the destruction.
    MockAppFactoryForServerRtcUdp *factory_;
    ISrsUdpMuxHandler *handler_;
    std::string ip_;
    int port_;
    int listen_count_;
    // The error listen() returns, owned by the caller once returned.
    srs_error_t listen_error_;

public:
    MockUdpMuxListenerForServer(MockAppFactoryForServerRtcUdp *factory, ISrsUdpMuxHandler *h, std::string i, int p);
    virtual ~MockUdpMuxListenerForServer();

public:
    virtual srs_error_t listen();
    virtual int fd();
};

// Mock ISrsAppFactory for testing which WebRTC UDP listeners SrsServer::listen_rtc_udp() creates.
class MockAppFactoryForServerRtcUdp : public SrsAppFactory
{
public:
    // The listeners created, owned by the server.
    std::vector<MockUdpMuxListenerForServer *> listeners_;
    int destroyed_count_;
    // Which created listener fails to listen, starting at 0, or -1 for none.
    int fail_at_;

public:
    MockAppFactoryForServerRtcUdp();
    virtual ~MockAppFactoryForServerRtcUdp();

public:
    virtual ISrsUdpMuxListener *create_udp_mux_listener(ISrsUdpMuxHandler *handler, std::string ip, int port);
};

class MockAppFactoryForServerSrt;

// Mock SRT acceptor for testing how SrsServer::listen_srt_mpegts() creates, starts and frees it.
class MockSrtAcceptorForServer : public ISrsSrtAcceptor
{
public:
    // The factory that created it, which records the destruction.
    MockAppFactoryForServerSrt *factory_;
    ISrsSrtClientHandler *handler_;
    std::string ip_;
    int port_;
    int listen_count_;
    // The error listen() returns, owned by the caller once returned.
    srs_error_t listen_error_;

public:
    MockSrtAcceptorForServer(MockAppFactoryForServerSrt *factory, ISrsSrtClientHandler *h);
    virtual ~MockSrtAcceptorForServer();

public:
    virtual srs_error_t listen(std::string ip, int port);
};

// Mock ISrsAppFactory for testing which SRT acceptors SrsServer::listen_srt_mpegts() creates.
class MockAppFactoryForServerSrt : public SrsAppFactory
{
public:
    // The acceptors created, owned by the server.
    std::vector<MockSrtAcceptorForServer *> acceptors_;
    int destroyed_count_;
    // The indexes of the created acceptors that fail to listen, starting at 0.
    std::vector<int> fail_at_;

public:
    MockAppFactoryForServerSrt();
    virtual ~MockAppFactoryForServerSrt();

public:
    virtual ISrsSrtAcceptor *create_srt_acceptor(ISrsSrtClientHandler *handler);
};

// Mock HTTP server for testing how SrsServer assembles, initializes, mounts and unmounts its HTTP server.
class MockHttpServerForServer : public SrsHttpServer
{
public:
    int assemble_count_;
    int initialize_count_;
    // The error initialize() returns, owned by the caller once returned.
    srs_error_t initialize_error_;
    int mount_count_;
    int unmount_count_;
    ISrsRequest *mount_request_;
    ISrsRequest *unmount_request_;
    // The error http_mount() returns, owned by the caller once returned.
    srs_error_t mount_error_;

public:
    MockHttpServerForServer();
    virtual ~MockHttpServerForServer();

public:
    virtual void assemble();
    virtual srs_error_t initialize();
    virtual srs_error_t http_mount(ISrsRequest *r);
    virtual void http_unmount(ISrsRequest *r);
};

// Mock coworkers for testing how SrsServer records a published stream and removes it on unpublish.
class MockCoWorkersForServer : public ISrsCoWorkers
{
public:
    int publish_count_;
    int unpublish_count_;
    ISrsRequest *publish_request_;
    ISrsRequest *unpublish_request_;
    // The error on_publish() returns, owned by the caller once returned.
    srs_error_t publish_error_;

public:
    MockCoWorkersForServer();
    virtual ~MockCoWorkersForServer();

public:
    virtual SrsJsonAny *dumps(std::string vhost, std::string coworker, std::string app, std::string stream);
    virtual srs_error_t on_publish(ISrsRequest *r);
    virtual void on_unpublish(ISrsRequest *r);
};

// Mock signal manager for testing how SrsServer initializes and starts its signal manager.
class MockSignalManagerForServer : public ISrsSignalManager
{
public:
    int assemble_count_;
    int initialize_count_;
    int start_count_;
    // The errors initialize() and start() return, owned by the caller once returned.
    srs_error_t initialize_error_;
    srs_error_t start_error_;

public:
    MockSignalManagerForServer();
    virtual ~MockSignalManagerForServer();

public:
    virtual void assemble();
    virtual srs_error_t initialize();
    virtual srs_error_t start();
};

// Mock ingester for testing how SrsServer starts, stops and disposes its ingester.
class MockIngesterForServer : public ISrsIngester
{
public:
    int assemble_count_;
    int dispose_count_;
    int start_count_;
    int stop_count_;
    // The error start() returns, owned by the caller once returned.
    srs_error_t start_error_;

public:
    MockIngesterForServer();
    virtual ~MockIngesterForServer();

public:
    virtual void assemble();
    virtual void dispose();
    virtual srs_error_t start();
    virtual void stop();
};

// Mock ISrsHourGlass for testing SrsServer::setup_ticks()
class MockHourGlassForSetupTicks : public ISrsHourGlass
{
public:
    int tick_count_;
    int start_count_;
    std::vector<int> tick_events_;
    std::vector<srs_utime_t> tick_intervals_;

public:
    MockHourGlassForSetupTicks();
    virtual ~MockHourGlassForSetupTicks();

public:
    virtual srs_error_t start();
    virtual void stop();
    virtual srs_error_t tick(srs_utime_t interval);
    virtual srs_error_t tick(int event, srs_utime_t interval);
    virtual void untick(int event);
};

// Mock ISrsAppFactory for testing SrsServer::setup_ticks()
class MockAppFactoryForSetupTicks : public SrsAppFactory
{
public:
    MockHourGlassForSetupTicks *mock_hourglass_;

public:
    MockAppFactoryForSetupTicks();
    virtual ~MockAppFactoryForSetupTicks();

public:
    virtual ISrsHourGlass *create_hourglass(const std::string &name, ISrsHourGlassHandler *handler, srs_utime_t interval);
};

// Mock ISrsAppConfig for testing SrsServer::setup_ticks()
class MockAppConfigForSetupTicks : public MockAppConfig
{
public:
    bool stats_enabled_;
    bool heartbeat_enabled_;
    srs_utime_t heartbeat_interval_;

public:
    MockAppConfigForSetupTicks();
    virtual ~MockAppConfigForSetupTicks();

public:
    virtual bool get_stats_enabled();
    virtual bool get_heartbeat_enabled();
    virtual srs_utime_t get_heartbeat_interval();
};

// Mock ISrsRtcSessionManager for testing how SrsServer reaches its RTC session manager.
class MockRtcSessionManagerForNotify : public ISrsRtcSessionManager
{
public:
    int update_rtc_sessions_count_;
    int initialize_count_;
    // The error initialize() returns, owned by the caller once returned.
    srs_error_t initialize_error_;
    int find_count_;
    std::string find_ufrag_;
    // The session find_rtc_session_by_username() returns, not owned.
    ISrsRtcConnection *find_session_;
    int create_count_;
    SrsRtcUserConfig *create_ruc_;
    SrsSdp *create_local_sdp_;
    // The session create_rtc_session() returns, not owned.
    ISrsRtcConnection *create_session_;
    // The error create_rtc_session() returns, owned by the caller once returned.
    srs_error_t create_error_;
    int on_udp_packet_count_;
    ISrsUdpMuxSocket *on_udp_packet_skt_;
    // The error on_udp_packet() returns, owned by the caller once returned.
    srs_error_t on_udp_packet_error_;

public:
    MockRtcSessionManagerForNotify();
    virtual ~MockRtcSessionManagerForNotify();

public:
    virtual srs_error_t initialize();
    virtual ISrsRtcConnection *find_rtc_session_by_username(const std::string &ufrag);
    virtual srs_error_t create_rtc_session(SrsRtcUserConfig *ruc, SrsSdp &local_sdp, ISrsRtcConnection **psession);
    virtual void srs_update_rtc_sessions();
    virtual srs_error_t on_udp_packet(ISrsUdpMuxSocket *skt);
};

// Mock ISrsHttpHeartbeat for testing SrsServer::notify()
class MockHttpHeartbeatForNotify : public ISrsHttpHeartbeat
{
public:
    int heartbeat_count_;

public:
    MockHttpHeartbeatForNotify();
    virtual ~MockHttpHeartbeatForNotify();

public:
    virtual void heartbeat();
};

// Mock connection manager for testing SrsServer::resample_kbps()
class MockConnectionManagerForResampleKbps : public ISrsResourceManager
{
public:
    std::vector<ISrsResource *> connections_;

public:
    MockConnectionManagerForResampleKbps();
    virtual ~MockConnectionManagerForResampleKbps();

public:
    virtual srs_error_t start();
    virtual bool empty();
    virtual size_t size();
    virtual void add(ISrsResource *conn, bool *exists = NULL);
    virtual void add_with_id(const std::string &id, ISrsResource *conn);
    virtual void add_with_fast_id(uint64_t id, ISrsResource *conn);
    virtual void add_with_name(const std::string &name, ISrsResource *conn);
    virtual ISrsResource *at(int index);
    virtual ISrsResource *find_by_id(std::string id);
    virtual ISrsResource *find_by_fast_id(uint64_t id);
    virtual ISrsResource *find_by_name(std::string name);
    virtual void remove(ISrsResource *c);
    virtual void subscribe(ISrsDisposingHandler *h);
    virtual void unsubscribe(ISrsDisposingHandler *h);
};

// Mock statistic for testing SrsServer::resample_kbps()
class MockStatisticForResampleKbps : public ISrsStatistic
{
public:
    int kbps_add_delta_count_;
    int kbps_sample_count_;

public:
    MockStatisticForResampleKbps();
    virtual ~MockStatisticForResampleKbps();

public:
    virtual void on_disconnect(std::string id, srs_error_t err);
    virtual srs_error_t on_client(std::string id, ISrsRequest *req, ISrsExpire *conn, SrsRtmpConnType type);
    virtual srs_error_t on_video_info(ISrsRequest *req, SrsVideoCodecId vcodec, int avc_profile, int avc_level, int width, int height);
    virtual srs_error_t on_audio_info(ISrsRequest *req, SrsAudioCodecId acodec, SrsAudioSampleRate asample_rate, SrsAudioChannels asound_type, SrsAacObjectType aac_object);
    virtual void on_stream_publish(ISrsRequest *req, std::string publisher_id);
    virtual void on_stream_close(ISrsRequest *req);
    virtual void kbps_add_delta(std::string id, ISrsKbpsDelta *delta);
    virtual void kbps_sample();
    virtual srs_error_t on_video_frames(ISrsRequest *req, int nb_frames);
    virtual srs_error_t on_audio_frames(ISrsRequest *req, int nb_frames);
    virtual std::string server_id();
    virtual std::string service_id();
    virtual std::string service_pid();
    virtual SrsStatisticVhost *find_vhost_by_id(std::string vid);
    virtual SrsStatisticStream *find_stream(std::string sid);
    virtual SrsStatisticStream *find_stream_by_url(std::string url);
    virtual SrsStatisticClient *find_client(std::string client_id);
    virtual srs_error_t dumps_vhosts(SrsJsonArray *arr);
    virtual srs_error_t dumps_streams(SrsJsonArray *arr, int start, int count);
    virtual srs_error_t dumps_clients(SrsJsonArray *arr, int start, int count);
    virtual srs_error_t dumps_forwards(SrsJsonArray *arr, std::string stream_id, int start, int count);
    virtual int count_forwards(std::string stream_id);
    virtual SrsStatisticForward *find_forward(std::string forward_id);
    virtual void on_forward_start(std::string id, ISrsRequest *req, std::string url);
    virtual void on_forward_state(std::string id, SrsForwardState state);
    virtual void on_forward_error(std::string id, std::string error);
    virtual void on_forward_send(std::string id, int64_t bytes);
    virtual void on_forward_stop(std::string id);
    virtual srs_error_t dumps_metrics(int64_t &send_bytes, int64_t &recv_bytes, int64_t &nstreams, int64_t &nclients, int64_t &total_nclients, int64_t &nerrs);
    void reset();
};

// Mock config for testing SrsServer::on_before_connection()
class MockAppConfigForConnectionLimit : public MockAppConfig
{
public:
    int max_connections_;

public:
    MockAppConfigForConnectionLimit();
    virtual ~MockAppConfigForConnectionLimit();

public:
    virtual int get_max_connections();
};

// Mock connection manager for testing SrsServer::on_before_connection()
class MockConnectionManagerForConnectionLimit : public ISrsResourceManager
{
public:
    size_t connection_count_;

public:
    MockConnectionManagerForConnectionLimit();
    virtual ~MockConnectionManagerForConnectionLimit();

public:
    virtual srs_error_t start();
    virtual bool empty();
    virtual size_t size();
    virtual void add(ISrsResource *conn, bool *exists = NULL);
    virtual void add_with_id(const std::string &id, ISrsResource *conn);
    virtual void add_with_fast_id(uint64_t id, ISrsResource *conn);
    virtual void add_with_name(const std::string &name, ISrsResource *conn);
    virtual ISrsResource *at(int index);
    virtual ISrsResource *find_by_id(std::string id);
    virtual ISrsResource *find_by_fast_id(uint64_t id);
    virtual ISrsResource *find_by_name(std::string name);
    virtual void remove(ISrsResource *c);
    virtual void subscribe(ISrsDisposingHandler *h);
    virtual void unsubscribe(ISrsDisposingHandler *h);
};

// Mock config for testing SrsRtmpConn constructor and assemble()
class MockAppConfigForRtmpConn : public MockAppConfig
{
public:
    int subscribe_count_;
    int unsubscribe_count_;
    ISrsReloadHandler *last_subscribed_handler_;
    SrsConfDirective *vhost_directive_;
    bool origin_cluster_;

public:
    MockAppConfigForRtmpConn();
    virtual ~MockAppConfigForRtmpConn();

public:
    virtual void subscribe(ISrsReloadHandler *handler);
    virtual void unsubscribe(ISrsReloadHandler *handler);
    virtual SrsConfDirective *get_vhost(std::string vhost, bool try_default_vhost = true);
    virtual bool get_vhost_origin_cluster(std::string vhost);
    void reset();
};

// Mock RTMP server of a player that has sent messages SRS has not read yet.
class MockRtmpServerForUnreadMessages : public MockRtmpServer
{
public:
    // The messages the player has sent and SRS has not read; -1 for a player that never stops sending.
    int unread_;
    int recv_count_;
    srs_utime_t recv_timeout_;

public:
    MockRtmpServerForUnreadMessages();
    virtual ~MockRtmpServerForUnreadMessages();

public:
    virtual void set_recv_timeout(srs_utime_t tm);
    virtual srs_error_t recv_message(SrsRtmpCommonMessage **pmsg);
};

// Mock ISrsCoroutine for testing SrsRtmpConn::service_cycle()
class MockCoroutineForRtmpConn : public ISrsCoroutine
{
public:
    srs_error_t pull_error_;
    int pull_count_;
    int interrupt_count_;

public:
    MockCoroutineForRtmpConn();
    virtual ~MockCoroutineForRtmpConn();

public:
    virtual srs_error_t start();
    virtual void stop();
    virtual void interrupt();
    virtual srs_error_t pull();
    virtual const SrsContextId &cid();
    virtual void set_cid(const SrsContextId &cid);
};

// Mock ISrsContext for testing SrsRtmpConn::assemble()
class MockContextForRtmpConn : public ISrsContext
{
public:
    SrsContextId id_;
    int generate_id_count_;
    int set_id_count_;

public:
    MockContextForRtmpConn();
    virtual ~MockContextForRtmpConn();

public:
    virtual SrsContextId generate_id();
    virtual const SrsContextId &get_id();
    virtual const SrsContextId &set_id(const SrsContextId &v);
};

// Mock ISrsAppFactory for testing SrsRtmpConn::assemble()
class MockAppFactoryForRtmpConn : public SrsAppFactory
{
public:
    // The coroutine returned by the factory, borrowed and not owned by the mock.
    ISrsCoroutine *coroutine_;
    // What the factory was asked to create.
    int create_coroutine_count_;
    std::string coroutine_name_;
    ISrsCoroutineHandler *coroutine_handler_;
    SrsContextId coroutine_cid_;

public:
    MockAppFactoryForRtmpConn();
    virtual ~MockAppFactoryForRtmpConn();

public:
    virtual ISrsCoroutine *create_coroutine(const std::string &name, ISrsCoroutineHandler *handler, SrsContextId cid);
};

// Mock ISrsRtmpTransport for testing SrsRtmpConn::do_cycle()
class MockRtmpTransportForDoCycle : public ISrsRtmpTransport
{
public:
    int io_count_;

public:
    MockRtmpTransportForDoCycle();
    virtual ~MockRtmpTransportForDoCycle();

public:
    virtual srs_netfd_t fd();
    virtual int osfd();
    virtual ISrsProtocolReadWriter *io();
    virtual srs_error_t handshake();
    virtual const char *transport_type();
    virtual srs_error_t set_socket_buffer(srs_utime_t buffer_v);
    virtual srs_error_t set_tcp_nodelay(bool v);
    virtual int64_t get_recv_bytes();
    virtual int64_t get_send_bytes();
};

// Mock SrsRtmpConsumer for testing SrsRtmpConn::process_play_control_msg()
class MockRtmpConsumerForPlayControl : public SrsRtmpConsumer
{
public:
    int on_play_client_pause_count_;
    bool last_pause_state_;

public:
    MockRtmpConsumerForPlayControl(ISrsRtmpSource *source);
    virtual ~MockRtmpConsumerForPlayControl();

public:
    virtual srs_error_t on_play_client_pause(bool is_pause);
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_connect()
class MockAppConfigForHttpHooksOnConnect : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_connect_directive_;

public:
    MockAppConfigForHttpHooksOnConnect();
    virtual ~MockAppConfigForHttpHooksOnConnect();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_connect(std::string vhost);
};

// Mock ISrsHttpHooks for testing SrsRtmpConn::http_hooks_on_connect() and http_hooks_on_close()
class MockHttpHooksForOnConnect : public ISrsHttpHooks
{
public:
    std::vector<std::pair<std::string, ISrsRequest *> > on_connect_calls_;
    int on_connect_count_;
    srs_error_t on_connect_error_;

    // For on_close tracking
    struct OnCloseCall {
        std::string url_;
        ISrsRequest *req_;
        int64_t send_bytes_;
        int64_t recv_bytes_;
    };
    std::vector<OnCloseCall> on_close_calls_;
    int on_close_count_;

    // For on_unpublish tracking
    std::vector<std::pair<std::string, ISrsRequest *> > on_unpublish_calls_;
    int on_unpublish_count_;

    // For on_stop tracking
    std::vector<std::pair<std::string, ISrsRequest *> > on_stop_calls_;
    int on_stop_count_;

public:
    MockHttpHooksForOnConnect();
    virtual ~MockHttpHooksForOnConnect();

public:
    virtual srs_error_t on_connect(std::string url, ISrsRequest *req);
    virtual void on_close(std::string url, ISrsRequest *req, int64_t send_bytes, int64_t recv_bytes);
    virtual srs_error_t on_publish(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_unpublish(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_play(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_stop(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_dvr(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_hls(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, std::string ts_url,
                               std::string m3u8, std::string m3u8_url, int sn, srs_utime_t duration);
    virtual srs_error_t on_hls_notify(SrsContextId cid, std::string url, ISrsRequest *req, std::string ts_url, int nb_notify);
    virtual srs_error_t discover_co_workers(std::string url, std::string &host, int &port);
    virtual srs_error_t on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls);

    void reset();
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_close()
class MockAppConfigForHttpHooksOnClose : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_close_directive_;

public:
    MockAppConfigForHttpHooksOnClose();
    virtual ~MockAppConfigForHttpHooksOnClose();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_close(std::string vhost);
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_publish()
class MockAppConfigForHttpHooksOnPublish : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_publish_directive_;

public:
    MockAppConfigForHttpHooksOnPublish();
    virtual ~MockAppConfigForHttpHooksOnPublish();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_publish(std::string vhost);
};

// Mock ISrsHttpHooks for testing SrsRtmpConn::http_hooks_on_publish()
class MockHttpHooksForOnPublish : public ISrsHttpHooks
{
public:
    std::vector<std::pair<std::string, ISrsRequest *> > on_publish_calls_;
    int on_publish_count_;
    srs_error_t on_publish_error_;

public:
    MockHttpHooksForOnPublish();
    virtual ~MockHttpHooksForOnPublish();

public:
    virtual srs_error_t on_connect(std::string url, ISrsRequest *req);
    virtual void on_close(std::string url, ISrsRequest *req, int64_t send_bytes, int64_t recv_bytes);
    virtual srs_error_t on_publish(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_unpublish(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_play(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_stop(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_dvr(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_hls(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, std::string ts_url,
                               std::string m3u8, std::string m3u8_url, int sn, srs_utime_t duration);
    virtual srs_error_t on_hls_notify(SrsContextId cid, std::string url, ISrsRequest *req, std::string ts_url, int nb_notify);
    virtual srs_error_t discover_co_workers(std::string url, std::string &host, int &port);
    virtual srs_error_t on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls);

    void reset();
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_unpublish()
class MockAppConfigForHttpHooksOnUnpublish : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_unpublish_directive_;

public:
    MockAppConfigForHttpHooksOnUnpublish();
    virtual ~MockAppConfigForHttpHooksOnUnpublish();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_unpublish(std::string vhost);
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_stop()
class MockAppConfigForHttpHooksOnStop : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_stop_directive_;

public:
    MockAppConfigForHttpHooksOnStop();
    virtual ~MockAppConfigForHttpHooksOnStop();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_stop(std::string vhost);
};

// Mock ISrsAppConfig for testing SrsRtmpConn::http_hooks_on_play()
class MockAppConfigForHttpHooksOnPlay : public MockAppConfig
{
public:
    bool http_hooks_enabled_;
    SrsConfDirective *on_play_directive_;

public:
    MockAppConfigForHttpHooksOnPlay();
    virtual ~MockAppConfigForHttpHooksOnPlay();

public:
    virtual bool get_vhost_http_hooks_enabled(std::string vhost);
    virtual SrsConfDirective *get_vhost_on_play(std::string vhost);
};

// Mock ISrsHttpHooks for testing SrsRtmpConn::http_hooks_on_play()
class MockHttpHooksForOnPlay : public ISrsHttpHooks
{
public:
    std::vector<std::pair<std::string, ISrsRequest *> > on_play_calls_;
    int on_play_count_;
    srs_error_t on_play_error_;

public:
    MockHttpHooksForOnPlay();
    virtual ~MockHttpHooksForOnPlay();

public:
    virtual srs_error_t on_connect(std::string url, ISrsRequest *req);
    virtual void on_close(std::string url, ISrsRequest *req, int64_t send_bytes, int64_t recv_bytes);
    virtual srs_error_t on_publish(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_unpublish(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_play(std::string url, ISrsRequest *req, SrsRtmpConnType type);
    virtual void on_stop(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_dvr(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, const SrsStatisticStreamSnapshot &stream);
    virtual srs_error_t on_hls(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, std::string ts_url,
                               std::string m3u8, std::string m3u8_url, int sn, srs_utime_t duration);
    virtual srs_error_t on_hls_notify(SrsContextId cid, std::string url, ISrsRequest *req, std::string ts_url, int nb_notify);
    virtual srs_error_t discover_co_workers(std::string url, std::string &host, int &port);
    virtual srs_error_t on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls);

    void reset();
};

// Mock ISrsAppConfig for testing SrsRtmpConn::acquire_publish()
class MockAppConfigForAcquirePublish : public MockAppConfigForRtmpConn
{
public:
    bool rtc_server_enabled_;
    bool rtc_enabled_;
    bool srt_enabled_;
    bool rtsp_server_enabled_;
    bool rtsp_enabled_;

public:
    MockAppConfigForAcquirePublish();
    virtual ~MockAppConfigForAcquirePublish();

public:
    virtual bool get_rtc_server_enabled();
    virtual bool get_rtc_enabled(std::string vhost);
    virtual bool get_srt_enabled();
    virtual bool get_srt_enabled(std::string vhost);
    virtual bool get_rtsp_server_enabled();
    virtual bool get_rtsp_enabled(std::string vhost);
};

#endif
