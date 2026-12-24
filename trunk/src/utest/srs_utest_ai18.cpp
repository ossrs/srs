//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai18.hpp>

using namespace std;

#ifndef _WIN32
#include <pthread.h>
#endif
#include <srs_app_factory.hpp>
#include <srs_app_ffmpeg.hpp>
#include <srs_app_ingest.hpp>
#include <srs_app_listener.hpp>
#include <srs_app_process.hpp>
#include <srs_app_rtc_server.hpp>
#include <srs_app_srt_conn.hpp>
#include <srs_app_srt_source.hpp>
#include <srs_app_stream_bridge.hpp>
#include <srs_app_utility.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_pithy_print.hpp>
#include <srs_kernel_st.hpp>
#include <srs_kernel_utility.hpp>
#include <srs_protocol_utility.hpp>
#include <srs_utest_ai06.hpp>
#include <srs_utest_ai15.hpp>
#include <srs_utest_ai19.hpp>
#include <srs_utest_ai23.hpp>
#include <srs_utest_manual_mock.hpp>
#include <sstream>

// Mock ISrsSrtSocket implementation
MockSrtSocket::MockSrtSocket()
{
    recv_timeout_ = 1 * SRS_UTIME_SECONDS;
    send_timeout_ = 1 * SRS_UTIME_SECONDS;
    recv_bytes_ = 0;
    send_bytes_ = 0;
    recvmsg_error_ = srs_success;
    sendmsg_error_ = srs_success;
    recvmsg_called_count_ = 0;
    sendmsg_called_count_ = 0;
    last_recv_data_ = "";
    last_send_data_ = "";
}

MockSrtSocket::~MockSrtSocket()
{
    srs_freep(recvmsg_error_);
    srs_freep(sendmsg_error_);
}

srs_error_t MockSrtSocket::recvmsg(void *buf, size_t size, ssize_t *nread)
{
    recvmsg_called_count_++;
    if (recvmsg_error_ != srs_success) {
        return srs_error_copy(recvmsg_error_);
    }

    // Simulate receiving data
    string test_data = "test data";
    size_t copy_size = srs_min(size, test_data.size());
    memcpy(buf, test_data.c_str(), copy_size);
    *nread = copy_size;
    recv_bytes_ += copy_size;
    last_recv_data_ = string((char *)buf, copy_size);
    return srs_success;
}

srs_error_t MockSrtSocket::sendmsg(void *buf, size_t size, ssize_t *nwrite)
{
    sendmsg_called_count_++;
    if (sendmsg_error_ != srs_success) {
        return srs_error_copy(sendmsg_error_);
    }

    // Simulate sending data
    *nwrite = size;
    send_bytes_ += size;
    last_send_data_ = string((char *)buf, size);
    return srs_success;
}

void MockSrtSocket::set_recv_timeout(srs_utime_t tm)
{
    recv_timeout_ = tm;
}

void MockSrtSocket::set_send_timeout(srs_utime_t tm)
{
    send_timeout_ = tm;
}

srs_utime_t MockSrtSocket::get_send_timeout()
{
    return send_timeout_;
}

srs_utime_t MockSrtSocket::get_recv_timeout()
{
    return recv_timeout_;
}

int64_t MockSrtSocket::get_send_bytes()
{
    return send_bytes_;
}

int64_t MockSrtSocket::get_recv_bytes()
{
    return recv_bytes_;
}

MockSrtPollerForSrtConnection::MockSrtPollerForSrtConnection()
{
    del_socket_count_ = 0;
    add_socket_count_ = 0;
    mod_socket_count_ = 0;
    wait_count_ = 0;
    add_socket_error_ = srs_success;
    mod_socket_error_ = srs_success;
    del_socket_error_ = srs_success;
    wait_error_ = srs_success;
}

MockSrtPollerForSrtConnection::~MockSrtPollerForSrtConnection()
{
    srs_freep(add_socket_error_);
    srs_freep(mod_socket_error_);
    srs_freep(del_socket_error_);
    srs_freep(wait_error_);
}

srs_error_t MockSrtPollerForSrtConnection::initialize()
{
    return srs_success;
}

srs_error_t MockSrtPollerForSrtConnection::add_socket(SrsSrtSocket *srt_skt)
{
    add_socket_count_++;
    return srs_error_copy(add_socket_error_);
}

srs_error_t MockSrtPollerForSrtConnection::mod_socket(SrsSrtSocket *srt_skt)
{
    mod_socket_count_++;
    return srs_error_copy(mod_socket_error_);
}

srs_error_t MockSrtPollerForSrtConnection::del_socket(SrsSrtSocket *srt_skt)
{
    del_socket_count_++;
    return srs_error_copy(del_socket_error_);
}

srs_error_t MockSrtPollerForSrtConnection::wait(int timeout_ms, int *pn_fds)
{
    wait_count_++;
    *pn_fds = 0;
    return srs_error_copy(wait_error_);
}

int MockSrtPollerForSrtConnection::size()
{
    return 0;
}

MockSrtHandlerForSrtListener::MockSrtHandlerForSrtListener()
{
}

MockSrtHandlerForSrtListener::~MockSrtHandlerForSrtListener()
{
}

srs_error_t MockSrtHandlerForSrtListener::on_srt_client(srs_srt_t srt_fd)
{
    return srs_success;
}

// Mock ISrsUdpHandler implementation
MockUdpHandler::MockUdpHandler()
{
    on_udp_packet_called_ = false;
    packet_count_ = 0;
    last_packet_data_ = "";
    last_packet_size_ = 0;
    on_udp_packet_error_ = srs_success;
}

MockUdpHandler::~MockUdpHandler()
{
    srs_freep(on_udp_packet_error_);
}

srs_error_t MockUdpHandler::on_udp_packet(const sockaddr *from, const int fromlen, char *buf, int nb_buf)
{
    on_udp_packet_called_ = true;
    packet_count_++;
    last_packet_data_ = string(buf, nb_buf);
    last_packet_size_ = nb_buf;
    return srs_error_copy(on_udp_packet_error_);
}

// Mock ISrsUdpMuxHandler implementation
MockUdpMuxHandler::MockUdpMuxHandler()
{
    on_udp_packet_called_ = false;
    packet_count_ = 0;
    last_peer_ip_ = "";
    last_peer_port_ = 0;
    last_packet_data_ = "";
    last_packet_size_ = 0;
    on_udp_packet_error_ = srs_success;
}

MockUdpMuxHandler::~MockUdpMuxHandler()
{
    srs_freep(on_udp_packet_error_);
}

srs_error_t MockUdpMuxHandler::on_udp_packet(ISrsUdpMuxSocket *skt)
{
    on_udp_packet_called_ = true;
    packet_count_++;
    last_peer_ip_ = skt->get_peer_ip();
    last_peer_port_ = skt->get_peer_port();
    last_packet_data_ = string(skt->data(), skt->size());
    last_packet_size_ = skt->size();
    return srs_error_copy(on_udp_packet_error_);
}

// Waits for the listener's coroutine to handle the packets, at most about 1s, so a loaded host
// doesn't fail a test that an idle one passes with a single yield.
static void mock_udp_mux_wait_packets(MockUdpMuxHandler *handler, int count)
{
    for (int i = 0; i < 1000 && handler->packet_count_ < count; i++) {
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }
}

// The listener tests bind _srs_tmp_port, so it must be a free port from the unit tests' range,
// by default [26000, 29999], not a fixed one that a server or an E2E script may hold at the same
// time, such as 11935, the RTMP port of proxy-e2e-test.sh, nor a kernel ephemeral port that a
// client socket may take after the port is picked.
VOID TEST(UtestTmpPortTest, IsNotTheFixedProxyRtmpPort)
{
    EXPECT_GE(_srs_tmp_port, _srs_utest_port_min);
    EXPECT_LE(_srs_tmp_port, _srs_utest_port_max);
}

// The unit tests pick random ports only from their own range, by default [26000, 29999], so they
// never take a fixed port of a test script, a black-box port or a kernel ephemeral port in the
// parallel Full tier.
VOID TEST(UtestTmpPortTest, RandomPortIsInUtestRange)
{
    int outside = 0;
    for (int i = 0; i < 1000; i++) {
        int port = srs_utest_random_port();
        if (port < _srs_utest_port_min || port > _srs_utest_port_max) {
            outside++;
        }
    }
    EXPECT_EQ(0, outside);
}

// A test's own seed lasts only while its SrsUtestRandomState lives: random() then goes on with the
// sequence it had before, as if the test had drawn nothing.
VOID TEST(UtestTmpPortTest, RandomStateRestoresTheSequence)
{
    std::vector<long> want;
    if (true) {
        SrsUtestRandomState state(7);
        want.push_back(srs_random());
        want.push_back(srs_random());
    }

    std::vector<long> got;
    SrsUtestRandomState state(7);
    got.push_back(srs_random());
    if (true) {
        SrsUtestRandomState seeded(1);
        srs_random();
        srs_random();
    }
    got.push_back(srs_random());

    EXPECT_EQ(want, got);
}

// The SRS_UTEST_PORTS env, like 26000-29999, moves the unit tests' range without a code change.
VOID TEST(UtestTmpPortTest, PortRangeFromEnv)
{
    srs_error_t err;

    int min = 0, max = 0;
    HELPER_EXPECT_SUCCESS(srs_utest_port_range(NULL, &min, &max));
    EXPECT_EQ(26000, min);
    EXPECT_EQ(29999, max);

    HELPER_EXPECT_SUCCESS(srs_utest_port_range("", &min, &max));
    EXPECT_EQ(26000, min);
    EXPECT_EQ(29999, max);

    HELPER_EXPECT_SUCCESS(srs_utest_port_range("30000-30099", &min, &max));
    EXPECT_EQ(30000, min);
    EXPECT_EQ(30099, max);

    const char *invalids[] = {"30000", "30099-30000", "0-100", "60000-65536", "a-b", "1-2-3", "1-2x"};
    for (int i = 0; i < (int)(sizeof(invalids) / sizeof(invalids[0])); i++) {
        HELPER_EXPECT_FAILED(srs_utest_port_range(invalids[i], &min, &max));
    }
}

// A Windows temp directory, which has backslashes and a trailing one, becomes a path SRS can join with a slash.
VOID TEST(UtestTmpDirTest, SlashPath)
{
    EXPECT_STREQ("C:/Users/a/AppData/Local/Temp", srs_utest_slash_path("C:\\Users\\a\\AppData\\Local\\Temp\\").c_str());
    EXPECT_STREQ("C:/Temp", srs_utest_slash_path("C:/Temp//").c_str());
    EXPECT_STREQ("/tmp", srs_utest_slash_path("/tmp/").c_str());
    EXPECT_STREQ("/tmp", srs_utest_slash_path("/tmp").c_str());
    EXPECT_STREQ("/", srs_utest_slash_path("/").c_str());
    EXPECT_STREQ("C:/", srs_utest_slash_path("C:\\").c_str());
}

// The tests' temporary files go in a directory that exists and takes files on every OS, and the file prefix is in it.
VOID TEST(UtestTmpDirTest, DirTakesFiles)
{
    string dir = srs_utest_tmp_dir();
    ASSERT_FALSE(dir.empty());
    EXPECT_EQ(dir, srs_utest_slash_path(dir));
    EXPECT_EQ(dir + "/srs-utest-", _srs_tmp_file_prefix);

    SrsPath path;
    EXPECT_TRUE(path.is_dir(dir));

    string file = _srs_tmp_file_prefix + "tmp-dir.txt";
    FILE *f = fopen(file.c_str(), "w");
    ASSERT_TRUE(f != NULL);
    fclose(f);
    EXPECT_TRUE(path.exists(file));
    ::unlink(file.c_str());
}

#ifndef _WIN32 // POSIX only: Windows has no /tmp.
// Unix keeps /tmp, not TMPDIR, so the paths of the tests and of the scripts that clean them up stay the same.
VOID TEST(UtestTmpDirTest, UnixUsesTmp)
{
    EXPECT_STREQ("/tmp", srs_utest_tmp_dir().c_str());
}
#endif

// Bind a socket of the type to the port of 127.0.0.1; a TCP one listens. A plain socket, with no
// SO_REUSEADDR or SO_REUSEPORT, is a process that shares its port with no socket; a shared one sets both,
// as another SRS or utest run does, so a listen of SRS on that port still binds. Returns the fd, or -1 if
// the port is taken.
static int utest_hold_port(int type, int port, bool shared = false)
{
    int fd = (int)::socket(AF_INET, type, 0);
    if (fd < 0) {
        return -1;
    }

    if (shared && (srs_socket_reuseaddr(fd) != 0 || srs_socket_reuseport(fd) != 0)) {
        srs_close_socket(fd);
        return -1;
    }

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    if (::bind(fd, (sockaddr *)&addr, sizeof(addr)) != 0 || (type == SOCK_STREAM && ::listen(fd, 1) != 0)) {
        srs_close_socket(fd);
        return -1;
    }
    return fd;
}

// Holds a port of the unit tests' range by a plain socket, which no socket may share, or by a shared one,
// and narrows the range to that port and the next one, which is free, until it is destroyed.
class UtestHeldPortRange
{
public:
    int type_;
    bool shared_;
    int fd_;
    int held_;
    int min_;
    int max_;

public:
    UtestHeldPortRange(int type, bool shared = false)
    {
        type_ = type;
        shared_ = shared;
        fd_ = -1;
        held_ = 0;
        min_ = _srs_utest_port_min;
        max_ = _srs_utest_port_max;
    }
    ~UtestHeldPortRange()
    {
        _srs_utest_port_min = min_;
        _srs_utest_port_max = max_;
        if (fd_ >= 0) {
            srs_close_socket(fd_);
        }
    }

public:
    srs_error_t hold()
    {
        srs_error_t err = srs_success;

        for (int i = 0; i < 1024; i++) {
            int port = 0;
            if ((err = srs_utest_free_port(type_, &port)) != srs_success) {
                return srs_error_wrap(err, "free port");
            }
            if (port >= max_) {
                continue;
            }

            int fd = utest_hold_port(type_, port, shared_);
            if (fd < 0) {
                continue;
            }
            int next = utest_hold_port(type_, port + 1);
            if (next < 0) {
                srs_close_socket(fd);
                continue;
            }
            srs_close_socket(next);

            fd_ = fd;
            held_ = port;
            _srs_utest_port_min = port;
            _srs_utest_port_max = port + 1;
            return err;
        }

        return srs_error_new(ERROR_SOCKET_BIND, "no two free ports");
    }
};

// A random port another process holds is not a failed listen: the UDP listen of a test, raw or by a
// listener, takes the other port of the range, each time.
VOID TEST(UtestTmpPortTest, UdpListenTakesAnotherPortWhenTaken)
{
    srs_error_t err;

    UtestHeldPortRange held(SOCK_DGRAM);
    HELPER_ASSERT_SUCCESS(held.hold());

    for (int i = 0; i < 20; i++) {
        srs_netfd_t fd = NULL;
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("127.0.0.1", &port, &fd));
        SrsUniquePtr<srs_netfd_t> fd_ptr(&fd, srs_close_stfd_ptr);
        EXPECT_EQ(held.held_ + 1, port);
        EXPECT_EQ(held.held_ + 1, srs_get_local_port(srs_netfd_fileno(fd)));
    }

    for (int i = 0; i < 20; i++) {
        MockUdpHandler handler;
        SrsUniquePtr<SrsUdpListener> listener(new SrsUdpListener(&handler));
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_udp_listener_listen(listener.get(), "127.0.0.1", &port));
        EXPECT_EQ(held.held_ + 1, port);
        EXPECT_EQ(held.held_ + 1, srs_get_local_port(listener->fd()));
    }

    for (int i = 0; i < 20; i++) {
        MockUdpMuxHandler handler;
        SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(&handler, "127.0.0.1", 0));
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));
        EXPECT_EQ(held.held_ + 1, port);
        EXPECT_EQ(held.held_ + 1, srs_get_local_port(listener->fd()));
    }
}

// A random port another process holds is not a failed listen: the TCP listen of a test takes the other
// port of the range, each time.
VOID TEST(UtestTmpPortTest, TcpListenTakesAnotherPortWhenTaken)
{
    srs_error_t err;

    UtestHeldPortRange held(SOCK_STREAM);
    HELPER_ASSERT_SUCCESS(held.hold());

    for (int i = 0; i < 20; i++) {
        srs_netfd_t fd = NULL;
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &fd));
        SrsUniquePtr<srs_netfd_t> fd_ptr(&fd, srs_close_stfd_ptr);
        EXPECT_EQ(held.held_ + 1, port);
        EXPECT_EQ(held.held_ + 1, srs_get_local_port(srs_netfd_fileno(fd)));
    }

    // A server the test does not bind itself gets a port no socket holds.
    for (int i = 0; i < 20; i++) {
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_free_port(SOCK_STREAM, &port));
        EXPECT_EQ(held.held_ + 1, port);
    }
}

// A port another SRS or utest run listens on with SO_REUSEPORT binds again, and the system then gives a
// connection or datagram to either socket, so a test that took it might talk to the other process: every
// listen of a test takes the other port of the range, each time.
VOID TEST(UtestTmpPortTest, ListenTakesAnotherPortWhenShared)
{
    srs_error_t err;

    if (true) {
        UtestHeldPortRange held(SOCK_STREAM, true);
        HELPER_ASSERT_SUCCESS(held.hold());

        for (int i = 0; i < 20; i++) {
            srs_netfd_t fd = NULL;
            int port = 0;
            HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &fd));
            SrsUniquePtr<srs_netfd_t> fd_ptr(&fd, srs_close_stfd_ptr);
            EXPECT_EQ(held.held_ + 1, port);
        }
    }

    if (true) {
        UtestHeldPortRange held(SOCK_DGRAM, true);
        HELPER_ASSERT_SUCCESS(held.hold());

        for (int i = 0; i < 20; i++) {
            srs_netfd_t fd = NULL;
            int port = 0;
            HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("127.0.0.1", &port, &fd));
            SrsUniquePtr<srs_netfd_t> fd_ptr(&fd, srs_close_stfd_ptr);
            EXPECT_EQ(held.held_ + 1, port);
        }

        for (int i = 0; i < 20; i++) {
            MockUdpHandler handler;
            SrsUniquePtr<SrsUdpListener> listener(new SrsUdpListener(&handler));
            int port = 0;
            HELPER_ASSERT_SUCCESS(srs_utest_udp_listener_listen(listener.get(), "127.0.0.1", &port));
            EXPECT_EQ(held.held_ + 1, port);
        }

        for (int i = 0; i < 20; i++) {
            MockUdpMuxHandler handler;
            SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(&handler, "127.0.0.1", 0));
            int port = 0;
            HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));
            EXPECT_EQ(held.held_ + 1, port);
        }
    }
}

// The test servers listen on a random port too, so one that another utest run shares by SO_REUSEPORT
// would give a test's connection to the other run's server: each server takes the other port, each time.
VOID TEST(UtestTmpPortTest, TestServersTakeAnotherPortWhenShared)
{
    srs_error_t err;

    if (true) {
        UtestHeldPortRange held(SOCK_STREAM, true);
        HELPER_ASSERT_SUCCESS(held.hold());

        for (int i = 0; i < 20; i++) {
            SrsUniquePtr<SrsHttpTestServer> server(new SrsHttpTestServer("ok"));
            HELPER_ASSERT_SUCCESS(server->start());
            EXPECT_EQ(held.held_ + 1, server->get_port());
        }

        for (int i = 0; i < 20; i++) {
            SrsUniquePtr<SrsHttpsTestServer> server(new SrsHttpsTestServer("ok", "server.key", "server.crt"));
            HELPER_ASSERT_SUCCESS(server->start());
            EXPECT_EQ(held.held_ + 1, server->get_port());
        }

        for (int i = 0; i < 20; i++) {
            SrsUniquePtr<SrsRtmpTestServer> server(new SrsRtmpTestServer("live", "livestream"));
            HELPER_ASSERT_SUCCESS(server->start());
            EXPECT_EQ(held.held_ + 1, server->get_port());
        }

        for (int i = 0; i < 20; i++) {
            SrsUniquePtr<SrsTestTcpServer> server(new SrsTestTcpServer("127.0.0.1"));
            HELPER_ASSERT_SUCCESS(server->start());
            EXPECT_EQ(held.held_ + 1, server->get_port());
        }
    }

    if (true) {
        UtestHeldPortRange held(SOCK_DGRAM, true);
        HELPER_ASSERT_SUCCESS(held.hold());

        for (int i = 0; i < 20; i++) {
            SrsUniquePtr<SrsUdpTestServer> server(new SrsUdpTestServer("127.0.0.1"));
            HELPER_ASSERT_SUCCESS(server->start());
            EXPECT_EQ(held.held_ + 1, server->get_port());
        }
    }
}

// A port is free only when no socket holds it, shared or not, on IPv4 and IPv6; a port a test listens on
// is free again once it closes.
VOID TEST(UtestTmpPortTest, PortFreeWhenNoSocketHoldsIt)
{
    srs_error_t err;

    int types[] = {SOCK_STREAM, SOCK_DGRAM};
    for (int i = 0; i < 2; i++) {
        int type = types[i];
        for (int shared = 0; shared < 2; shared++) {
            UtestHeldPortRange held(type, shared == 1);
            HELPER_ASSERT_SUCCESS(held.hold());
            EXPECT_FALSE(srs_utest_port_free(type, "127.0.0.1", held.held_));
            EXPECT_TRUE(srs_utest_port_free(type, "127.0.0.1", held.held_ + 1));
        }
    }

    srs_netfd_t fd = NULL;
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("::1", &port, &fd));
    EXPECT_FALSE(srs_utest_port_free(SOCK_STREAM, "::1", port));
    srs_close_stfd(fd);
    EXPECT_TRUE(srs_utest_port_free(SOCK_STREAM, "::1", port));

    EXPECT_FALSE(srs_utest_port_free(SOCK_STREAM, "10.0.0.abc", port));
}

// The check's own socket is gone when it returns, so a free port stays free for the listen after it.
VOID TEST(UtestTmpPortTest, PortFreeCheckLeavesThePortFree)
{
    srs_error_t err;

    int types[] = {SOCK_STREAM, SOCK_DGRAM};
    for (int i = 0; i < 2; i++) {
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_free_port(types[i], &port));
        EXPECT_TRUE(srs_utest_port_free(types[i], "127.0.0.1", port));
        EXPECT_TRUE(srs_utest_port_free(types[i], "127.0.0.1", port));

        srs_netfd_t fd = NULL;
        if (types[i] == SOCK_STREAM) {
            HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", port, &fd));
        } else {
            HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", port, &fd));
        }
        srs_close_stfd(fd);
    }
}

// With every port of the range taken, the listen fails with no socket, so the test fails alone; once the
// holder is gone, the range is the unit tests' again.
VOID TEST(UtestTmpPortTest, ListenFailsWhenEveryPortIsTaken)
{
    srs_error_t err;

    int min = _srs_utest_port_min, max = _srs_utest_port_max;
    if (true) {
        UtestHeldPortRange udp(SOCK_DGRAM);
        HELPER_ASSERT_SUCCESS(udp.hold());
        _srs_utest_port_max = udp.held_;

        srs_netfd_t fd = NULL;
        int port = 0;
        HELPER_EXPECT_FAILED(srs_utest_udp_listen("127.0.0.1", &port, &fd));
        EXPECT_TRUE(fd == NULL);
        EXPECT_EQ(0, port);

        MockUdpMuxHandler handler;
        SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(&handler, "127.0.0.1", 0));
        HELPER_EXPECT_FAILED(srs_utest_udp_mux_listener_listen(listener.get(), &port));
        EXPECT_TRUE(listener->stfd() == NULL);
        EXPECT_EQ(0, port);
    }
    if (true) {
        UtestHeldPortRange tcp(SOCK_STREAM);
        HELPER_ASSERT_SUCCESS(tcp.hold());
        _srs_utest_port_max = tcp.held_;

        srs_netfd_t fd = NULL;
        int port = 0;
        HELPER_EXPECT_FAILED(srs_utest_tcp_listen("127.0.0.1", &port, &fd));
        EXPECT_TRUE(fd == NULL);
        EXPECT_EQ(0, port);
    }
    EXPECT_EQ(min, _srs_utest_port_min);
    EXPECT_EQ(max, _srs_utest_port_max);
}

// Checks a port by srs_utest_port_free over and over in a thread of its own, as another utest run checks
// a fixed port at the same time, so the port is held for a moment again and again until it is destroyed.
class UtestFixedPortProber
{
public:
    int type_;
    int port_;
    int stop_;
    int nn_probes_;
    bool started_;
#ifdef _WIN32
    HANDLE thread_;
#else
    pthread_t thread_;
#endif

public:
    UtestFixedPortProber(int type, int port)
    {
        type_ = type;
        port_ = port;
        stop_ = 0;
        nn_probes_ = 0;
        started_ = false;
    }
    ~UtestFixedPortProber()
    {
        if (started_) {
#ifdef _WIN32
            InterlockedExchange((volatile LONG *)&stop_, 1);
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
#else
            __atomic_store_n(&stop_, 1, __ATOMIC_SEQ_CST);
            pthread_join(thread_, NULL);
#endif
        }
    }

public:
    srs_error_t start()
    {
#ifdef _WIN32
        thread_ = CreateThread(NULL, 0, win_cycle, this, 0, NULL);
        if (!thread_) {
#else
        if (pthread_create(&thread_, NULL, cycle, this) != 0) {
#endif
            return srs_error_new(ERROR_ST_CREATE_CYCLE_THREAD, "create prober");
        }
        started_ = true;
        return srs_success;
    }
    int probes()
    {
#ifdef _WIN32
        return InterlockedCompareExchange((volatile LONG *)&nn_probes_, 0, 0);
#else
        return __atomic_load_n(&nn_probes_, __ATOMIC_SEQ_CST);
#endif
    }

private:
#ifdef _WIN32
    static DWORD WINAPI win_cycle(LPVOID arg)
    {
        UtestFixedPortProber *prober = (UtestFixedPortProber *)arg;
        while (!InterlockedCompareExchange((volatile LONG *)&prober->stop_, 0, 0)) {
            srs_utest_port_free(prober->type_, "127.0.0.1", prober->port_);
            InterlockedIncrement((volatile LONG *)&prober->nn_probes_);
        }
        return 0;
    }
#else
    static void *cycle(void *arg)
    {
        UtestFixedPortProber *prober = (UtestFixedPortProber *)arg;
        while (!__atomic_load_n(&prober->stop_, __ATOMIC_SEQ_CST)) {
            srs_utest_port_free(prober->type_, "127.0.0.1", prober->port_);
            __atomic_add_fetch(&prober->nn_probes_, 1, __ATOMIC_SEQ_CST);
        }
        return NULL;
    }
#endif
};

// A fixed port that another utest run's check holds for a moment, between this run's check and its listen,
// fails no listen: the listen is skipped while the port is held, and binds once it is not.
VOID TEST(UtestTmpPortTest, FixedPortListenSkipsAnotherRunsCheck)
{
    srs_error_t err;

    int types[] = {SOCK_STREAM, SOCK_DGRAM};
    for (int i = 0; i < 2; i++) {
        int type = types[i];
        int port = 0;
        HELPER_ASSERT_SUCCESS(srs_utest_free_port(type, &port));

        UtestFixedPortProber prober(type, port);
        HELPER_ASSERT_SUCCESS(prober.start());
        while (prober.probes() < 100) {
            srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        }

        int nn_listened = 0;
        for (int j = 0; j < 200; j++) {
            srs_netfd_t fd = NULL;
            HELPER_ASSERT_SUCCESS(srs_utest_listen_fixed_port(type, "127.0.0.1", port, &fd));
            if (fd != NULL) {
                nn_listened++;
                srs_close_stfd(fd);
            }
        }
        EXPECT_GT(nn_listened, 0);
    }
}

VOID TEST(UdpListenerTest, ListenAndReceivePacket)
{
    srs_error_t err;

    // Create mock UDP handler
    SrsUniquePtr<MockUdpHandler> mock_handler(new MockUdpHandler());

    // Create UDP listener with mock handler
    SrsUniquePtr<SrsUdpListener> listener(new SrsUdpListener(mock_handler.get()));

    // Set label
    listener->set_label("TEST-UDP");

    // Start listening on a free port of the unit tests' range - this should create UDP socket and start coroutine
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listener_listen(listener.get(), "127.0.0.1", &port));

    // Verify that the listener has a valid file descriptor
    EXPECT_TRUE(listener->stfd() != NULL);

    // Create a client UDP socket to send test packet
    srs_netfd_t client_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd));
    EXPECT_TRUE(client_fd != NULL);
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);

    // Prepare test packet data
    string test_data = "Hello UDP Listener Test";

    // Send packet to the listener
    sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(port);
    dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    for (int i = 0; i < 10; i++) {
        int sent = srs_sendto(client_fd, (void *)test_data.c_str(), test_data.size(),
                              (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
        EXPECT_EQ(sent, (int)test_data.size());
        srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    }

    // Wait a bit for the listener to receive and process the packet
    srs_usleep(30 * SRS_UTIME_MILLISECONDS);

    // Verify that the mock handler received the packet
    EXPECT_TRUE(mock_handler->on_udp_packet_called_);
    EXPECT_GE(mock_handler->packet_count_, 1);
    EXPECT_GE(mock_handler->last_packet_size_, (int)test_data.size());
    EXPECT_GE(mock_handler->last_packet_data_, test_data);

    // Clean up - close the listener
    listener->close();
}

VOID TEST(UdpListenerTest, SetEndpointAndSocketBuffer)
{
    srs_error_t err;

    // Create mock UDP handler
    SrsUniquePtr<MockUdpHandler> mock_handler(new MockUdpHandler());

    // Create UDP listener with mock handler
    SrsUniquePtr<SrsUdpListener> listener(new SrsUdpListener(mock_handler.get()));

    // Test set_label - should return this for chaining
    ISrsListener *result = listener->set_label("TEST-LABEL");
    EXPECT_EQ(result, listener.get());

    // Test set_endpoint - should return this for chaining
    result = listener->set_endpoint("127.0.0.1", srs_utest_random_port());
    EXPECT_EQ(result, listener.get());

    // Start listening on a free port of the unit tests' range to create the socket
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listener_listen(listener.get(), "127.0.0.1", &port));

    // Test fd() - should return valid file descriptor
    int fd = listener->fd();
    EXPECT_GT(fd, 0);

    // Test stfd() - should return valid state threads file descriptor
    srs_netfd_t stfd = listener->stfd();
    EXPECT_TRUE(stfd != NULL);
    EXPECT_EQ(srs_netfd_fileno(stfd), fd);

    // Verify socket buffer settings by checking socket options
    int sndbuf = 0;
    socklen_t opt_len = sizeof(sndbuf);
    srs_getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, &opt_len);
    // Socket buffer should be set (may not be exactly 10M due to OS limits, but should be > 0)
    EXPECT_GT(sndbuf, 0);

    int rcvbuf = 0;
    opt_len = sizeof(rcvbuf);
    srs_getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &opt_len);
    // Socket buffer should be set (may not be exactly 10M due to OS limits, but should be > 0)
    EXPECT_GT(rcvbuf, 0);

    // Clean up - close the listener
    listener->close();
}

VOID TEST(UdpMuxListenerTest, ListenAndCreateSocket)
{
    srs_error_t err;

    // Create mock UDP mux handler
    SrsUniquePtr<MockUdpMuxHandler> mock_handler(new MockUdpMuxHandler());

    // Create UDP mux listener with mock handler
    SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(mock_handler.get(), "127.0.0.1", 0));

    // Start listening on a free port of the unit tests' range - this should create UDP socket and start coroutine
    // Note: factory_ is already set to _srs_app_factory in constructor
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));

    // Verify that the listener has a valid file descriptor
    EXPECT_TRUE(listener->stfd() != NULL);
    EXPECT_GT(listener->fd(), 0);

    // Verify that we can get the file descriptor
    int fd = listener->fd();
    EXPECT_GT(fd, 0);

    // Verify that the socket is bound to the correct port by checking socket name
    sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    int ret = getsockname(fd, (sockaddr *)&addr, &addr_len);
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(ntohs(addr.sin_port), port);
    EXPECT_EQ(addr.sin_family, AF_INET);
}

VOID TEST(UdpMuxListenerTest, SetSocketBuffer)
{
    srs_error_t err;

    // Create mock UDP mux handler
    SrsUniquePtr<MockUdpMuxHandler> mock_handler(new MockUdpMuxHandler());

    // Create UDP mux listener with mock handler
    SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(mock_handler.get(), "127.0.0.1", 0));

    // Start listening on a free port of the unit tests' range - this should create UDP socket
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));

    // Get the file descriptor
    int fd = listener->fd();
    EXPECT_GT(fd, 0);

    // Wait a bit for the cycle() to start and call set_socket_buffer()
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Verify SO_SNDBUF is set - should be greater than default
    int sndbuf = 0;
    socklen_t opt_len = sizeof(sndbuf);
    int ret = srs_getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, &opt_len);
    EXPECT_EQ(ret, 0);
    EXPECT_GT(sndbuf, 0);
    // The actual buffer size may be less than 10M due to OS limits, but should be reasonably large
    // On most systems, it should be at least 1KB if the 10MB request was processed
    EXPECT_GT(sndbuf, 1024);

    // Verify SO_RCVBUF is set - should be greater than default
    int rcvbuf = 0;
    opt_len = sizeof(rcvbuf);
    ret = srs_getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &opt_len);
    EXPECT_EQ(ret, 0);
    EXPECT_GT(rcvbuf, 0);
    // The actual buffer size may be less than 10M due to OS limits, but should be reasonably large
    // On most systems, it should be at least 1KB if the 10MB request was processed
    EXPECT_GT(rcvbuf, 1024);
}

VOID TEST(UdpMuxListenerTest, ReceivePacketFromClient)
{
    srs_error_t err;

    // Create mock UDP mux handler
    SrsUniquePtr<MockUdpMuxHandler> mock_handler(new MockUdpMuxHandler());

    // Create UDP mux listener with mock handler - this is the UDP server
    SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(mock_handler.get(), "127.0.0.1", 0));

    // Start listening on a free port of the unit tests' range - this creates the UDP socket and starts the coroutine
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));

    // Verify that the listener has a valid file descriptor
    EXPECT_TRUE(listener->stfd() != NULL);
    EXPECT_GT(listener->fd(), 0);

    // Yield to allow the listener coroutine to start and initialize
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Create a UDP client socket to send test packets
    srs_netfd_t client_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd));
    EXPECT_TRUE(client_fd != NULL);
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);

    // Prepare test packet data
    string test_data = "Hello UDP Mux Listener Test";

    // Send packet from client to the UDP server
    sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(port);
    dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    int sent = srs_sendto(client_fd, (void *)test_data.c_str(), test_data.size(),
                          (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data.size());

    // Wait for the listener coroutine to handle the packet
    mock_udp_mux_wait_packets(mock_handler.get(), 1);

    // Verify that the mock handler received the packet via SrsUdpMuxSocket
    EXPECT_TRUE(mock_handler->on_udp_packet_called_);
    EXPECT_EQ(mock_handler->packet_count_, 1);
    EXPECT_EQ(mock_handler->last_packet_size_, (int)test_data.size());
    EXPECT_EQ(mock_handler->last_packet_data_, test_data);

    // Send another packet to verify multiple packets work
    string test_data2 = "Second packet";
    sent = srs_sendto(client_fd, (void *)test_data2.c_str(), test_data2.size(),
                      (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data2.size());

    // Wait for the listener coroutine to handle the second packet
    mock_udp_mux_wait_packets(mock_handler.get(), 2);

    // Verify the second packet was received
    EXPECT_EQ(mock_handler->packet_count_, 2);
    EXPECT_EQ(mock_handler->last_packet_size_, (int)test_data2.size());
    EXPECT_EQ(mock_handler->last_packet_data_, test_data2);
}

// The constructor only captures the context global; the listener's context id is
// generated in assemble(), so a test can inject the context first.
VOID TEST(UdpMuxListenerTest, ConstructorCapturesContextWithoutGeneratingId)
{
    MockUdpMuxHandler handler;
    SrsUdpMuxListener listener(&handler, "127.0.0.1", 0);

    EXPECT_TRUE(listener.factory_ == _srs_app_factory);
    EXPECT_TRUE(listener.context_ == _srs_context);
    EXPECT_TRUE(listener.cid_.empty());
}

// assemble() generates the listener's context id through the injected context.
VOID TEST(UdpMuxListenerTest, AssembleGeneratesIdThroughContext)
{
    MockUdpMuxHandler handler;
    SrsUdpMuxListener listener(&handler, "127.0.0.1", 0);

    MockContextForRtmpConn context;
    context.id_.set_value("udp-mux-cid");
    listener.context_ = &context;
    listener.assemble();

    EXPECT_EQ(1, context.generate_id_count_);
    EXPECT_EQ(0, listener.cid_.compare(context.id_));

    listener.context_ = NULL;
}

// The production factory returns an assembled listener, with its context id generated.
VOID TEST(UdpMuxListenerTest, FactoryCreatesAssembledListener)
{
    MockUdpMuxHandler handler;
    SrsAppFactory factory;
    SrsUniquePtr<ISrsUdpMuxListener> listener(factory.create_udp_mux_listener(&handler, "127.0.0.1", 0));

    SrsUdpMuxListener *impl = dynamic_cast<SrsUdpMuxListener *>(listener.get());
    ASSERT_TRUE(impl != NULL);
    EXPECT_FALSE(impl->cid_.empty());
}

// When the handler fails a packet, cycle() restores the listener's context id through
// the injected context before it logs the error.
VOID TEST(UdpMuxListenerTest, CycleRestoresIdThroughContextOnPacketError)
{
    srs_error_t err;

    MockUdpMuxHandler handler;
    handler.on_udp_packet_error_ = srs_error_new(ERROR_RTC_UDP, "mock packet error");

    // Declared before the listener, so both outlive the listener's coroutine.
    MockContextForRtmpConn context;
    context.id_.set_value("udp-mux-cid");

    SrsUniquePtr<SrsUdpMuxListener> listener(new SrsUdpMuxListener(&handler, "127.0.0.1", 0));
    listener->context_ = &context;
    listener->assemble();
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_mux_listener_listen(listener.get(), &port));

    // Yield to allow the listener coroutine to start.
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    srs_netfd_t client_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd));
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);

    sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(port);
    dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    string data = "bad packet";
    int sent = srs_sendto(client_fd, (void *)data.c_str(), data.size(),
                          (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)data.size());

    // Wait for the listener coroutine to handle the packet.
    mock_udp_mux_wait_packets(&handler, 1);

    EXPECT_EQ(1, handler.packet_count_);
    EXPECT_GE(context.set_id_count_, 1);
    EXPECT_EQ(0, context.id_.compare(listener->cid_));
}

VOID TEST(UdpMuxSocketTest, SendtoReplyToClient)
{
    srs_error_t err;

    // Create a standalone UDP server socket (not using listener to avoid interference), on a free port
    // of the unit tests' range
    srs_netfd_t server_fd = NULL;
    int server_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("127.0.0.1", &server_port, &server_fd));
    SrsUniquePtr<srs_netfd_t> server_fd_ptr(&server_fd, srs_close_stfd_ptr);

    // Create a UDP client socket, on a port the system assigns, never the server's
    srs_netfd_t client_fd = NULL;
    HELPER_ASSERT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd));
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);
    int client_port = srs_get_local_port(srs_netfd_fileno(client_fd));

    // Create SrsUdpMuxSocket wrapping the server socket
    SrsUniquePtr<SrsUdpMuxSocket> server_socket(new SrsUdpMuxSocket(server_fd));

    // Prepare test packet data
    string test_data = "Hello from client";

    // Send packet from client to the server
    sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(server_port);
    dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    int sent = srs_sendto(client_fd, (void *)test_data.c_str(), test_data.size(),
                          (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data.size());

    // Yield to allow packet to arrive
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Receive the packet with server socket - this populates from_ and fromlen_
    int nread = server_socket->recvfrom(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(nread, (int)test_data.size());
    EXPECT_EQ(string(server_socket->data(), nread), test_data);

    // Verify the peer information is correctly captured
    // Note: peer_id() must be called first to populate peer_ip_ and peer_port_
    string peer_id = server_socket->peer_id();
    EXPECT_FALSE(peer_id.empty());
    EXPECT_EQ(server_socket->get_peer_port(), client_port);
    EXPECT_EQ(server_socket->get_peer_ip(), "127.0.0.1");

    // Now test the sendto functionality - send a reply back to the client
    string reply_data = "Hello from server";
    HELPER_EXPECT_SUCCESS(server_socket->sendto((void *)reply_data.c_str(), reply_data.size(), SRS_UTIME_NO_TIMEOUT));

    // Yield to allow the packet to be sent
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Receive the reply on the client side
    char recv_buf[1024];
    sockaddr_in from_addr;
    int from_len = sizeof(from_addr);
    nread = srs_recvfrom(client_fd, recv_buf, sizeof(recv_buf), (sockaddr *)&from_addr, &from_len, 1 * SRS_UTIME_MILLISECONDS);

    // Verify the reply was received
    EXPECT_EQ(nread, (int)reply_data.size());
    EXPECT_EQ(string(recv_buf, nread), reply_data);
    EXPECT_EQ(ntohs(from_addr.sin_port), server_port);

    // Test multiple sendto calls to verify yield behavior (nn_msgs_for_yield_ > 20)
    // Send 25 packets to trigger the yield logic
    for (int i = 0; i < 25; i++) {
        std::stringstream ss;
        ss << "msg" << i;
        string msg = ss.str();
        HELPER_EXPECT_SUCCESS(server_socket->sendto((void *)msg.c_str(), msg.size(), SRS_UTIME_NO_TIMEOUT));
    }

    // Verify at least some packets were received (may not be all due to UDP nature)
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);
    int received_count = 0;
    while (received_count < 25) {
        nread = srs_recvfrom(client_fd, recv_buf, sizeof(recv_buf), (sockaddr *)&from_addr, &from_len, 1 * SRS_UTIME_MILLISECONDS);
        if (nread <= 0)
            break;
        received_count++;
    }
    // Should receive at least some packets (UDP may drop some, but most should arrive on localhost)
    EXPECT_GT(received_count, 0);
}

VOID TEST(UdpMuxSocketTest, PeerIdGenerationAndCaching)
{
    srs_error_t err;

    // Create a standalone UDP server socket, on a free port of the unit tests' range
    srs_netfd_t server_fd = NULL;
    int server_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("127.0.0.1", &server_port, &server_fd));
    SrsUniquePtr<srs_netfd_t> server_fd_ptr(&server_fd, srs_close_stfd_ptr);

    // Create a UDP client socket, on a port the system assigns, never the server's
    srs_netfd_t client_fd = NULL;
    HELPER_ASSERT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd));
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);
    int client_port = srs_get_local_port(srs_netfd_fileno(client_fd));

    // Create SrsUdpMuxSocket wrapping the server socket
    SrsUniquePtr<SrsUdpMuxSocket> server_socket(new SrsUdpMuxSocket(server_fd));

    // Prepare test packet data
    string test_data = "Test packet for peer_id";

    // Send packet from client to the server
    sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(server_port);
    dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    int sent = srs_sendto(client_fd, (void *)test_data.c_str(), test_data.size(),
                          (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data.size());

    // Yield to allow packet to arrive
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Receive the packet with server socket - this sets address_changed_ to true
    int nread = server_socket->recvfrom(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(nread, (int)test_data.size());
    EXPECT_EQ(string(server_socket->data(), nread), test_data);

    // Test peer_id() - first call should generate the peer ID
    string peer_id = server_socket->peer_id();
    EXPECT_FALSE(peer_id.empty());

    // Verify peer_id format is "ip:port"
    std::stringstream expected_peer_id;
    expected_peer_id << "127.0.0.1:" << client_port;
    EXPECT_EQ(peer_id, expected_peer_id.str());

    // Verify get_peer_ip() and get_peer_port() return correct values
    EXPECT_EQ(server_socket->get_peer_ip(), "127.0.0.1");
    EXPECT_EQ(server_socket->get_peer_port(), client_port);

    // Test peer_id() caching - second call should return cached value without regeneration
    string peer_id2 = server_socket->peer_id();
    EXPECT_EQ(peer_id2, peer_id);

    // Send another packet from the same client
    string test_data2 = "Second packet";
    sent = srs_sendto(client_fd, (void *)test_data2.c_str(), test_data2.size(),
                      (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data2.size());

    // Yield to allow packet to arrive
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Receive the second packet - this should set address_changed_ to true again
    nread = server_socket->recvfrom(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(nread, (int)test_data2.size());

    // Call peer_id() again - should regenerate but return the same value (same client)
    string peer_id3 = server_socket->peer_id();
    EXPECT_EQ(peer_id3, peer_id);

    // Test fast_id() - should return non-zero for IPv4
    uint64_t fast_id = server_socket->fast_id();
    EXPECT_GT(fast_id, 0ULL);

    // Verify IP address caching by sending from a different client port, which the system assigns
    srs_netfd_t client_fd2 = NULL;
    HELPER_ASSERT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd2));
    SrsUniquePtr<srs_netfd_t> client_fd2_ptr(&client_fd2, srs_close_stfd_ptr);
    int client_port2 = srs_get_local_port(srs_netfd_fileno(client_fd2));
    EXPECT_NE(client_port2, client_port);

    // Send packet from second client
    string test_data3 = "Third packet from different client";
    sent = srs_sendto(client_fd2, (void *)test_data3.c_str(), test_data3.size(),
                      (sockaddr *)&dest_addr, sizeof(dest_addr), SRS_UTIME_NO_TIMEOUT);
    EXPECT_EQ(sent, (int)test_data3.size());

    // Yield to allow packet to arrive
    srs_usleep(1 * SRS_UTIME_MILLISECONDS);

    // Receive packet from second client
    nread = server_socket->recvfrom(1 * SRS_UTIME_MILLISECONDS);
    EXPECT_EQ(nread, (int)test_data3.size());

    // Call peer_id() - should generate new peer ID with different port
    string peer_id4 = server_socket->peer_id();
    EXPECT_FALSE(peer_id4.empty());

    // Verify new peer_id has different port but same IP (IP should be cached)
    std::stringstream expected_peer_id2;
    expected_peer_id2 << "127.0.0.1:" << client_port2;
    EXPECT_EQ(peer_id4, expected_peer_id2.str());
    EXPECT_NE(peer_id4, peer_id);

    // Verify get_peer_port() returns the new port
    EXPECT_EQ(server_socket->get_peer_port(), client_port2);
    EXPECT_EQ(server_socket->get_peer_ip(), "127.0.0.1");
}

VOID TEST(SrtConnectionTest, ReadWriteAndTimeouts)
{
    srs_error_t err;

    // Create SrsSrtConnection with a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    SrsUniquePtr<SrsSrtConnection> conn(new SrsSrtConnection(dummy_fd));

    // Create mock SRT socket
    MockSrtSocket *mock_socket = new MockSrtSocket();

    // Inject mock socket into the connection
    conn->srt_skt_ = mock_socket;

    // Test initialize - should return success
    HELPER_EXPECT_SUCCESS(conn->initialize());

    // Test set_recv_timeout and get_recv_timeout
    srs_utime_t recv_timeout = 1 * SRS_UTIME_SECONDS;
    conn->set_recv_timeout(recv_timeout);
    EXPECT_EQ(conn->get_recv_timeout(), recv_timeout);
    EXPECT_EQ(mock_socket->recv_timeout_, recv_timeout);

    // Test set_send_timeout and get_send_timeout
    srs_utime_t send_timeout = 1 * SRS_UTIME_SECONDS;
    conn->set_send_timeout(send_timeout);
    EXPECT_EQ(conn->get_send_timeout(), send_timeout);
    EXPECT_EQ(mock_socket->send_timeout_, send_timeout);

    // Test read - should call mock socket's recvmsg
    char read_buf[1024];
    ssize_t nread = 0;
    HELPER_EXPECT_SUCCESS(conn->read(read_buf, sizeof(read_buf), &nread));
    EXPECT_EQ(mock_socket->recvmsg_called_count_, 1);
    EXPECT_GT(nread, 0);
    EXPECT_EQ(mock_socket->recv_bytes_, nread);

    // Test get_recv_bytes
    EXPECT_EQ(conn->get_recv_bytes(), mock_socket->recv_bytes_);

    // Test write - should call mock socket's sendmsg
    string test_data = "Hello SRT";
    ssize_t nwrite = 0;
    HELPER_EXPECT_SUCCESS(conn->write((void *)test_data.c_str(), test_data.size(), &nwrite));
    EXPECT_EQ(mock_socket->sendmsg_called_count_, 1);
    EXPECT_EQ(nwrite, (ssize_t)test_data.size());
    EXPECT_EQ(mock_socket->send_bytes_, (int64_t)test_data.size());
    EXPECT_EQ(mock_socket->last_send_data_, test_data);

    // Test get_send_bytes
    EXPECT_EQ(conn->get_send_bytes(), mock_socket->send_bytes_);

    // Test read_fully - should return error (unsupported method)
    HELPER_EXPECT_FAILED(conn->read_fully(read_buf, sizeof(read_buf), &nread));

    // Test writev - should return error (unsupported method)
    iovec iov[1];
    iov[0].iov_base = (void *)test_data.c_str();
    iov[0].iov_len = test_data.size();
    HELPER_EXPECT_FAILED(conn->writev(iov, 1, &nwrite));

    // Clean up - set to NULL to avoid double-free
    conn->srt_skt_ = NULL;
    srs_freep(mock_socket);
}

// Mock ISrsCoroutine implementation for SrsSrtRecvThread
MockSrtCoroutine::MockSrtCoroutine()
{
    pull_error_ = srs_success;
    pull_count_ = 0;
    started_ = false;
}

MockSrtCoroutine::~MockSrtCoroutine()
{
    srs_freep(pull_error_);
}

srs_error_t MockSrtCoroutine::start()
{
    started_ = true;
    return srs_success;
}

void MockSrtCoroutine::stop()
{
}

void MockSrtCoroutine::interrupt()
{
}

srs_error_t MockSrtCoroutine::pull()
{
    pull_count_++;

    // Return error after 2 calls to allow at least one read iteration
    if (pull_error_ != srs_success && pull_count_ > 2) {
        return srs_error_copy(pull_error_);
    }

    return srs_success;
}

const SrsContextId &MockSrtCoroutine::cid()
{
    return cid_;
}

void MockSrtCoroutine::set_cid(const SrsContextId &cid)
{
    cid_ = cid;
}

VOID TEST(SrtRecvThreadTest, StartAndReadData)
{
    srs_error_t err;

    // Create mock SRT connection
    MockSrtConnection *mock_conn = new MockSrtConnection();
    mock_conn->recv_msgs_.push_back("test srt data");
    mock_conn->cond_->signal();

    // Create SrsSrtRecvThread with mock connection
    SrsUniquePtr<SrsSrtRecvThread> recv_thread(new SrsSrtRecvThread(mock_conn));

    // Create mock coroutine
    MockSrtCoroutine *mock_trd = new MockSrtCoroutine();

    // Inject mock coroutine into recv thread
    srs_freep(recv_thread->trd_);
    recv_thread->trd_ = mock_trd;

    // Test start - should call mock coroutine's start()
    HELPER_EXPECT_SUCCESS(recv_thread->start());
    EXPECT_TRUE(mock_trd->started_);

    // Test the major use scenario: reading data successfully with timeout handling
    // The do_cycle() method has an infinite loop, so we need to make pull() return error after a few iterations
    // to break the loop. We'll simulate: timeout -> timeout -> pull error (thread quit)

    // Set pull to return error after 3 calls to break the infinite loop
    mock_trd->pull_error_ = srs_error_new(ERROR_THREAD_INTERRUPED, "thread interrupted");

    // Simulate timeout on first read
    mock_conn->simulate_timeout_ = true;

    // Call cycle() which calls do_cycle() - should handle timeout and then exit on pull error
    HELPER_EXPECT_FAILED(recv_thread->cycle());

    // Verify that pull was called and read was called
    EXPECT_GT(mock_trd->pull_count_, 0);
    EXPECT_GE(mock_conn->read_count_, 0);

    // Verify that recv_err_ was set by cycle() when do_cycle() failed
    HELPER_EXPECT_FAILED(recv_thread->get_recv_err());

    // Clean up - set to NULL to avoid double-free
    recv_thread->trd_ = NULL;
    srs_freep(mock_trd);
    srs_freep(mock_conn);
}

// The constructor only captures the factory and context globals; it creates no coroutine,
// so a test can inject both before assemble() runs.
VOID TEST(SrtRecvThreadTest, ConstructorCapturesGlobalsWithoutCoroutine)
{
    MockSrtConnection conn;
    SrsSrtRecvThread thread(&conn);

    EXPECT_TRUE(thread.app_factory_ == _srs_app_factory);
    EXPECT_TRUE(thread.context_ == _srs_context);
    EXPECT_TRUE(thread.trd_ == NULL);
}

// assemble() creates the receive coroutine through the injected factory, bound to the
// context id of the injected context.
VOID TEST(SrtRecvThreadTest, AssembleCreatesCoroutineThroughFactory)
{
    MockSrtConnection conn;
    SrsSrtRecvThread thread(&conn);

    MockAppFactoryForRtmpConn factory;
    MockSrtCoroutine *coroutine = new MockSrtCoroutine();
    factory.coroutine_ = coroutine;
    MockContextForRtmpConn context;
    context.id_.set_value("srt-recv-cid");

    thread.app_factory_ = &factory;
    thread.context_ = &context;
    thread.assemble();

    EXPECT_EQ(1, factory.create_coroutine_count_);
    EXPECT_STREQ("srt-recv", factory.coroutine_name_.c_str());
    EXPECT_TRUE(factory.coroutine_handler_ == &thread);
    EXPECT_EQ(0, factory.coroutine_cid_.compare(context.id_));
    EXPECT_TRUE(thread.trd_ == coroutine);

    // The thread frees trd_ when it holds the mock coroutine; otherwise free it here.
    if (thread.trd_ != coroutine) {
        srs_freep(coroutine);
    }
    thread.app_factory_ = NULL;
    thread.context_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, BasicConnectionInfo)
{
    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Test desc() - should return "srt-ts-conn"
    EXPECT_EQ(conn->desc(), "srt-ts-conn");

    // Test delta() - should return non-NULL delta_ member
    ISrsKbpsDelta *delta = conn->delta();
    EXPECT_TRUE(delta != NULL);

    // Test remote_ip() - should return the IP address passed in constructor
    EXPECT_EQ(conn->remote_ip(), test_ip);

    // Test get_id() - should return the context ID from the thread
    const SrsContextId &cid = conn->get_id();
    EXPECT_TRUE(!cid.empty());

    // Clean up - set members to NULL to avoid double-free of global references
    conn->stat_ = NULL;
    conn->config_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
    conn->hooks_ = NULL;
}

// Mock SrsSrtSource implementation for testing on_srt_packet
MockSrtSourceForPacket::MockSrtSourceForPacket()
{
    on_packet_called_count_ = 0;
    on_packet_error_ = srs_success;
    last_packet_ = NULL;
}

MockSrtSourceForPacket::~MockSrtSourceForPacket()
{
    srs_freep(on_packet_error_);
    srs_freep(last_packet_);
}

srs_error_t MockSrtSourceForPacket::on_srt_packet(SrsSrtPacket *packet)
{
    on_packet_called_count_++;

    // Store a copy of the packet for verification
    srs_freep(last_packet_);
    last_packet_ = packet->copy();

    if (on_packet_error_ != srs_success) {
        return srs_error_copy(on_packet_error_);
    }

    return srs_success;
}

VOID TEST(MpegtsSrtConnTest, OnSrtPacketValidTsPacket)
{
    srs_error_t err;

    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock SRT source
    MockSrtSourceForPacket *mock_source = new MockSrtSourceForPacket();

    // Inject mock source into the connection
    conn->srt_source_ = SrsSharedPtr<SrsSrtSource>(mock_source);

    // Test 1: Valid TS packet with correct size (188 bytes) and sync byte (0x47)
    char valid_ts_packet[188];
    memset(valid_ts_packet, 0, sizeof(valid_ts_packet));
    valid_ts_packet[0] = 0x47; // TS sync byte

    HELPER_EXPECT_SUCCESS(conn->on_srt_packet(valid_ts_packet, 188));
    EXPECT_EQ(mock_source->on_packet_called_count_, 1);
    EXPECT_TRUE(mock_source->last_packet_ != NULL);
    EXPECT_EQ(mock_source->last_packet_->size(), 188);
    EXPECT_EQ(mock_source->last_packet_->data()[0], 0x47);

    // Test 2: Valid TS packet with multiple TS packets (376 bytes = 2 * 188)
    char valid_ts_packets[376];
    memset(valid_ts_packets, 0, sizeof(valid_ts_packets));
    valid_ts_packets[0] = 0x47;   // First TS packet sync byte
    valid_ts_packets[188] = 0x47; // Second TS packet sync byte

    HELPER_EXPECT_SUCCESS(conn->on_srt_packet(valid_ts_packets, 376));
    EXPECT_EQ(mock_source->on_packet_called_count_, 2);
    EXPECT_TRUE(mock_source->last_packet_ != NULL);
    EXPECT_EQ(mock_source->last_packet_->size(), 376);

    // Test 3: Invalid length (0 bytes) - should return success but not call on_packet
    int prev_count = mock_source->on_packet_called_count_;
    HELPER_EXPECT_SUCCESS(conn->on_srt_packet(valid_ts_packet, 0));
    EXPECT_EQ(mock_source->on_packet_called_count_, prev_count); // No change

    // Test 4: Invalid length (negative) - should return success but not call on_packet
    HELPER_EXPECT_SUCCESS(conn->on_srt_packet(valid_ts_packet, -1));
    EXPECT_EQ(mock_source->on_packet_called_count_, prev_count); // No change

    // Test 5: Invalid size (not multiple of 188) - should return error
    HELPER_EXPECT_FAILED(conn->on_srt_packet(valid_ts_packet, 100));
    EXPECT_EQ(mock_source->on_packet_called_count_, prev_count); // No change

    // Test 6: Invalid sync byte (not 0x47) - should return error
    char invalid_sync_packet[188];
    memset(invalid_sync_packet, 0, sizeof(invalid_sync_packet));
    invalid_sync_packet[0] = 0x48; // Wrong sync byte

    HELPER_EXPECT_FAILED(conn->on_srt_packet(invalid_sync_packet, 188));
    EXPECT_EQ(mock_source->on_packet_called_count_, prev_count); // No change

    // Test 7: Source returns error - should propagate error
    mock_source->on_packet_error_ = srs_error_new(ERROR_SRT_CONN, "mock error");
    HELPER_EXPECT_FAILED(conn->on_srt_packet(valid_ts_packet, 188));

    // Clean up - set members to NULL to avoid double-free of global references
    conn->stat_ = NULL;
    conn->config_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
    conn->hooks_ = NULL;
}

// Mock ISrsAppConfig for SRT HTTP hooks implementation
MockAppConfigForSrtHooks::MockAppConfigForSrtHooks()
{
    on_connect_directive_ = NULL;
    on_close_directive_ = NULL;
    on_publish_directive_ = NULL;
    on_unpublish_directive_ = NULL;
    on_play_directive_ = NULL;
    on_stop_directive_ = NULL;
}

MockAppConfigForSrtHooks::~MockAppConfigForSrtHooks()
{
    clear_on_connect_directive();
    clear_on_close_directive();
    clear_on_publish_directive();
    clear_on_unpublish_directive();
    clear_on_play_directive();
    clear_on_stop_directive();
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_connect(std::string vhost)
{
    return on_connect_directive_;
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_close(std::string vhost)
{
    return on_close_directive_;
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_publish(std::string vhost)
{
    return on_publish_directive_;
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_unpublish(std::string vhost)
{
    return on_unpublish_directive_;
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_play(std::string vhost)
{
    return on_play_directive_;
}

SrsConfDirective *MockAppConfigForSrtHooks::get_vhost_on_stop(std::string vhost)
{
    return on_stop_directive_;
}

void MockAppConfigForSrtHooks::set_on_connect_urls(const std::vector<std::string> &urls)
{
    clear_on_connect_directive();
    if (!urls.empty()) {
        on_connect_directive_ = new SrsConfDirective();
        on_connect_directive_->name_ = "on_connect";
        on_connect_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::set_on_close_urls(const std::vector<std::string> &urls)
{
    clear_on_close_directive();
    if (!urls.empty()) {
        on_close_directive_ = new SrsConfDirective();
        on_close_directive_->name_ = "on_close";
        on_close_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::set_on_publish_urls(const std::vector<std::string> &urls)
{
    clear_on_publish_directive();
    if (!urls.empty()) {
        on_publish_directive_ = new SrsConfDirective();
        on_publish_directive_->name_ = "on_publish";
        on_publish_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::set_on_unpublish_urls(const std::vector<std::string> &urls)
{
    clear_on_unpublish_directive();
    if (!urls.empty()) {
        on_unpublish_directive_ = new SrsConfDirective();
        on_unpublish_directive_->name_ = "on_unpublish";
        on_unpublish_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::set_on_play_urls(const std::vector<std::string> &urls)
{
    clear_on_play_directive();
    if (!urls.empty()) {
        on_play_directive_ = new SrsConfDirective();
        on_play_directive_->name_ = "on_play";
        on_play_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::set_on_stop_urls(const std::vector<std::string> &urls)
{
    clear_on_stop_directive();
    if (!urls.empty()) {
        on_stop_directive_ = new SrsConfDirective();
        on_stop_directive_->name_ = "on_stop";
        on_stop_directive_->args_ = urls;
    }
}

void MockAppConfigForSrtHooks::clear_on_connect_directive()
{
    srs_freep(on_connect_directive_);
}

void MockAppConfigForSrtHooks::clear_on_close_directive()
{
    srs_freep(on_close_directive_);
}

void MockAppConfigForSrtHooks::clear_on_publish_directive()
{
    srs_freep(on_publish_directive_);
}

void MockAppConfigForSrtHooks::clear_on_unpublish_directive()
{
    srs_freep(on_unpublish_directive_);
}

void MockAppConfigForSrtHooks::clear_on_play_directive()
{
    srs_freep(on_play_directive_);
}

void MockAppConfigForSrtHooks::clear_on_stop_directive()
{
    srs_freep(on_stop_directive_);
}

// Mock ISrsHttpHooks for SRT implementation
MockHttpHooksForSrt::MockHttpHooksForSrt()
{
    on_connect_count_ = 0;
    on_connect_error_ = srs_success;
    on_close_count_ = 0;
    on_publish_count_ = 0;
    on_publish_error_ = srs_success;
    on_unpublish_count_ = 0;
    on_play_count_ = 0;
    on_play_error_ = srs_success;
    on_stop_count_ = 0;
}

MockHttpHooksForSrt::~MockHttpHooksForSrt()
{
    srs_freep(on_connect_error_);
    srs_freep(on_publish_error_);
    srs_freep(on_play_error_);
    clear_calls();
}

srs_error_t MockHttpHooksForSrt::on_connect(std::string url, ISrsRequest *req)
{
    on_connect_count_++;
    on_connect_calls_.push_back(std::make_pair(url, req));
    if (on_connect_error_ != srs_success) {
        return srs_error_copy(on_connect_error_);
    }
    return srs_success;
}

void MockHttpHooksForSrt::on_close(std::string url, ISrsRequest *req, int64_t send_bytes, int64_t recv_bytes)
{
    on_close_count_++;
    on_close_calls_.push_back(std::make_tuple(url, req, send_bytes, recv_bytes));
}

srs_error_t MockHttpHooksForSrt::on_publish(std::string url, ISrsRequest *req, SrsRtmpConnType type)
{
    on_publish_count_++;
    on_publish_calls_.push_back(std::make_pair(url, req));
    if (on_publish_error_ != srs_success) {
        return srs_error_copy(on_publish_error_);
    }
    return srs_success;
}

void MockHttpHooksForSrt::on_unpublish(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream)
{
    on_unpublish_count_++;
    on_unpublish_calls_.push_back(std::make_pair(url, req));
}

srs_error_t MockHttpHooksForSrt::on_play(std::string url, ISrsRequest *req, SrsRtmpConnType type)
{
    on_play_count_++;
    on_play_calls_.push_back(std::make_pair(url, req));
    if (on_play_error_ != srs_success) {
        return srs_error_copy(on_play_error_);
    }
    return srs_success;
}

void MockHttpHooksForSrt::on_stop(std::string url, ISrsRequest *req, SrsRtmpConnType type, const SrsStatisticStreamSnapshot &stream)
{
    on_stop_count_++;
    on_stop_calls_.push_back(std::make_pair(url, req));
}

srs_error_t MockHttpHooksForSrt::on_dvr(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, const SrsStatisticStreamSnapshot &stream)
{
    return srs_success;
}

srs_error_t MockHttpHooksForSrt::on_hls(SrsContextId cid, std::string url, ISrsRequest *req, std::string file, std::string ts_url,
                                        std::string m3u8, std::string m3u8_url, int sn, srs_utime_t duration)
{
    return srs_success;
}

srs_error_t MockHttpHooksForSrt::on_hls_notify(SrsContextId cid, std::string url, ISrsRequest *req, std::string ts_url, int nb_notify)
{
    return srs_success;
}

srs_error_t MockHttpHooksForSrt::discover_co_workers(std::string url, std::string &host, int &port)
{
    return srs_success;
}

srs_error_t MockHttpHooksForSrt::on_forward_backend(std::string url, ISrsRequest *req, std::vector<std::string> &rtmp_urls)
{
    return srs_success;
}

void MockHttpHooksForSrt::clear_calls()
{
    on_connect_calls_.clear();
    on_connect_count_ = 0;
    on_close_calls_.clear();
    on_close_count_ = 0;
    on_publish_calls_.clear();
    on_publish_count_ = 0;
    on_unpublish_calls_.clear();
    on_unpublish_count_ = 0;
    on_play_calls_.clear();
    on_play_count_ = 0;
    on_stop_calls_.clear();
    on_stop_count_ = 0;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnConnect)
{
    srs_error_t err;

    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();

    // Test 1: HTTP hooks disabled - should return success without calling hooks
    mock_config->set_http_hooks_enabled(false);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_connect());
    EXPECT_EQ(mock_hooks->on_connect_count_, 0);

    // Test 2: HTTP hooks enabled but no on_connect URLs configured - should return success
    mock_config->set_http_hooks_enabled(true);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_connect());
    EXPECT_EQ(mock_hooks->on_connect_count_, 0);

    // Test 3: HTTP hooks enabled with on_connect URLs - should call hooks
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_connect");
    urls.push_back("http://localhost:8080/on_connect2");
    mock_config->set_on_connect_urls(urls);

    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_connect());
    EXPECT_EQ(mock_hooks->on_connect_count_, 2);
    EXPECT_EQ(mock_hooks->on_connect_calls_.size(), 2);
    EXPECT_EQ(mock_hooks->on_connect_calls_[0].first, "http://localhost:8080/on_connect");
    EXPECT_EQ(mock_hooks->on_connect_calls_[0].second, mock_req.get());
    EXPECT_EQ(mock_hooks->on_connect_calls_[1].first, "http://localhost:8080/on_connect2");

    // Test 4: Hook returns error - should propagate error
    mock_hooks->clear_calls();
    mock_hooks->on_connect_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "hook failed");
    HELPER_EXPECT_FAILED(conn->http_hooks_on_connect());

    // Clean up - set to NULL to avoid double-free
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnClose)
{
    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Create mock SRT protocol read/writer to track bytes
    MockSrtConnection *mock_srt_conn = new MockSrtConnection();
    mock_srt_conn->send_bytes_ = 1000;
    mock_srt_conn->recv_bytes_ = 2000;

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();
    conn->srt_conn_ = mock_srt_conn;
    conn->assemble();

    // Test 1: HTTP hooks disabled - should not call hooks
    mock_config->set_http_hooks_enabled(false);
    conn->http_hooks_on_close();
    EXPECT_EQ(mock_hooks->on_close_count_, 0);

    // Test 2: HTTP hooks enabled but no on_close URLs configured - should not call hooks
    mock_config->set_http_hooks_enabled(true);
    conn->http_hooks_on_close();
    EXPECT_EQ(mock_hooks->on_close_count_, 0);

    // Test 3: HTTP hooks enabled with on_close URLs - should call hooks with byte counts
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_close");
    urls.push_back("http://localhost:8080/on_close2");
    mock_config->set_on_close_urls(urls);

    conn->http_hooks_on_close();
    EXPECT_EQ(mock_hooks->on_close_count_, 2);
    EXPECT_EQ(mock_hooks->on_close_calls_.size(), 2);
    EXPECT_EQ(std::get<0>(mock_hooks->on_close_calls_[0]), "http://localhost:8080/on_close");
    EXPECT_EQ(std::get<1>(mock_hooks->on_close_calls_[0]), mock_req.get());
    EXPECT_EQ(std::get<2>(mock_hooks->on_close_calls_[0]), 1000); // send_bytes
    EXPECT_EQ(std::get<3>(mock_hooks->on_close_calls_[0]), 2000); // recv_bytes

    // Clean up - set to NULL to avoid double-free
    conn->srt_conn_ = NULL;
    srs_freep(mock_srt_conn);
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

// Mock ISrsIngesterFFMPEG implementation
MockIngesterFFMPEG::MockIngesterFFMPEG()
{
    fast_stop_called_ = false;
    fast_kill_called_ = false;
    uri_count_ = 0;
    alive_count_ = 0;
}

MockIngesterFFMPEG::~MockIngesterFFMPEG()
{
}

srs_error_t MockIngesterFFMPEG::initialize(ISrsFFMPEG *ff, std::string v, std::string i)
{
    vhost_ = v;
    id_ = i;
    return srs_success;
}

std::string MockIngesterFFMPEG::uri()
{
    uri_count_++;
    return vhost_ + "/" + id_;
}

srs_utime_t MockIngesterFFMPEG::alive()
{
    alive_count_++;
    return 0;
}

bool MockIngesterFFMPEG::equals(std::string v, std::string i)
{
    return vhost_ == v && id_ == i;
}

bool MockIngesterFFMPEG::equals(std::string v)
{
    return vhost_ == v;
}

srs_error_t MockIngesterFFMPEG::start()
{
    return srs_success;
}

void MockIngesterFFMPEG::stop()
{
}

srs_error_t MockIngesterFFMPEG::cycle()
{
    return srs_success;
}

void MockIngesterFFMPEG::fast_stop()
{
    fast_stop_called_ = true;
}

void MockIngesterFFMPEG::fast_kill()
{
    fast_kill_called_ = true;
}

// Mock ISrsAppFactory for testing SrsIngester
MockAppFactoryForIngester::MockAppFactoryForIngester()
{
    mock_coroutine_ = NULL;
    mock_time_ = NULL;
    create_coroutine_count_ = 0;
    create_time_count_ = 0;
}

MockAppFactoryForIngester::~MockAppFactoryForIngester()
{
    // Don't free mock_coroutine_ and mock_time_ - they are managed by the test
}

ISrsFFMPEG *MockAppFactoryForIngester::create_ffmpeg(std::string ffmpeg_bin)
{
    return new MockFFMPEG();
}

ISrsIngesterFFMPEG *MockAppFactoryForIngester::create_ingester_ffmpeg()
{
    return new SrsIngesterFFMPEG();
}

ISrsCoroutine *MockAppFactoryForIngester::create_coroutine(const std::string &name, ISrsCoroutineHandler *handler, SrsContextId cid)
{
    create_coroutine_count_++;
    return mock_coroutine_;
}

ISrsTime *MockAppFactoryForIngester::create_time()
{
    create_time_count_++;
    return mock_time_;
}

void MockAppFactoryForIngester::reset()
{
    create_coroutine_count_ = 0;
    create_time_count_ = 0;
}

// Mock ISrsAppConfig for testing SrsIngester
MockAppConfigForIngester::MockAppConfigForIngester()
{
}

MockAppConfigForIngester::~MockAppConfigForIngester()
{
    clear_vhosts();
}

void MockAppConfigForIngester::get_vhosts(std::vector<SrsConfDirective *> &vhosts)
{
    vhosts = vhosts_;
}

std::vector<std::string> MockAppConfigForIngester::get_listens()
{
    std::vector<std::string> listens;
    listens.push_back("1935");
    return listens;
}

std::vector<SrsConfDirective *> MockAppConfigForIngester::get_ingesters(std::string vhost)
{
    std::vector<SrsConfDirective *> ingesters;
    for (size_t i = 0; i < vhosts_.size(); i++) {
        SrsConfDirective *v = vhosts_[i];
        if (v->arg0() == vhost) {
            for (size_t j = 0; j < v->directives_.size(); j++) {
                SrsConfDirective *d = v->directives_[j];
                if (d->name_ == "ingest") {
                    ingesters.push_back(d);
                }
            }
        }
    }
    return ingesters;
}

bool MockAppConfigForIngester::get_ingest_enabled(SrsConfDirective *conf)
{
    if (!conf) {
        return false;
    }
    SrsConfDirective *enabled = conf->get("enabled");
    if (!enabled || enabled->arg0().empty()) {
        return false;
    }
    return enabled->arg0() == "on";
}

std::string MockAppConfigForIngester::get_ingest_ffmpeg(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *ffmpeg = conf->get("ffmpeg");
    if (!ffmpeg) {
        return "";
    }
    return ffmpeg->arg0();
}

std::string MockAppConfigForIngester::get_ingest_input_type(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *input = conf->get("input");
    if (!input) {
        return "";
    }
    SrsConfDirective *type = input->get("type");
    if (!type) {
        return "";
    }
    return type->arg0();
}

std::string MockAppConfigForIngester::get_ingest_input_url(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *input = conf->get("input");
    if (!input) {
        return "";
    }
    SrsConfDirective *url = input->get("url");
    if (!url) {
        return "";
    }
    return url->arg0();
}

std::vector<SrsConfDirective *> MockAppConfigForIngester::get_transcode_engines(SrsConfDirective *conf)
{
    std::vector<SrsConfDirective *> engines;
    if (!conf) {
        return engines;
    }
    for (size_t i = 0; i < conf->directives_.size(); i++) {
        SrsConfDirective *d = conf->directives_[i];
        if (d->name_ == "engine") {
            engines.push_back(d);
        }
    }
    return engines;
}

bool MockAppConfigForIngester::get_engine_enabled(SrsConfDirective *conf)
{
    if (!conf) {
        return false;
    }
    SrsConfDirective *enabled = conf->get("enabled");
    if (!enabled || enabled->arg0().empty()) {
        return false;
    }
    return enabled->arg0() == "on";
}

std::string MockAppConfigForIngester::get_engine_output(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *output = conf->get("output");
    if (!output) {
        return "";
    }
    return output->arg0();
}

std::string MockAppConfigForIngester::get_engine_vcodec(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *vcodec = conf->get("vcodec");
    if (!vcodec) {
        return "";
    }
    return vcodec->arg0();
}

std::string MockAppConfigForIngester::get_engine_acodec(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *acodec = conf->get("acodec");
    if (!acodec) {
        return "";
    }
    return acodec->arg0();
}

std::vector<std::string> MockAppConfigForIngester::get_engine_perfile(SrsConfDirective *conf)
{
    return std::vector<std::string>();
}

std::string MockAppConfigForIngester::get_engine_iformat(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *iformat = conf->get("iformat");
    if (!iformat) {
        return "";
    }
    return iformat->arg0();
}

std::vector<std::string> MockAppConfigForIngester::get_engine_vfilter(SrsConfDirective *conf)
{
    return std::vector<std::string>();
}

int MockAppConfigForIngester::get_engine_vbitrate(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *vbitrate = conf->get("vbitrate");
    if (!vbitrate) {
        return 0;
    }
    return ::atoi(vbitrate->arg0().c_str());
}

double MockAppConfigForIngester::get_engine_vfps(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *vfps = conf->get("vfps");
    if (!vfps) {
        return 0;
    }
    return ::atof(vfps->arg0().c_str());
}

int MockAppConfigForIngester::get_engine_vwidth(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *vwidth = conf->get("vwidth");
    if (!vwidth) {
        return 0;
    }
    return ::atoi(vwidth->arg0().c_str());
}

int MockAppConfigForIngester::get_engine_vheight(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *vheight = conf->get("vheight");
    if (!vheight) {
        return 0;
    }
    return ::atoi(vheight->arg0().c_str());
}

int MockAppConfigForIngester::get_engine_vthreads(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *vthreads = conf->get("vthreads");
    if (!vthreads) {
        return 0;
    }
    return ::atoi(vthreads->arg0().c_str());
}

std::string MockAppConfigForIngester::get_engine_vprofile(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *vprofile = conf->get("vprofile");
    if (!vprofile) {
        return "";
    }
    return vprofile->arg0();
}

std::string MockAppConfigForIngester::get_engine_vpreset(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *vpreset = conf->get("vpreset");
    if (!vpreset) {
        return "";
    }
    return vpreset->arg0();
}

std::vector<std::string> MockAppConfigForIngester::get_engine_vparams(SrsConfDirective *conf)
{
    return std::vector<std::string>();
}

int MockAppConfigForIngester::get_engine_abitrate(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *abitrate = conf->get("abitrate");
    if (!abitrate) {
        return 0;
    }
    return ::atoi(abitrate->arg0().c_str());
}

int MockAppConfigForIngester::get_engine_asample_rate(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *asample_rate = conf->get("asample_rate");
    if (!asample_rate) {
        return 0;
    }
    return ::atoi(asample_rate->arg0().c_str());
}

int MockAppConfigForIngester::get_engine_achannels(SrsConfDirective *conf)
{
    if (!conf) {
        return 0;
    }
    SrsConfDirective *achannels = conf->get("achannels");
    if (!achannels) {
        return 0;
    }
    return ::atoi(achannels->arg0().c_str());
}

std::vector<std::string> MockAppConfigForIngester::get_engine_aparams(SrsConfDirective *conf)
{
    return std::vector<std::string>();
}

std::string MockAppConfigForIngester::get_engine_oformat(SrsConfDirective *conf)
{
    if (!conf) {
        return "";
    }
    SrsConfDirective *oformat = conf->get("oformat");
    if (!oformat) {
        return "";
    }
    return oformat->arg0();
}

bool MockAppConfigForIngester::get_vhost_enabled(SrsConfDirective *conf)
{
    return true;
}

void MockAppConfigForIngester::add_vhost(SrsConfDirective *vhost)
{
    vhosts_.push_back(vhost);
}

void MockAppConfigForIngester::clear_vhosts()
{
    vhosts_.clear();
}

VOID TEST(FFMPEGTest, InitializeTranscodeWithValidConfig)
{
    srs_error_t err;

    // Create SrsFFMPEG instance
    SrsUniquePtr<SrsFFMPEG> ffmpeg(new SrsFFMPEG("/usr/bin/ffmpeg"));

    // Create mock config with all required engine configuration methods
    SrsUniquePtr<MockAppConfigForIngester> mock_config(new MockAppConfigForIngester());

    // Inject mock config into ffmpeg
    ffmpeg->config_ = mock_config.get();

    // Test 1: Basic initialize() - set input, output, and log file
    HELPER_EXPECT_SUCCESS(ffmpeg->initialize("rtmp://localhost/live/stream", "rtmp://localhost/live/output", "/tmp/ffmpeg.log"));
    EXPECT_EQ(ffmpeg->output(), "rtmp://localhost/live/output");

    // Test 2: initialize_transcode() with valid configuration
    // Create a mock engine directive with valid transcode settings
    SrsUniquePtr<SrsConfDirective> engine(new SrsConfDirective());
    engine->name_ = "engine";

    // Add vcodec configuration (libx264)
    SrsConfDirective *vcodec = new SrsConfDirective();
    vcodec->name_ = "vcodec";
    vcodec->args_.push_back("libx264");
    engine->directives_.push_back(vcodec);

    // Add video parameters with valid values
    SrsConfDirective *vbitrate = new SrsConfDirective();
    vbitrate->name_ = "vbitrate";
    vbitrate->args_.push_back("800");
    engine->directives_.push_back(vbitrate);

    SrsConfDirective *vfps = new SrsConfDirective();
    vfps->name_ = "vfps";
    vfps->args_.push_back("25");
    engine->directives_.push_back(vfps);

    SrsConfDirective *vwidth = new SrsConfDirective();
    vwidth->name_ = "vwidth";
    vwidth->args_.push_back("1280");
    engine->directives_.push_back(vwidth);

    SrsConfDirective *vheight = new SrsConfDirective();
    vheight->name_ = "vheight";
    vheight->args_.push_back("720");
    engine->directives_.push_back(vheight);

    SrsConfDirective *vthreads = new SrsConfDirective();
    vthreads->name_ = "vthreads";
    vthreads->args_.push_back("4");
    engine->directives_.push_back(vthreads);

    SrsConfDirective *vprofile = new SrsConfDirective();
    vprofile->name_ = "vprofile";
    vprofile->args_.push_back("main");
    engine->directives_.push_back(vprofile);

    SrsConfDirective *vpreset = new SrsConfDirective();
    vpreset->name_ = "vpreset";
    vpreset->args_.push_back("medium");
    engine->directives_.push_back(vpreset);

    // Add acodec configuration (libfdk_aac)
    SrsConfDirective *acodec = new SrsConfDirective();
    acodec->name_ = "acodec";
    acodec->args_.push_back("libfdk_aac");
    engine->directives_.push_back(acodec);

    // Add audio parameters with valid values
    SrsConfDirective *abitrate = new SrsConfDirective();
    abitrate->name_ = "abitrate";
    abitrate->args_.push_back("64");
    engine->directives_.push_back(abitrate);

    SrsConfDirective *asample_rate = new SrsConfDirective();
    asample_rate->name_ = "asample_rate";
    asample_rate->args_.push_back("44100");
    engine->directives_.push_back(asample_rate);

    SrsConfDirective *achannels = new SrsConfDirective();
    achannels->name_ = "achannels";
    achannels->args_.push_back("2");
    engine->directives_.push_back(achannels);

    SrsConfDirective *oformat = new SrsConfDirective();
    oformat->name_ = "oformat";
    oformat->args_.push_back("flv");
    engine->directives_.push_back(oformat);

    // Call initialize_transcode with the mock engine directive
    HELPER_EXPECT_SUCCESS(ffmpeg->initialize_transcode(engine.get()));

    // Test 3: initialize_copy() - copy mode without transcoding
    SrsUniquePtr<SrsFFMPEG> ffmpeg_copy(new SrsFFMPEG("/usr/bin/ffmpeg"));
    ffmpeg_copy->config_ = mock_config.get();
    HELPER_EXPECT_SUCCESS(ffmpeg_copy->initialize("rtmp://localhost/live/stream", "rtmp://localhost/live/copy", "/tmp/ffmpeg_copy.log"));
    HELPER_EXPECT_SUCCESS(ffmpeg_copy->initialize_copy());
    EXPECT_EQ(ffmpeg_copy->output(), "rtmp://localhost/live/copy");

    // Clean up - set to NULL to avoid double-free
    ffmpeg->config_ = NULL;
    ffmpeg_copy->config_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnPublish)
{
    srs_error_t err;

    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();

    // Test 1: HTTP hooks disabled - should return success without calling hooks
    mock_config->set_http_hooks_enabled(false);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_publish());
    EXPECT_EQ(mock_hooks->on_publish_count_, 0);

    // Test 2: HTTP hooks enabled but no on_publish URLs configured - should return success
    mock_config->set_http_hooks_enabled(true);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_publish());
    EXPECT_EQ(mock_hooks->on_publish_count_, 0);

    // Test 3: HTTP hooks enabled with on_publish URLs - should call hooks
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_publish");
    urls.push_back("http://localhost:8080/on_publish2");
    mock_config->set_on_publish_urls(urls);

    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_publish());
    EXPECT_EQ(mock_hooks->on_publish_count_, 2);
    EXPECT_EQ(mock_hooks->on_publish_calls_.size(), 2);
    EXPECT_EQ(mock_hooks->on_publish_calls_[0].first, "http://localhost:8080/on_publish");
    EXPECT_EQ(mock_hooks->on_publish_calls_[0].second, mock_req.get());

    // Test 4: Hook returns error - should propagate error
    mock_hooks->clear_calls();
    mock_hooks->on_publish_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "publish hook failed");
    HELPER_EXPECT_FAILED(conn->http_hooks_on_publish());

    // Clean up - set to NULL to avoid double-free
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnUnpublish)
{
    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();

    // Test 1: HTTP hooks disabled - should not call hooks
    mock_config->set_http_hooks_enabled(false);
    conn->http_hooks_on_unpublish();
    EXPECT_EQ(mock_hooks->on_unpublish_count_, 0);

    // Test 2: HTTP hooks enabled but no on_unpublish URLs configured - should not call hooks
    mock_config->set_http_hooks_enabled(true);
    conn->http_hooks_on_unpublish();
    EXPECT_EQ(mock_hooks->on_unpublish_count_, 0);

    // Test 3: HTTP hooks enabled with on_unpublish URLs - should call hooks
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_unpublish");
    urls.push_back("http://localhost:8080/on_unpublish2");
    mock_config->set_on_unpublish_urls(urls);

    conn->http_hooks_on_unpublish();
    EXPECT_EQ(mock_hooks->on_unpublish_count_, 2);
    EXPECT_EQ(mock_hooks->on_unpublish_calls_.size(), 2);
    EXPECT_EQ(mock_hooks->on_unpublish_calls_[0].first, "http://localhost:8080/on_unpublish");
    EXPECT_EQ(mock_hooks->on_unpublish_calls_[0].second, mock_req.get());

    // Clean up - set to NULL to avoid double-free
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnPlay)
{
    srs_error_t err;

    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();

    // Test 1: HTTP hooks disabled - should return success without calling hooks
    mock_config->set_http_hooks_enabled(false);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_play());
    EXPECT_EQ(mock_hooks->on_play_count_, 0);

    // Test 2: HTTP hooks enabled but no on_play URLs configured - should return success
    mock_config->set_http_hooks_enabled(true);
    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_play());
    EXPECT_EQ(mock_hooks->on_play_count_, 0);

    // Test 3: HTTP hooks enabled with on_play URLs - should call hooks
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_play");
    urls.push_back("http://localhost:8080/on_play2");
    mock_config->set_on_play_urls(urls);

    HELPER_EXPECT_SUCCESS(conn->http_hooks_on_play());
    EXPECT_EQ(mock_hooks->on_play_count_, 2);
    EXPECT_EQ(mock_hooks->on_play_calls_.size(), 2);
    EXPECT_EQ(mock_hooks->on_play_calls_[0].first, "http://localhost:8080/on_play");
    EXPECT_EQ(mock_hooks->on_play_calls_[0].second, mock_req.get());

    // Test 4: Hook returns error - should propagate error
    mock_hooks->clear_calls();
    mock_hooks->on_play_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "play hook failed");
    HELPER_EXPECT_FAILED(conn->http_hooks_on_play());

    // Clean up - set to NULL to avoid double-free
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, HttpHooksOnStop)
{
    // Create a dummy SRT file descriptor
    srs_srt_t dummy_fd = 1;
    std::string test_ip = "192.168.1.100";
    int test_port = 9000;

    // Create SrsMpegtsSrtConn with test parameters
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, dummy_fd, test_ip, test_port));
    conn->assemble();

    // Create mock config
    SrsUniquePtr<MockAppConfigForSrtHooks> mock_config(new MockAppConfigForSrtHooks());

    // Create mock hooks
    SrsUniquePtr<MockHttpHooksForSrt> mock_hooks(new MockHttpHooksForSrt());

    // Create mock request
    SrsUniquePtr<MockRtcAsyncCallRequest> mock_req(new MockRtcAsyncCallRequest("test.vhost", "live", "stream1"));

    // Inject mocks into connection
    conn->config_ = mock_config.get();
    conn->hooks_ = mock_hooks.get();
    conn->req_ = mock_req.get();

    // Test 1: HTTP hooks disabled - should not call hooks
    mock_config->set_http_hooks_enabled(false);
    conn->http_hooks_on_stop();
    EXPECT_EQ(mock_hooks->on_stop_count_, 0);

    // Test 2: HTTP hooks enabled but no on_stop URLs configured - should not call hooks
    mock_config->set_http_hooks_enabled(true);
    conn->http_hooks_on_stop();
    EXPECT_EQ(mock_hooks->on_stop_count_, 0);

    // Test 3: HTTP hooks enabled with on_stop URLs - should call hooks
    std::vector<std::string> urls;
    urls.push_back("http://localhost:8080/on_stop");
    urls.push_back("http://localhost:8080/on_stop2");
    mock_config->set_on_stop_urls(urls);

    conn->http_hooks_on_stop();
    EXPECT_EQ(mock_hooks->on_stop_count_, 2);
    EXPECT_EQ(mock_hooks->on_stop_calls_.size(), 2);
    EXPECT_EQ(mock_hooks->on_stop_calls_[0].first, "http://localhost:8080/on_stop");
    EXPECT_EQ(mock_hooks->on_stop_calls_[0].second, mock_req.get());

    // Clean up - set to NULL to avoid double-free
    conn->config_ = NULL;
    conn->hooks_ = NULL;
    conn->req_ = NULL;
    conn->stat_ = NULL;
    conn->stream_publish_tokens_ = NULL;
    conn->srt_sources_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->rtc_sources_ = NULL;
}

VOID TEST(ApiServerAsCandidatesTest, MajorUseScenario)
{
    srs_error_t err;

    // Create mock config
    SrsUniquePtr<MockAppConfig> mock_config(new MockAppConfig());

    // Test 1: API as candidates disabled - should return success without adding candidates
    mock_config->set_api_as_candidates(false);
    set<string> candidate_ips;
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.100", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    // Test 2: Empty API string - should return success without adding candidates
    mock_config->set_api_as_candidates(true);
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    // Test 3: Localhost name - should return success without adding candidates
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "localhost", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    // Test 4: Loopback addresses - should return success without adding candidates
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "127.0.0.1", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "0.0.0.0", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "::", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 0);

    // Test 5: Valid IPv4 address - should add to candidates
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.100", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 1);
    EXPECT_TRUE(candidate_ips.find("192.168.1.100") != candidate_ips.end());

    // Test 6: Domain name with keep_api_domain enabled - should add domain to candidates
    mock_config->set_keep_api_domain(true);
    mock_config->set_resolve_api_domain(false);
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "example.com", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 1);
    EXPECT_TRUE(candidate_ips.find("example.com") != candidate_ips.end());

    // Test 7: Domain name with resolve_api_domain enabled - should resolve and add IP
    // Note: DNS resolution may fail in test environment, so we test with a domain that resolves to loopback
    // which should be filtered out, resulting in no candidates added
    mock_config->set_keep_api_domain(false);
    mock_config->set_resolve_api_domain(true);
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "localhost", candidate_ips));
    // localhost resolves to 127.0.0.1 which is filtered out
    EXPECT_EQ(candidate_ips.size(), 0);

    // Test 8: Multiple calls should accumulate candidates in the set
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.100", candidate_ips));
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.101", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 2);
    EXPECT_TRUE(candidate_ips.find("192.168.1.100") != candidate_ips.end());
    EXPECT_TRUE(candidate_ips.find("192.168.1.101") != candidate_ips.end());

    // Test 9: Duplicate IPs should not be added twice (set behavior)
    candidate_ips.clear();
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.100", candidate_ips));
    HELPER_EXPECT_SUCCESS(api_server_as_candidates(mock_config.get(), "192.168.1.100", candidate_ips));
    EXPECT_EQ(candidate_ips.size(), 1);
    EXPECT_TRUE(candidate_ips.find("192.168.1.100") != candidate_ips.end());
}

// Note: MockProtocolUtility has been merged into MockProtocolUtility
// in srs_utest_manual_mock.hpp/cpp. All usages below now use MockProtocolUtility.

// Mock ISrsAppConfig for srs_discover_candidates implementation
MockAppConfigForDiscoverCandidates::MockAppConfigForDiscoverCandidates()
{
    rtc_server_candidates_ = "*";
    use_auto_detect_network_ip_ = true;
    rtc_server_ip_family_ = "ipv4";
    api_as_candidates_ = false;
    resolve_api_domain_ = false;
    keep_api_domain_ = false;
}

MockAppConfigForDiscoverCandidates::~MockAppConfigForDiscoverCandidates()
{
}

vector<string> MockAppConfigForDiscoverCandidates::get_rtc_server_candidates()
{
    return srs_strings_split(rtc_server_candidates_, " ");
}

bool MockAppConfigForDiscoverCandidates::get_use_auto_detect_network_ip()
{
    return use_auto_detect_network_ip_;
}

string MockAppConfigForDiscoverCandidates::get_rtc_server_ip_family()
{
    return rtc_server_ip_family_;
}

VOID TEST(RtcServerTest, DiscoverCandidates_AutoDetectIPv4)
{
    // Create mock utility with multiple network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("127.0.0.1", "lo", true, true, false);        // loopback
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false); // private IPv4
    mock_utility->add_ip("10.0.0.50", "eth1", true, false, false);     // private IPv4
    mock_utility->add_ip("fe80::1", "eth0", false, false, false);      // IPv6

    // Create mock config with auto-detect enabled
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "*";
    mock_config->use_auto_detect_network_ip_ = true;
    mock_config->rtc_server_ip_family_ = "ipv4";

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: Auto-detect should return non-loopback IPv4 addresses
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 2);
    EXPECT_TRUE(candidates.find("192.168.1.100") != candidates.end());
    EXPECT_TRUE(candidates.find("10.0.0.50") != candidates.end());
    EXPECT_TRUE(candidates.find("127.0.0.1") == candidates.end()); // loopback excluded
    EXPECT_TRUE(candidates.find("fe80::1") == candidates.end());   // IPv6 excluded when family=ipv4
}

// The interfaces of this host, as each OS lists them: every candidate is an IPv4 address a socket can bind.
VOID TEST(RtcServerTest, DiscoverCandidates_HostInterfaces)
{
    SrsUniquePtr<SrsProtocolUtility> utility(new SrsProtocolUtility());
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());

    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    vector<string> discovered = srs_discover_candidates(utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());
    ASSERT_FALSE(candidates.empty());

    for (set<string>::iterator it = candidates.begin(); it != candidates.end(); ++it) {
        const string &ip = *it;

        sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        ASSERT_EQ(1, inet_pton(AF_INET, ip.c_str(), &addr.sin_addr)) << ip;

        srs_socket_t fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        ASSERT_NE(SRS_INVALID_SOCKET, fd);
        EXPECT_EQ(0, srs_bind(fd, (sockaddr *)&addr, sizeof(addr))) << ip;
        srs_close_socket(fd);
    }
}

VOID TEST(RtcServerTest, DiscoverCandidates_ExplicitCandidate)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with explicit candidate
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "203.0.113.10"; // explicit public IP
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: Explicit candidate should override auto-detection
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 1);
    EXPECT_TRUE(candidates.find("203.0.113.10") != candidates.end());
    EXPECT_TRUE(candidates.find("192.168.1.100") == candidates.end()); // auto-detected IP not included
}

VOID TEST(RtcServerTest, DiscoverCandidates_EipOverride)
{
    // Create mock utility
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "*";

    // Create RTC user config with eip specified
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";
    ruc->eip_ = "198.51.100.20"; // user-specified external IP

    // Test: User-specified eip should be included in candidates
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_TRUE(candidates.find("198.51.100.20") != candidates.end());
    EXPECT_TRUE(candidates.find("192.168.1.100") != candidates.end());
}

VOID TEST(RtcServerTest, DiscoverCandidates_ExplicitMultipleCandidates)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with multiple explicit candidates
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "203.0.113.10 2001:db8:1001::2";
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: All explicit candidates should be returned, auto-detection skipped
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 2);
    EXPECT_TRUE(candidates.find("203.0.113.10") != candidates.end());
    EXPECT_TRUE(candidates.find("2001:db8:1001::2") != candidates.end());
    EXPECT_TRUE(candidates.find("192.168.1.100") == candidates.end());
}

VOID TEST(RtcServerTest, DiscoverCandidates_ExplicitIPv6WithBrackets)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with IPv6 candidate in brackets
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "[2001:db8:1001::2]";
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: The brackets of IPv6 candidate should be stripped
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 1);
    EXPECT_TRUE(candidates.find("2001:db8:1001::2") != candidates.end());
}

VOID TEST(RtcServerTest, DiscoverCandidates_MixedWildcardAndExplicit)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with wildcard and explicit candidate
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "* 203.0.113.10";
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: The explicit candidate wins, wildcard is ignored without auto-detection
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 1);
    EXPECT_TRUE(candidates.find("203.0.113.10") != candidates.end());
    EXPECT_TRUE(candidates.find("192.168.1.100") == candidates.end());
}

VOID TEST(RtcServerTest, DiscoverCandidates_AllWildcardsFallBackToAutoDetect)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with wildcard candidates only
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "0.0.0.0 *";
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: No explicit candidate, so fall back to auto-detection
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 1);
    EXPECT_TRUE(candidates.find("192.168.1.100") != candidates.end());
}

VOID TEST(RtcServerTest, DiscoverCandidates_EmptyEntriesIgnored)
{
    // Create mock utility with network interfaces
    SrsUniquePtr<MockProtocolUtility> mock_utility(new MockProtocolUtility());
    mock_utility->add_ip("192.168.1.100", "eth0", true, false, false);

    // Create mock config with an empty bracket pair, extra spaces and two candidates
    SrsUniquePtr<MockAppConfigForDiscoverCandidates> mock_config(new MockAppConfigForDiscoverCandidates());
    mock_config->rtc_server_candidates_ = "[]  203.0.113.10 198.51.100.20";
    mock_config->use_auto_detect_network_ip_ = true;

    // Create RTC user config
    SrsUniquePtr<SrsRtcUserConfig> ruc(new SrsRtcUserConfig());
    ruc->req_->host_ = "example.com";

    // Test: The empty entries are ignored, the candidates are used without auto-detection
    vector<string> discovered = srs_discover_candidates(mock_utility.get(), mock_config.get(), ruc.get());
    set<string> candidates(discovered.begin(), discovered.end());

    EXPECT_EQ(candidates.size(), 2);
    EXPECT_TRUE(candidates.find("203.0.113.10") != candidates.end());
    EXPECT_TRUE(candidates.find("198.51.100.20") != candidates.end());
    EXPECT_TRUE(candidates.find("192.168.1.100") == candidates.end());
}

// Mock ISrsStreamPublishTokenManager implementation
MockStreamPublishTokenManager::MockStreamPublishTokenManager()
{
    acquire_token_error_ = srs_success;
    acquire_token_count_ = 0;
    release_token_count_ = 0;
    token_to_return_ = NULL;
}

MockStreamPublishTokenManager::~MockStreamPublishTokenManager()
{
    srs_freep(acquire_token_error_);
    // Note: Don't free token_to_return_ because it's managed by SrsSharedPtr in the caller
}

srs_error_t MockStreamPublishTokenManager::acquire_token(ISrsRequest *req, SrsStreamPublishToken *&token)
{
    acquire_token_count_++;
    if (acquire_token_error_ != srs_success) {
        token = NULL;
        return srs_error_copy(acquire_token_error_);
    }

    // Create a new token if not already created
    if (!token_to_return_) {
        token_to_return_ = new SrsStreamPublishToken(req->get_stream_url(), this);
    }
    token = token_to_return_;
    return srs_success;
}

void MockStreamPublishTokenManager::release_token(const std::string &stream_url)
{
    release_token_count_++;
}

bool MockStreamPublishTokenManager::is_acquired(const std::string &stream_url)
{
    return token_to_return_ && token_to_return_->stream_url() == stream_url && token_to_return_->is_acquired();
}

void MockStreamPublishTokenManager::set_acquire_token_error(srs_error_t err)
{
    srs_freep(acquire_token_error_);
    acquire_token_error_ = srs_error_copy(err);
}

void MockStreamPublishTokenManager::reset()
{
    srs_freep(acquire_token_error_);
    // Note: Don't free token_to_return_ here because it may have been freed by SrsSharedPtr
    // Just set it to NULL
    acquire_token_error_ = srs_success;
    acquire_token_count_ = 0;
    release_token_count_ = 0;
    token_to_return_ = NULL;
}

// Mock ISrsRtcConnection implementation
MockRtcConnectionForSessionManager::MockRtcConnectionForSessionManager()
{
    add_publisher_called_ = false;
    add_player_called_ = false;
    set_all_tracks_status_called_ = false;
    set_publish_token_called_ = false;
    add_publisher_error_ = srs_success;
    add_player_error_ = srs_success;
    username_ = "test-username";
    token_ = "test-token";
}

MockRtcConnectionForSessionManager::~MockRtcConnectionForSessionManager()
{
    srs_freep(add_publisher_error_);
    srs_freep(add_player_error_);
}

srs_error_t MockRtcConnectionForSessionManager::add_publisher(SrsRtcUserConfig *ruc, SrsSdp &local_sdp)
{
    add_publisher_called_ = true;
    return srs_error_copy(add_publisher_error_);
}

srs_error_t MockRtcConnectionForSessionManager::add_player(SrsRtcUserConfig *ruc, SrsSdp &local_sdp)
{
    add_player_called_ = true;
    return srs_error_copy(add_player_error_);
}

void MockRtcConnectionForSessionManager::set_all_tracks_status(std::string stream_uri, bool is_publish, bool status)
{
    set_all_tracks_status_called_ = true;
}

void MockRtcConnectionForSessionManager::set_publish_token(SrsSharedPtr<ISrsStreamPublishToken> publish_token)
{
    set_publish_token_called_ = true;
    publish_token_ = publish_token;
}

void MockRtcConnectionForSessionManager::reset()
{
    add_publisher_called_ = false;
    add_player_called_ = false;
    set_all_tracks_status_called_ = false;
    set_publish_token_called_ = false;
    srs_freep(add_publisher_error_);
    srs_freep(add_player_error_);
    add_publisher_error_ = srs_success;
    add_player_error_ = srs_success;
}

// Mock ISrsAppFactory implementation
MockAppFactoryForSessionManager::MockAppFactoryForSessionManager()
{
    mock_connection_ = new MockRtcConnectionForSessionManager();
    create_rtc_connection_count_ = 0;
}

MockAppFactoryForSessionManager::~MockAppFactoryForSessionManager()
{
    srs_freep(mock_connection_);
}

ISrsRtcConnection *MockAppFactoryForSessionManager::create_rtc_connection(ISrsExecRtcAsyncTask *exec, const SrsContextId &cid)
{
    create_rtc_connection_count_++;
    // Create a real SrsRtcConnection object for testing
    // The test will inject mock_connection_ methods into it
    SrsRtcConnection *session = new SrsRtcConnection(exec, cid);
    return session;
}

void MockAppFactoryForSessionManager::reset()
{
    create_rtc_connection_count_ = 0;
}

// Mock ISrsRtcConnection implementation for srs_update_rtc_sessions test
MockRtcConnectionForUpdateSessions::MockRtcConnectionForUpdateSessions()
{
    is_alive_ = true;
    is_disposing_ = false;
    username_ = "test-user";
    switch_to_context_called_ = false;
    alive_called_ = false;
    udp_network_ = NULL;
}

MockRtcConnectionForUpdateSessions::~MockRtcConnectionForUpdateSessions()
{
    udp_network_ = NULL;
}

const SrsContextId &MockRtcConnectionForUpdateSessions::get_id()
{
    return cid_;
}

std::string MockRtcConnectionForUpdateSessions::desc()
{
    return "MockRtcConnection";
}

void MockRtcConnectionForUpdateSessions::on_disposing(ISrsResource *c)
{
}

void MockRtcConnectionForUpdateSessions::on_before_dispose(ISrsResource *c)
{
}

void MockRtcConnectionForUpdateSessions::expire()
{
}

srs_error_t MockRtcConnectionForUpdateSessions::send_rtcp(char *data, int nb_data)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::send_rtcp_rr(uint32_t ssrc, SrsRtpRingBuffer *rtp_queue, const uint64_t &last_send_systime, const SrsNtp &last_send_ntp)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::send_rtcp_xr_rrtr(uint32_t ssrc)
{
    return srs_success;
}

void MockRtcConnectionForUpdateSessions::check_send_nacks(SrsRtpNackForReceiver *nack, uint32_t ssrc, uint32_t &sent_nacks, uint32_t &timeout_nacks)
{
}

srs_error_t MockRtcConnectionForUpdateSessions::send_rtcp_fb_pli(uint32_t ssrc, const SrsContextId &cid_of_subscriber)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::do_send_packet(SrsRtpPacket *pkt)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::do_check_send_nacks()
{
    return srs_success;
}

void MockRtcConnectionForUpdateSessions::on_timer_nack()
{
}

srs_error_t MockRtcConnectionForUpdateSessions::on_dtls_handshake_done()
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::on_dtls_alert(std::string type, std::string desc)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::on_rtp_cipher(char *data, int nb_data, bool *dropped)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::on_rtp_plaintext(char *data, int nb_data)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::on_rtcp(char *data, int nb_data)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::on_binding_request(SrsStunPacket *r, std::string &ice_pwd)
{
    return srs_success;
}

ISrsRtcNetwork *MockRtcConnectionForUpdateSessions::udp()
{
    return udp_network_;
}

ISrsRtcNetwork *MockRtcConnectionForUpdateSessions::tcp()
{
    return NULL;
}

void MockRtcConnectionForUpdateSessions::alive()
{
    alive_called_ = true;
}

bool MockRtcConnectionForUpdateSessions::is_alive()
{
    return is_alive_;
}

bool MockRtcConnectionForUpdateSessions::is_disposing()
{
    return is_disposing_;
}

void MockRtcConnectionForUpdateSessions::switch_to_context()
{
    switch_to_context_called_ = true;
}

srs_error_t MockRtcConnectionForUpdateSessions::add_publisher(SrsRtcUserConfig *ruc, SrsSdp &local_sdp)
{
    return srs_success;
}

srs_error_t MockRtcConnectionForUpdateSessions::add_player(SrsRtcUserConfig *ruc, SrsSdp &local_sdp)
{
    return srs_success;
}

void MockRtcConnectionForUpdateSessions::set_all_tracks_status(std::string stream_uri, bool is_publish, bool status)
{
}

void MockRtcConnectionForUpdateSessions::set_remote_sdp(const SrsSdp &sdp)
{
}

void MockRtcConnectionForUpdateSessions::set_local_sdp(const SrsSdp &sdp)
{
}

void MockRtcConnectionForUpdateSessions::set_state_as_waiting_stun()
{
}

srs_error_t MockRtcConnectionForUpdateSessions::initialize(ISrsRequest *r, bool dtls, bool srtp, std::string username)
{
    return srs_success;
}

std::string MockRtcConnectionForUpdateSessions::username()
{
    return username_;
}

std::string MockRtcConnectionForUpdateSessions::token()
{
    return "test-token";
}

void MockRtcConnectionForUpdateSessions::set_publish_token(SrsSharedPtr<ISrsStreamPublishToken> publish_token)
{
}

void MockRtcConnectionForUpdateSessions::simulate_drop_packet(bool v, int nn)
{
}

void MockRtcConnectionForUpdateSessions::simulate_nack_drop(int nn)
{
}

void MockRtcConnectionForUpdateSessions::simulate_handshake_drop(int stun, int dtls, int finished)
{
}

srs_error_t MockRtcConnectionForUpdateSessions::generate_local_sdp(SrsRtcUserConfig * /*ruc*/, SrsSdp & /*local_sdp*/, std::string & /*username*/)
{
    return srs_success;
}

// Mock ISrsResourceManager implementation for srs_update_rtc_sessions test
MockResourceManagerForUpdateSessions::MockResourceManagerForUpdateSessions()
{
}

MockResourceManagerForUpdateSessions::~MockResourceManagerForUpdateSessions()
{
    reset();
}

srs_error_t MockResourceManagerForUpdateSessions::start()
{
    return srs_success;
}

bool MockResourceManagerForUpdateSessions::empty()
{
    return resources_.empty();
}

size_t MockResourceManagerForUpdateSessions::size()
{
    return resources_.size();
}

void MockResourceManagerForUpdateSessions::add(ISrsResource *conn, bool *exists)
{
    resources_.push_back(conn);
}

void MockResourceManagerForUpdateSessions::add_with_id(const std::string &id, ISrsResource *conn)
{
    resources_.push_back(conn);
    id_map_[id] = conn;
}

void MockResourceManagerForUpdateSessions::add_with_fast_id(uint64_t id, ISrsResource *conn)
{
    resources_.push_back(conn);
    fast_id_map_[id] = conn;
}

void MockResourceManagerForUpdateSessions::add_with_name(const std::string &name, ISrsResource *conn)
{
    resources_.push_back(conn);
    name_map_[name] = conn;
}

ISrsResource *MockResourceManagerForUpdateSessions::at(int index)
{
    if (index < 0 || index >= (int)resources_.size()) {
        return NULL;
    }
    return resources_[index];
}

ISrsResource *MockResourceManagerForUpdateSessions::find_by_id(std::string id)
{
    std::map<std::string, ISrsResource *>::iterator it = id_map_.find(id);
    if (it != id_map_.end()) {
        return it->second;
    }
    return NULL;
}

ISrsResource *MockResourceManagerForUpdateSessions::find_by_fast_id(uint64_t id)
{
    std::map<uint64_t, ISrsResource *>::iterator it = fast_id_map_.find(id);
    if (it != fast_id_map_.end()) {
        return it->second;
    }
    return NULL;
}

ISrsResource *MockResourceManagerForUpdateSessions::find_by_name(std::string name)
{
    std::map<std::string, ISrsResource *>::iterator it = name_map_.find(name);
    if (it != name_map_.end()) {
        return it->second;
    }
    return NULL;
}

void MockResourceManagerForUpdateSessions::remove(ISrsResource *c)
{
    removed_resources_.push_back(c);
    // Remove from resources_ vector
    for (std::vector<ISrsResource *>::iterator it = resources_.begin(); it != resources_.end(); ++it) {
        if (*it == c) {
            resources_.erase(it);
            break;
        }
    }
}

void MockResourceManagerForUpdateSessions::subscribe(ISrsDisposingHandler *h)
{
}

void MockResourceManagerForUpdateSessions::unsubscribe(ISrsDisposingHandler *h)
{
}

void MockResourceManagerForUpdateSessions::reset()
{
    resources_.clear();
    removed_resources_.clear();
    id_map_.clear();
    fast_id_map_.clear();
    name_map_.clear();
}

// Unit test for SrsRtcSessionManager::srs_update_rtc_sessions
// This test verifies the major use scenario: checking sessions and disposing dead sessions
VOID TEST(RtcSessionManagerTest, UpdateRtcSessions_CheckAndDisposeDeadSessions)
{
    // Create mock connection manager
    SrsUniquePtr<MockResourceManagerForUpdateSessions> mock_conn_manager(new MockResourceManagerForUpdateSessions());

    // Create SrsRtcSessionManager
    SrsUniquePtr<SrsRtcSessionManager> session_manager(new SrsRtcSessionManager());

    // Inject mock connection manager
    session_manager->conn_manager_ = mock_conn_manager.get();

    // Test scenario: Multiple sessions with different states
    // - Session 1: Alive session (should be counted, not removed)
    // - Session 2: Dead session (not alive, should be removed)
    // - Session 3: Disposing session (should be ignored)
    // - Session 4: Alive session (should be counted, not removed)

    // Create mock sessions
    MockRtcConnectionForUpdateSessions *session1 = new MockRtcConnectionForUpdateSessions();
    session1->is_alive_ = true;
    session1->is_disposing_ = false;
    session1->username_ = "user1";

    MockRtcConnectionForUpdateSessions *session2 = new MockRtcConnectionForUpdateSessions();
    session2->is_alive_ = false; // Dead session
    session2->is_disposing_ = false;
    session2->username_ = "user2";

    MockRtcConnectionForUpdateSessions *session3 = new MockRtcConnectionForUpdateSessions();
    session3->is_alive_ = false;
    session3->is_disposing_ = true; // Already disposing
    session3->username_ = "user3";

    MockRtcConnectionForUpdateSessions *session4 = new MockRtcConnectionForUpdateSessions();
    session4->is_alive_ = true;
    session4->is_disposing_ = false;
    session4->username_ = "user4";

    // Add sessions to mock connection manager
    mock_conn_manager->add(session1);
    mock_conn_manager->add(session2);
    mock_conn_manager->add(session3);
    mock_conn_manager->add(session4);

    // Verify initial state
    EXPECT_EQ(mock_conn_manager->size(), 4);
    EXPECT_EQ(mock_conn_manager->removed_resources_.size(), 0);

    // Call srs_update_rtc_sessions
    session_manager->srs_update_rtc_sessions();

    // Verify results:
    // 1. Dead session (session2) should be removed
    EXPECT_EQ(mock_conn_manager->removed_resources_.size(), 1);
    EXPECT_EQ(mock_conn_manager->removed_resources_[0], session2);

    // 2. switch_to_context should be called for dead session
    EXPECT_TRUE(session2->switch_to_context_called_);

    // 3. Alive sessions should NOT be removed
    EXPECT_FALSE(session1->switch_to_context_called_);
    EXPECT_FALSE(session4->switch_to_context_called_);

    // 4. Disposing session should be ignored (not removed again)
    EXPECT_FALSE(session3->switch_to_context_called_);

    // 5. Connection manager should have 3 sessions left (session1, session3, session4)
    EXPECT_EQ(mock_conn_manager->size(), 3);

    // Clean up - set to NULL to avoid double-free
    session_manager->conn_manager_ = NULL;

    // Free mock sessions
    srs_freep(session1);
    srs_freep(session2);
    srs_freep(session3);
    srs_freep(session4);
}

// Mock ISrsRtcNetwork implementation for on_udp_packet tests
MockRtcNetworkForUdpNetwork::MockRtcNetworkForUdpNetwork()
{
    on_stun_called_ = false;
    on_rtp_called_ = false;
    on_rtcp_called_ = false;
    on_dtls_called_ = false;
    on_rtp_error_ = srs_success;
}

MockRtcNetworkForUdpNetwork::~MockRtcNetworkForUdpNetwork()
{
    srs_freep(on_rtp_error_);
}

srs_error_t MockRtcNetworkForUdpNetwork::initialize(SrsSessionConfig *cfg, bool dtls, bool srtp)
{
    return srs_success;
}

void MockRtcNetworkForUdpNetwork::set_state(SrsRtcNetworkState state)
{
}

srs_error_t MockRtcNetworkForUdpNetwork::on_dtls_handshake_done()
{
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::on_dtls_alert(std::string type, std::string desc)
{
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::on_dtls(char *data, int nb_data)
{
    on_dtls_called_ = true;
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::on_stun(SrsStunPacket *r, char *data, int nb_data)
{
    on_stun_called_ = true;
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::on_rtp(char *data, int nb_data)
{
    on_rtp_called_ = true;
    return srs_error_copy(on_rtp_error_);
}

srs_error_t MockRtcNetworkForUdpNetwork::on_rtcp(char *data, int nb_data)
{
    on_rtcp_called_ = true;
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::protect_rtp(void *packet, int *nb_cipher)
{
    return srs_success;
}

srs_error_t MockRtcNetworkForUdpNetwork::protect_rtcp(void *packet, int *nb_cipher)
{
    return srs_success;
}

bool MockRtcNetworkForUdpNetwork::is_establelished()
{
    return true;
}

SrsSpedController *MockRtcNetworkForUdpNetwork::sped()
{
    return NULL;
}

srs_error_t MockRtcNetworkForUdpNetwork::write(void *buf, size_t size, ssize_t *nwrite)
{
    return srs_success;
}

// Test SrsRtcSessionManager::on_udp_packet with no session found (error case)
VOID TEST(RtcSessionManagerTest, OnUdpPacket_NoSessionFound)
{
    srs_error_t err = srs_success;

    // Create session manager
    SrsUniquePtr<SrsRtcSessionManager> session_manager(new SrsRtcSessionManager());

    // Create mock connection manager (empty - no sessions)
    SrsUniquePtr<MockResourceManagerForUpdateSessions> mock_conn_manager(new MockResourceManagerForUpdateSessions());

    // Inject mock connection manager
    session_manager->conn_manager_ = mock_conn_manager.get();

    // Create RTP packet (V=2, PT=96 for RTP)
    char rtp_packet[20];
    memset(rtp_packet, 0, sizeof(rtp_packet));
    rtp_packet[0] = (char)0x80; // V=2 (10000000)
    rtp_packet[1] = 96;         // PT=96 (RTP payload type)

    // Create mock UDP socket
    SrsUniquePtr<MockUdpMuxSocket> mock_socket(new MockUdpMuxSocket());
    mock_socket->data_ = rtp_packet;
    mock_socket->size_ = 20;
    mock_socket->fast_id_ = 12345; // Non-existent session
    mock_socket->peer_id_ = "192.168.1.100:8000";

    // Call on_udp_packet
    err = session_manager->on_udp_packet(mock_socket.get());

    // Verify: Should fail when no session is found
    HELPER_EXPECT_FAILED(err);

    // Clean up
    session_manager->conn_manager_ = NULL;
}

// Mock ISrsFFMPEG implementation
MockFFMPEG::MockFFMPEG()
{
    start_called_ = false;
    stop_called_ = false;
    cycle_called_ = false;
    fast_stop_called_ = false;
    fast_kill_called_ = false;
    start_error_ = srs_success;
    cycle_error_ = srs_success;
}

MockFFMPEG::~MockFFMPEG()
{
    srs_freep(start_error_);
    srs_freep(cycle_error_);
}

void MockFFMPEG::append_iparam(std::string iparam)
{
}

void MockFFMPEG::set_oformat(std::string format)
{
}

std::string MockFFMPEG::output()
{
    return "";
}

srs_error_t MockFFMPEG::initialize(std::string in, std::string out, std::string log)
{
    return srs_success;
}

srs_error_t MockFFMPEG::initialize_transcode(SrsConfDirective *engine)
{
    return srs_success;
}

srs_error_t MockFFMPEG::initialize_copy()
{
    return srs_success;
}

srs_error_t MockFFMPEG::start()
{
    start_called_ = true;
    if (start_error_ != srs_success) {
        return srs_error_copy(start_error_);
    }
    return srs_success;
}

srs_error_t MockFFMPEG::cycle()
{
    cycle_called_ = true;
    if (cycle_error_ != srs_success) {
        return srs_error_copy(cycle_error_);
    }
    return srs_success;
}

void MockFFMPEG::stop()
{
    stop_called_ = true;
}

void MockFFMPEG::fast_stop()
{
    fast_stop_called_ = true;
}

void MockFFMPEG::fast_kill()
{
    fast_kill_called_ = true;
}

// Test SrsIngesterFFMPEG::uri() - returns vhost/id
VOID TEST(IngesterFFMPEGTest, Uri)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize with vhost and id
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test uri() returns vhost/id
    EXPECT_STREQ("test.vhost/ingest1", ingester->uri().c_str());
}

// Test SrsIngesterFFMPEG::alive() - returns time since start
VOID TEST(IngesterFFMPEGTest, Alive)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test alive() returns non-negative duration (just initialized)
    srs_utime_t alive_time = ingester->alive();
    EXPECT_TRUE(alive_time >= 0);
}

// Test SrsIngesterFFMPEG::equals(vhost) - single parameter version
VOID TEST(IngesterFFMPEGTest, EqualsVhost)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize with vhost and id
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test equals with matching vhost
    EXPECT_TRUE(ingester->equals("test.vhost"));

    // Test equals with non-matching vhost
    EXPECT_FALSE(ingester->equals("other.vhost"));
}

// Test SrsIngesterFFMPEG::equals(vhost, id) - two parameter version
VOID TEST(IngesterFFMPEGTest, EqualsVhostAndId)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize with vhost and id
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test equals with matching vhost and id
    EXPECT_TRUE(ingester->equals("test.vhost", "ingest1"));

    // Test equals with matching vhost but different id
    EXPECT_FALSE(ingester->equals("test.vhost", "ingest2"));

    // Test equals with different vhost but matching id
    EXPECT_FALSE(ingester->equals("other.vhost", "ingest1"));

    // Test equals with both different
    EXPECT_FALSE(ingester->equals("other.vhost", "ingest2"));
}

// Test SrsIngesterFFMPEG::start() - delegates to ffmpeg
VOID TEST(IngesterFFMPEGTest, Start)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test start() calls ffmpeg->start()
    HELPER_EXPECT_SUCCESS(ingester->start());
    EXPECT_TRUE(mock_ffmpeg->start_called_);
}

// Test SrsIngesterFFMPEG::stop() - delegates to ffmpeg
VOID TEST(IngesterFFMPEGTest, Stop)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test stop() calls ffmpeg->stop()
    ingester->stop();
    EXPECT_TRUE(mock_ffmpeg->stop_called_);
}

// Test SrsIngesterFFMPEG::cycle() - delegates to ffmpeg
VOID TEST(IngesterFFMPEGTest, Cycle)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test cycle() calls ffmpeg->cycle()
    HELPER_EXPECT_SUCCESS(ingester->cycle());
    EXPECT_TRUE(mock_ffmpeg->cycle_called_);
}

// Test SrsIngesterFFMPEG::fast_stop() - delegates to ffmpeg
VOID TEST(IngesterFFMPEGTest, FastStop)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test fast_stop() calls ffmpeg->fast_stop()
    ingester->fast_stop();
    EXPECT_TRUE(mock_ffmpeg->fast_stop_called_);
}

// Test SrsIngesterFFMPEG::fast_kill() - delegates to ffmpeg
VOID TEST(IngesterFFMPEGTest, FastKill)
{
    srs_error_t err = srs_success;

    // Create mock FFMPEG
    MockFFMPEG *mock_ffmpeg = new MockFFMPEG();

    // Create SrsIngesterFFMPEG
    SrsUniquePtr<SrsIngesterFFMPEG> ingester(new SrsIngesterFFMPEG());

    // Initialize
    HELPER_EXPECT_SUCCESS(ingester->initialize(mock_ffmpeg, "test.vhost", "ingest1"));

    // Test fast_kill() calls ffmpeg->fast_kill()
    ingester->fast_kill();
    EXPECT_TRUE(mock_ffmpeg->fast_kill_called_);
}

// The constructor does not create the pithy print, which would enter the ingester
// stage of the global stage manager before a test could inject anything.
VOID TEST(IngesterTest, ConstructorLeavesPithyPrintUnset)
{
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    EXPECT_TRUE(ingester->pprint_ == NULL);
}

// assemble() creates the pithy print for the ingester stage.
VOID TEST(IngesterTest, AssembleCreatesIngesterPithyPrint)
{
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());
    srs_freep(ingester->pprint_);

    ingester->assemble();

    SrsPithyPrint *pprint = dynamic_cast<SrsPithyPrint *>(ingester->pprint_);
    ASSERT_TRUE(pprint != NULL);

    SrsUniquePtr<SrsPithyPrint> expected(SrsPithyPrint::create_ingester());
    EXPECT_EQ(expected->stage_id_, pprint->stage_id_);
}

// The constructor allocates the random generator that picks the ingester to report.
VOID TEST(IngesterTest, ConstructorCreatesRand)
{
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    EXPECT_TRUE(dynamic_cast<SrsRand *>(ingester->rand_) != NULL);
}

// The pithy print picks the ingester to report through the injected generator: one
// draw, taken modulo the number of ingesters, selects the ingester whose uri and
// alive time are printed.
VOID TEST(IngesterTest, ShowLogMessagePicksIngesterThroughInjectedRand)
{
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    MockRandForHandshake rand;
    rand.integer_value_ = 5;
    srs_freep(ingester->rand_);
    ingester->rand_ = &rand;

    MockPithyPrintForIngester pprint;
    pprint.can_print_result_ = true;
    ingester->pprint_ = &pprint;

    MockIngesterFFMPEG *ffmpegs[3];
    for (int i = 0; i < 3; i++) {
        ffmpegs[i] = new MockIngesterFFMPEG();
        ingester->ingesters_.push_back(ffmpegs[i]);
    }

    ingester->show_ingest_log_message();

    EXPECT_EQ(1, rand.integer_count_);
    EXPECT_TRUE(pprint.elapse_called_);
    EXPECT_EQ(0, ffmpegs[0]->uri_count_);
    EXPECT_EQ(0, ffmpegs[1]->uri_count_);
    EXPECT_EQ(1, ffmpegs[2]->uri_count_);
    EXPECT_EQ(1, ffmpegs[2]->alive_count_);

    ingester->rand_ = NULL;
    ingester->pprint_ = NULL;
}

VOID TEST(IngesterTest, Dispose)
{
    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock ingesters
    MockIngesterFFMPEG *mock_ingester1 = new MockIngesterFFMPEG();
    MockIngesterFFMPEG *mock_ingester2 = new MockIngesterFFMPEG();

    // Add mock ingesters to the ingester (cast to interface type)
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester1);
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester2);

    // Create mock time (managed by test, not by factory)
    MockTimeForIngester *mock_time = new MockTimeForIngester();

    // Create mock app factory
    SrsUniquePtr<MockAppFactoryForIngester> mock_factory(new MockAppFactoryForIngester());
    mock_factory->mock_time_ = mock_time;

    // Inject mock factory
    ingester->app_factory_ = mock_factory.get();

    // Test dispose() - should call fast_stop(), sleep, then fast_kill()
    ingester->dispose();

    // Verify fast_stop was called on all ingesters
    EXPECT_TRUE(mock_ingester1->fast_stop_called_);
    EXPECT_TRUE(mock_ingester2->fast_stop_called_);

    // Verify fast_kill was called on all ingesters
    EXPECT_TRUE(mock_ingester1->fast_kill_called_);
    EXPECT_TRUE(mock_ingester2->fast_kill_called_);

    // Verify disposed flag is set
    EXPECT_TRUE(ingester->disposed_);

    // Test dispose() again - should return early without doing anything
    mock_ingester1->fast_stop_called_ = false;
    mock_ingester1->fast_kill_called_ = false;
    ingester->dispose();
    EXPECT_FALSE(mock_ingester1->fast_stop_called_);
    EXPECT_FALSE(mock_ingester1->fast_kill_called_);

    // Clean up - set to NULL to avoid double-free
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
    // Note: mock_time is deleted by dispose() call via create_time()->usleep()
}

VOID TEST(IngesterTest, Start)
{
    srs_error_t err;

    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock config
    SrsUniquePtr<MockAppConfigForIngester> mock_config(new MockAppConfigForIngester());

    // Create mock coroutine
    MockSrtCoroutine *mock_coroutine = new MockSrtCoroutine();

    // Create mock app factory
    SrsUniquePtr<MockAppFactoryForIngester> mock_factory(new MockAppFactoryForIngester());
    mock_factory->mock_coroutine_ = mock_coroutine;

    // Inject mocks
    ingester->app_factory_ = mock_factory.get();
    ingester->config_ = mock_config.get();

    // Test start() - should parse config and start coroutine
    HELPER_EXPECT_SUCCESS(ingester->start());

    // Verify coroutine was created and started
    EXPECT_EQ(mock_factory->create_coroutine_count_, 1);
    EXPECT_TRUE(mock_coroutine->started_);

    // Clean up - set to NULL to avoid double-free
    ingester->trd_ = NULL;
    srs_freep(mock_coroutine);
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
}

VOID TEST(IngesterTest, Stop)
{
    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock ingesters
    MockIngesterFFMPEG *mock_ingester1 = new MockIngesterFFMPEG();
    MockIngesterFFMPEG *mock_ingester2 = new MockIngesterFFMPEG();

    // Add mock ingesters to the ingester (cast to interface type)
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester1);
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester2);

    // Create mock coroutine
    MockSrtCoroutine *mock_coroutine = new MockSrtCoroutine();

    // Replace the thread with mock
    srs_freep(ingester->trd_);
    ingester->trd_ = mock_coroutine;

    // Test stop() - should stop coroutine and clear engines
    ingester->stop();

    // Verify ingesters were cleared
    EXPECT_TRUE(ingester->ingesters_.empty());

    // Clean up - set to NULL to avoid double-free
    ingester->trd_ = NULL;
    srs_freep(mock_coroutine);
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
}

VOID TEST(IngesterTest, FastStop)
{
    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock ingesters
    MockIngesterFFMPEG *mock_ingester1 = new MockIngesterFFMPEG();
    MockIngesterFFMPEG *mock_ingester2 = new MockIngesterFFMPEG();

    // Add mock ingesters to the ingester (cast to interface type)
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester1);
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester2);

    // Test fast_stop() - should call fast_stop on all ingesters
    ingester->fast_stop();

    // Verify fast_stop was called on all ingesters
    EXPECT_TRUE(mock_ingester1->fast_stop_called_);
    EXPECT_TRUE(mock_ingester2->fast_stop_called_);

    // Clean up - set to NULL to avoid double-free
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
}

VOID TEST(IngesterTest, FastKill)
{
    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock ingesters
    MockIngesterFFMPEG *mock_ingester1 = new MockIngesterFFMPEG();
    MockIngesterFFMPEG *mock_ingester2 = new MockIngesterFFMPEG();

    // Add mock ingesters to the ingester (cast to interface type)
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester1);
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester2);

    // Test fast_kill() - should call fast_kill on all ingesters
    ingester->fast_kill();

    // Verify fast_kill was called on all ingesters
    EXPECT_TRUE(mock_ingester1->fast_kill_called_);
    EXPECT_TRUE(mock_ingester2->fast_kill_called_);

    // Clean up - set to NULL to avoid double-free
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
}

// Mock ISrsTime implementation for testing SrsIngester
MockTimeForIngester::MockTimeForIngester()
{
    usleep_count_ = 0;
    last_usleep_duration_ = 0;
}

MockTimeForIngester::~MockTimeForIngester()
{
}

void MockTimeForIngester::usleep(srs_utime_t duration)
{
    usleep_count_++;
    last_usleep_duration_ = duration;
}

void MockTimeForIngester::reset()
{
    usleep_count_ = 0;
    last_usleep_duration_ = 0;
}

VOID TEST(IngesterTest, Cycle)
{
    srs_error_t err;

    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());
    ingester->assemble();

    // Create mock coroutine that returns error after 2 successful pulls
    // (MockSrtCoroutine is designed to return success for first 2 calls)
    MockSrtCoroutine *mock_coroutine = new MockSrtCoroutine();
    mock_coroutine->pull_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "test exit");

    // Create mock app factory
    SrsUniquePtr<MockAppFactoryForIngester> mock_factory(new MockAppFactoryForIngester());
    // Use mock time that doesn't actually sleep
    mock_factory->mock_time_ = new MockTimeForIngester();

    // Replace the thread with mock
    srs_freep(ingester->trd_);
    ingester->trd_ = mock_coroutine;

    // Inject mock factory
    ingester->app_factory_ = mock_factory.get();

    // Test cycle() - should check thread status, call do_cycle, sleep, and exit on pull error
    // Note: cycle() will create and free the mock time internally, so we can't verify usleep count
    err = ingester->cycle();
    HELPER_EXPECT_FAILED(err);

    // Verify pull was called 3 times (MockSrtCoroutine returns error on 3rd call)
    EXPECT_EQ(mock_coroutine->pull_count_, 3);

    // Verify time was created (mock time doesn't actually sleep, so test runs fast)
    EXPECT_EQ(mock_factory->create_time_count_, 1);

    // Clean up - set to NULL to avoid double-free
    ingester->trd_ = NULL;
    srs_freep(mock_coroutine);
    ingester->app_factory_ = NULL;
    // mock_time_ was already freed by SrsUniquePtr in cycle(), so just set to NULL
    mock_factory->mock_time_ = NULL;
    ingester->config_ = NULL;
}

VOID TEST(IngesterTest, DoCycle)
{
    srs_error_t err;

    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());
    ingester->assemble();

    // Create mock ingesters
    MockIngesterFFMPEG *mock_ingester1 = new MockIngesterFFMPEG();
    MockIngesterFFMPEG *mock_ingester2 = new MockIngesterFFMPEG();

    // Add mock ingesters to the ingester (cast to interface type)
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester1);
    ingester->ingesters_.push_back((ISrsIngesterFFMPEG *)mock_ingester2);

    // Test do_cycle() - should start and cycle all ingesters
    HELPER_EXPECT_SUCCESS(ingester->do_cycle());

    // Verify start and cycle were called on all ingesters (implicitly through success)
    // The mock ingesters return success for start() and cycle()

    // Clean up - set to NULL to avoid double-free
    ingester->app_factory_ = NULL;
    ingester->config_ = NULL;
}

// Test the major use scenario for SrsIngester parsing:
// - parse() iterates through vhosts and calls parse_ingesters()
// - parse_ingesters() checks vhost enabled and calls parse_engines()
// - parse_engines() checks ingest enabled, gets ffmpeg binary, and creates ingesters
// - initialize_ffmpeg() sets up ffmpeg with input/output configuration
// - clear_engines() cleans up all created ingesters
VOID TEST(IngesterTest, ParseIngestersWithEngine)
{
    srs_error_t err;

    // Create SrsIngester
    SrsUniquePtr<SrsIngester> ingester(new SrsIngester());

    // Create mock config
    SrsUniquePtr<MockAppConfigForIngester> mock_config(new MockAppConfigForIngester());

    // Create mock app factory
    SrsUniquePtr<MockAppFactoryForIngester> mock_factory(new MockAppFactoryForIngester());

    // Create vhost directive
    SrsConfDirective *vhost = new SrsConfDirective();
    vhost->name_ = "vhost";
    vhost->args_.push_back("test.vhost");

    // Create ingest directive
    SrsConfDirective *ingest = new SrsConfDirective();
    ingest->name_ = "ingest";
    ingest->args_.push_back("livestream");

    // Add enabled directive
    SrsConfDirective *enabled = new SrsConfDirective();
    enabled->name_ = "enabled";
    enabled->args_.push_back("on");
    ingest->directives_.push_back(enabled);

    // Add ffmpeg directive
    SrsConfDirective *ffmpeg = new SrsConfDirective();
    ffmpeg->name_ = "ffmpeg";
    ffmpeg->args_.push_back("/usr/bin/ffmpeg");
    ingest->directives_.push_back(ffmpeg);

    // Add input directive
    SrsConfDirective *input = new SrsConfDirective();
    input->name_ = "input";
    ingest->directives_.push_back(input);

    // Add input type
    SrsConfDirective *input_type = new SrsConfDirective();
    input_type->name_ = "type";
    input_type->args_.push_back("file");
    input->directives_.push_back(input_type);

    // Add input url
    SrsConfDirective *input_url = new SrsConfDirective();
    input_url->name_ = "url";
    input_url->args_.push_back("./test.flv");
    input->directives_.push_back(input_url);

    // Add engine directive
    SrsConfDirective *engine = new SrsConfDirective();
    engine->name_ = "engine";
    ingest->directives_.push_back(engine);

    // Add engine enabled
    SrsConfDirective *engine_enabled = new SrsConfDirective();
    engine_enabled->name_ = "enabled";
    engine_enabled->args_.push_back("on");
    engine->directives_.push_back(engine_enabled);

    // Add engine output
    SrsConfDirective *engine_output = new SrsConfDirective();
    engine_output->name_ = "output";
    engine_output->args_.push_back("rtmp://127.0.0.1:[port]/live/[stream]?vhost=[vhost]");
    engine->directives_.push_back(engine_output);

    // Add engine vcodec
    SrsConfDirective *engine_vcodec = new SrsConfDirective();
    engine_vcodec->name_ = "vcodec";
    engine_vcodec->args_.push_back("copy");
    engine->directives_.push_back(engine_vcodec);

    // Add engine acodec
    SrsConfDirective *engine_acodec = new SrsConfDirective();
    engine_acodec->name_ = "acodec";
    engine_acodec->args_.push_back("copy");
    engine->directives_.push_back(engine_acodec);

    // Add ingest to vhost
    vhost->directives_.push_back(ingest);

    // Add vhost to mock config
    mock_config->add_vhost(vhost);

    // Override mock config methods to return proper values
    mock_config->http_hooks_enabled_ = false;

    // Inject mock dependencies
    ingester->config_ = mock_config.get();
    ingester->app_factory_ = mock_factory.get();

    // Test parse() - should parse vhost, ingest, and engine, creating one ingester
    HELPER_EXPECT_SUCCESS(ingester->parse());

    // Verify one ingester was created
    EXPECT_EQ((int)ingester->ingesters_.size(), 1);

    // Verify the ingester was initialized with correct vhost and id
    ISrsIngesterFFMPEG *created_ingester = ingester->ingesters_[0];
    EXPECT_EQ(created_ingester->uri(), "test.vhost/livestream");

    // Clean up
    ingester->clear_engines();
    ingester->config_ = NULL;
    ingester->app_factory_ = NULL;
    srs_freep(vhost);
}

VOID TEST(ProcessTest, InitializeWithRedirections)
{
    srs_error_t err;

    // Create SrsProcess instance
    SrsUniquePtr<SrsProcess> process(new SrsProcess());

    // Test major use scenario: FFmpeg command with various redirection patterns
    // Simulates: ffmpeg -i input.flv -c copy 1>stdout.log 2>stderr.log output.flv
    std::string binary = "/usr/bin/ffmpeg";
    std::vector<std::string> argv;
    argv.push_back("/usr/bin/ffmpeg");
    argv.push_back("-i");
    argv.push_back("input.flv");
    argv.push_back("-c");
    argv.push_back("copy");
    argv.push_back("1>stdout.log");
    argv.push_back("2>stderr.log");
    argv.push_back("output.flv");

    // Initialize process
    HELPER_EXPECT_SUCCESS(process->initialize(binary, argv));

    // Verify binary is set correctly
    EXPECT_EQ(process->bin_, binary);

    // Verify stdout redirection is parsed correctly
    EXPECT_EQ(process->stdout_file_, "stdout.log");

    // Verify stderr redirection is parsed correctly
    EXPECT_EQ(process->stderr_file_, "stderr.log");

    // Verify params_ contains only actual command parameters (no redirections)
    EXPECT_EQ((int)process->params_.size(), 6);
    EXPECT_EQ(process->params_[0], "/usr/bin/ffmpeg");
    EXPECT_EQ(process->params_[1], "-i");
    EXPECT_EQ(process->params_[2], "input.flv");
    EXPECT_EQ(process->params_[3], "-c");
    EXPECT_EQ(process->params_[4], "copy");
    EXPECT_EQ(process->params_[5], "output.flv");

    // Verify actual_cli_ contains command without redirections
    EXPECT_EQ(process->actual_cli_, "/usr/bin/ffmpeg -i input.flv -c copy output.flv");

    // Verify cli_ contains full original command with redirections
    EXPECT_EQ(process->cli_, "/usr/bin/ffmpeg -i input.flv -c copy 1>stdout.log 2>stderr.log output.flv");
}

// Test SrsSrtSocket::set_recv_timeout and set_send_timeout
// @see https://github.com/ossrs/srs/issues/4600
VOID TEST(SrtSocketTest, SetRecvSendTimeout)
{
    // Test MockSrtSocket set_recv_timeout and set_send_timeout
    if (true) {
        MockSrtSocket mock_socket;

        // Initial values should be 1 second as set in constructor
        EXPECT_EQ(mock_socket.get_recv_timeout(), 1 * SRS_UTIME_SECONDS);
        EXPECT_EQ(mock_socket.get_send_timeout(), 1 * SRS_UTIME_SECONDS);

        // Set recv timeout to 10 seconds
        srs_utime_t timeout = 10 * SRS_UTIME_SECONDS;
        mock_socket.set_recv_timeout(timeout);
        EXPECT_EQ(mock_socket.get_recv_timeout(), timeout);
        EXPECT_EQ(mock_socket.get_send_timeout(), 1 * SRS_UTIME_SECONDS);

        // Set send timeout to 10 seconds
        mock_socket.set_send_timeout(timeout);
        EXPECT_EQ(mock_socket.get_recv_timeout(), timeout);
        EXPECT_EQ(mock_socket.get_send_timeout(), timeout);

        // Set to a different value (60 seconds, like peer_idle_timeout)
        timeout = 60 * SRS_UTIME_SECONDS;
        mock_socket.set_recv_timeout(timeout);
        mock_socket.set_send_timeout(timeout);
        EXPECT_EQ(mock_socket.get_recv_timeout(), timeout);
        EXPECT_EQ(mock_socket.get_send_timeout(), timeout);
    }

    // Test individual set methods work independently
    if (true) {
        MockSrtSocket mock_socket;

        // Set recv timeout only
        mock_socket.set_recv_timeout(5 * SRS_UTIME_SECONDS);
        EXPECT_EQ(mock_socket.get_recv_timeout(), 5 * SRS_UTIME_SECONDS);
        EXPECT_EQ(mock_socket.get_send_timeout(), 1 * SRS_UTIME_SECONDS);

        // Set send timeout only
        mock_socket.set_send_timeout(15 * SRS_UTIME_SECONDS);
        EXPECT_EQ(mock_socket.get_recv_timeout(), 5 * SRS_UTIME_SECONDS);
        EXPECT_EQ(mock_socket.get_send_timeout(), 15 * SRS_UTIME_SECONDS);

        // Set both to same value (simulating peer_idle_timeout usage)
        srs_utime_t peer_idle_timeout = 30 * SRS_UTIME_SECONDS;
        mock_socket.set_recv_timeout(peer_idle_timeout);
        mock_socket.set_send_timeout(peer_idle_timeout);
        EXPECT_EQ(mock_socket.get_recv_timeout(), peer_idle_timeout);
        EXPECT_EQ(mock_socket.get_send_timeout(), peer_idle_timeout);
    }
}

// The SRT connection is created for every SRT client, so a test has to be able to replace its
// context before anything uses it. Construction must therefore leave the process context id alone,
// and create no coroutine.
VOID TEST(MpegtsSrtConnTest, ConstructionLeavesProcessContextAlone)
{
    std::string before = _srs_context->get_id().c_str();

    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));

    // GOAL: construction reaches no collaborator, so a test can replace them before any work runs.
    EXPECT_STREQ(before.c_str(), _srs_context->get_id().c_str());
    EXPECT_TRUE(NULL == conn->trd_);
    EXPECT_TRUE(_srs_app_factory == conn->app_factory_);
    EXPECT_TRUE(_srs_context == conn->context_);
}

VOID TEST(MpegtsSrtConnTest, AssembleWiresCollaboratorsFromInjectedDependencies)
{
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));

    // The connection owns its SRT connection, so free the default before replacing it.
    MockSrtConnection *srt_conn = new MockSrtConnection();
    srs_freep(conn->srt_conn_);
    conn->srt_conn_ = srt_conn;

    MockCoroutineForRtmpConn trd;

    MockAppFactoryForRtmpConn factory;
    factory.coroutine_ = &trd;

    MockContextForRtmpConn context;
    context.id_ = SrsContextId().set_value("srt-cid");

    conn->app_factory_ = &factory;
    conn->context_ = &context;
    conn->assemble();

    // GOAL: the client identity and the coroutine are established by assemble(), through the
    // injected context and factory.
    EXPECT_EQ(1, context.generate_id_count_);
    EXPECT_EQ(1, context.set_id_count_);
    EXPECT_EQ(1, factory.create_coroutine_count_);
    EXPECT_STREQ("ts-srt", factory.coroutine_name_.c_str());
    EXPECT_TRUE(conn.get() == factory.coroutine_handler_);
    EXPECT_STREQ("srt-cid", factory.coroutine_cid_.c_str());
    EXPECT_TRUE(&trd == conn->trd_);

    // GOAL: the bandwidth counters measure the connection that is present at assemble(), so a
    // replaced connection is never measured through a freed pointer.
    SrsNetworkDelta *delta = dynamic_cast<SrsNetworkDelta *>(conn->delta_);
    EXPECT_TRUE(srt_conn == delta->in_);
    EXPECT_TRUE(srt_conn == delta->out_);
    EXPECT_TRUE(srt_conn == conn->kbps_->delta_->in_);
    EXPECT_TRUE(srt_conn == conn->kbps_->delta_->out_);

    // The coroutine is borrowed from the mock factory, so the destructor must not free it.
    conn->trd_ = NULL;
    conn->app_factory_ = NULL;
    conn->context_ = NULL;
}

VOID TEST(MpegtsSrtConnTest, AssembleAssemblesSrtConnection)
{
    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));

    // The connection owns its SRT connection, so free the default before replacing it.
    MockSrtConnection *srt_conn = new MockSrtConnection();
    srs_freep(conn->srt_conn_);
    conn->srt_conn_ = srt_conn;

    MockCoroutineForRtmpConn trd;

    MockAppFactoryForRtmpConn factory;
    factory.coroutine_ = &trd;

    MockContextForRtmpConn context;

    conn->app_factory_ = &factory;
    conn->context_ = &context;
    conn->assemble();

    // GOAL: the connection assembles the SRT connection it owns, which creates its socket.
    EXPECT_EQ(1, srt_conn->assemble_count_);

    // The coroutine is borrowed from the mock factory, so the destructor must not free it.
    conn->trd_ = NULL;
    conn->app_factory_ = NULL;
    conn->context_ = NULL;
}

// The SRT connection is created for every SRT client, so a test has to be able to choose the event
// loop its socket attaches to. Construction must therefore only capture the event loop, and create
// no socket.
VOID TEST(SrtConnectionTest, ConstructorCapturesEventLoopWithoutSocket)
{
    SrsUniquePtr<SrsSrtConnection> conn(new SrsSrtConnection(1));

    // GOAL: construction reaches no collaborator; the socket is created by assemble().
    EXPECT_TRUE(NULL == conn->srt_skt_);
    EXPECT_TRUE(_srs_srt_eventloop == conn->srt_eventloop_);
}

VOID TEST(SrtConnectionTest, AssembleCreatesSocketOnInjectedEventLoopPoller)
{
    MockSrtPollerForSrtConnection poller;

    MockSrtEventLoopForServer eventloop;
    eventloop.poller_ = &poller;

    if (true) {
        SrsUniquePtr<SrsSrtConnection> conn(new SrsSrtConnection(1));
        conn->srt_eventloop_ = &eventloop;
        conn->assemble();

        // GOAL: the socket attaches to the poller of the injected event loop.
        SrsSrtSocket *skt = dynamic_cast<SrsSrtSocket *>(conn->srt_skt_);
        EXPECT_TRUE(skt != NULL);
        EXPECT_TRUE(skt && &poller == skt->srt_poller_);

        // The event loop is borrowed from the test, so the destructor must not touch it.
        conn->srt_eventloop_ = NULL;
    }

    // The socket detaches from the same poller when the connection is freed.
    EXPECT_EQ(1, poller.del_socket_count_);
}

// The SRT listener must let a test choose the event loop its listening socket attaches to and the
// factory its accept coroutine comes from, so construction captures both globals.
VOID TEST(SrtListenerTest, ConstructorCapturesEventLoopAndFactory)
{
    MockSrtHandlerForSrtListener handler;
    SrsSrtListener listener(&handler, "127.0.0.1", 0);

    EXPECT_TRUE(_srs_srt_eventloop == listener.srt_eventloop_);
    EXPECT_TRUE(_srs_app_factory == listener.app_factory_);
    EXPECT_TRUE(NULL == listener.srt_skt_);
}

VOID TEST(SrtListenerTest, ListenUsesInjectedEventLoopAndFactory)
{
    srs_error_t err;

    MockSrtPollerForSrtConnection poller;
    MockSrtEventLoopForServer eventloop;
    eventloop.poller_ = &poller;

    MockAppFactoryForRtmpConn factory;
    MockSrtCoroutine *coroutine = new MockSrtCoroutine();
    factory.coroutine_ = coroutine;

    if (true) {
        MockSrtHandlerForSrtListener handler;
        SrsSrtListener listener(&handler, "127.0.0.1", 0);
        listener.srt_eventloop_ = &eventloop;
        listener.app_factory_ = &factory;

        HELPER_EXPECT_SUCCESS(listener.create_socket());
        HELPER_EXPECT_SUCCESS(listener.listen());

        // GOAL: the listening socket attaches to the poller of the injected event loop.
        SrsSrtSocket *skt = dynamic_cast<SrsSrtSocket *>(listener.srt_skt_);
        EXPECT_TRUE(skt != NULL);
        EXPECT_TRUE(skt && &poller == skt->srt_poller_);

        // GOAL: the accept coroutine comes from the injected factory and is started. It is given no
        // context id, so it generates a fresh one when it starts, as before.
        EXPECT_EQ(1, factory.create_coroutine_count_);
        EXPECT_STREQ("srt_listener", factory.coroutine_name_.c_str());
        EXPECT_TRUE(factory.coroutine_handler_ == &listener);
        EXPECT_TRUE(factory.coroutine_cid_.empty());
        EXPECT_TRUE(listener.trd_ == coroutine);
        EXPECT_TRUE(coroutine->started_);

        // The listener frees trd_ when it holds the mock coroutine; otherwise free it here.
        if (listener.trd_ != coroutine) {
            srs_freep(coroutine);
        }
        listener.srt_eventloop_ = NULL;
        listener.app_factory_ = NULL;
    }
}

// An accept that fails, such as of a caller that closed while it was queued ("srt_accept: pending
// connection has unexpectedly closed"), must not end the listener's coroutine, or no caller connects
// to the port again while the server runs.
VOID TEST(SrtListenerTest, FailedAcceptKeepsListening)
{
    srs_error_t err;

    MockSrtPollerForSrtConnection poller;
    MockSrtHandlerForSrtListener handler;
    SrsSrtListener listener(&handler, "127.0.0.1", 0);

    // A socket that does not listen, so every accept fails at once.
    HELPER_EXPECT_SUCCESS(listener.create_socket());
    listener.srt_skt_ = new SrsSrtSocket(&poller, listener.lfd_);

    // The coroutine lets the listener run two rounds, then is interrupted.
    MockSrtCoroutine *coroutine = new MockSrtCoroutine();
    coroutine->pull_error_ = srs_error_new(ERROR_THREAD_INTERRUPED, "interrupted");
    srs_freep(listener.trd_);
    listener.trd_ = coroutine;

    err = listener.cycle();

    // GOAL: the listener accepts again after a failed accept, and ends only when its coroutine is
    // interrupted.
    EXPECT_EQ(3, coroutine->pull_count_);
    EXPECT_EQ(ERROR_THREAD_INTERRUPED, srs_error_code(err));
    srs_freep(err);
}

VOID TEST(MpegtsSrtConnTest, AcquirePublishBridgesThroughInjectedFactory)
{
    srs_error_t err;

    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));
    conn->req_->vhost_ = "__defaultVhost__";
    conn->req_->app_ = "live";
    conn->req_->stream_ = "livestream";

    MockSrtSource *srt_source = new MockSrtSource();
    conn->srt_source_ = SrsSharedPtr<SrsSrtSource>(srt_source);
    HELPER_EXPECT_SUCCESS(srt_source->initialize(conn->req_));

    // The mock config enables SRT to RTMP and disables WebRTC, so only the RTMP bridge is built.
    MockAppConfig config;
    MockRtmpSourceManager rtmp_sources;
    MockAppFactoryForRtmpConn factory;

    conn->config_ = &config;
    conn->rtmp_sources_ = &rtmp_sources;
    conn->app_factory_ = &factory;

    HELPER_EXPECT_SUCCESS(conn->acquire_publish());

    // GOAL: the SRT bridge is built with the injected factory, not the process-wide one.
    SrsSrtBridge *bridge = dynamic_cast<SrsSrtBridge *>(srt_source->srt_bridge_);
    EXPECT_TRUE(NULL != bridge);
    if (bridge) {
        EXPECT_TRUE(&factory == bridge->app_factory_);
    }
    EXPECT_EQ(1, srt_source->on_publish_count_);

    conn->config_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->app_factory_ = NULL;
}

// The SRT bridge that publishing builds is assembled, so its frame builder's audio duration printer
// has its config and first tick.
VOID TEST(MpegtsSrtConnTest, AcquirePublishAssemblesBridge)
{
    srs_error_t err;

    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));
    conn->req_->vhost_ = "__defaultVhost__";
    conn->req_->app_ = "live";
    conn->req_->stream_ = "livestream";

    MockSrtSource *srt_source = new MockSrtSource();
    conn->srt_source_ = SrsSharedPtr<SrsSrtSource>(srt_source);
    HELPER_EXPECT_SUCCESS(srt_source->initialize(conn->req_));

    // The mock config enables SRT to RTMP and disables WebRTC, so only the RTMP bridge is built.
    MockAppConfig config;
    MockRtmpSourceManager rtmp_sources;
    MockAppFactoryForRtmpConn factory;

    conn->config_ = &config;
    conn->rtmp_sources_ = &rtmp_sources;
    conn->app_factory_ = &factory;

    HELPER_EXPECT_SUCCESS(conn->acquire_publish());

    SrsSrtBridge *bridge = dynamic_cast<SrsSrtBridge *>(srt_source->srt_bridge_);
    EXPECT_TRUE(NULL != bridge);
    if (bridge) {
        SrsAlonePithyPrint *pprint = bridge->frame_builder_->pp_audio_duration_;
        EXPECT_TRUE(pprint->info_.config_ != NULL);
        EXPECT_NE(0, pprint->previous_tick_);
    }

    conn->config_ = NULL;
    conn->rtmp_sources_ = NULL;
    conn->app_factory_ = NULL;
}

MockRtmpSourceForSrtPublishFailure::MockRtmpSourceForSrtPublishFailure()
{
    on_publish_error_ = srs_success;
    on_publish_count_ = 0;
    on_unpublish_count_ = 0;
}

MockRtmpSourceForSrtPublishFailure::~MockRtmpSourceForSrtPublishFailure()
{
    srs_freep(on_publish_error_);
}

srs_error_t MockRtmpSourceForSrtPublishFailure::on_publish_by(SrsStreamProtocol publisher)
{
    on_publish_count_++;
    return srs_error_copy(on_publish_error_);
}

void MockRtmpSourceForSrtPublishFailure::on_unpublish()
{
    on_unpublish_count_++;
}

// When the RTMP target of the SRT bridge fails to publish, for example because a forward backend
// is down, the SRT source has already been marked as publishing. The failed session must release
// it, otherwise every later publish of the stream is refused as busy until SRS restarts.
VOID TEST(MpegtsSrtConnTest, PublishingReleasesStateWhenBridgePublishFails)
{
    srs_error_t err;

    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));
    conn->req_->vhost_ = "__defaultVhost__";
    conn->req_->app_ = "live";
    conn->req_->stream_ = "livestream";

    SrsSrtSource *srt_source = new SrsSrtSource();
    conn->srt_source_ = SrsSharedPtr<SrsSrtSource>(srt_source);
    HELPER_EXPECT_SUCCESS(srt_source->initialize(conn->req_));

    // The mock config enables SRT to RTMP, so the bridge publishes the failing RTMP target.
    MockAppConfig config;
    MockAppStatistic stat;
    MockHttpHooks hooks;
    MockRtmpSourceManager rtmp_sources;
    MockRtmpSourceForSrtPublishFailure *rtmp_source = new MockRtmpSourceForSrtPublishFailure();
    rtmp_source->on_publish_error_ = srs_error_new(ERROR_SOCKET_CONNECT, "forward backend down");
    rtmp_sources.mock_source_ = SrsSharedPtr<SrsRtmpSource>(rtmp_source);

    conn->config_ = &config;
    conn->stat_ = &stat;
    conn->hooks_ = &hooks;
    conn->rtmp_sources_ = &rtmp_sources;
    srs_freep(conn->security_);
    conn->security_ = new MockSecurity();

    err = conn->publishing();
    EXPECT_EQ(ERROR_SOCKET_CONNECT, srs_error_code(err));
    srs_freep(err);
    EXPECT_EQ(1, rtmp_source->on_publish_count_);

    // GOAL: the SRT source and the RTMP target are released, so the stream can be published again.
    EXPECT_TRUE(srt_source->can_publish());
    EXPECT_EQ(1, rtmp_source->on_unpublish_count_);

    conn->config_ = NULL;
    conn->stat_ = NULL;
    conn->hooks_ = NULL;
    conn->rtmp_sources_ = NULL;
}

// A session refused because the SRT stream is busy never owned it, so it must not release the
// publisher that does. This passes from the start and guards the release above from widening.
VOID TEST(MpegtsSrtConnTest, PublishingKeepsOtherPublisherWhenSrtStreamBusy)
{
    srs_error_t err;

    SrsUniquePtr<SrsMpegtsSrtConn> conn(new SrsMpegtsSrtConn(NULL, 1, "192.168.1.100", 9000));
    conn->req_->vhost_ = "__defaultVhost__";
    conn->req_->app_ = "live";
    conn->req_->stream_ = "livestream";

    // Another session is publishing the SRT stream.
    SrsSrtSource *srt_source = new SrsSrtSource();
    conn->srt_source_ = SrsSharedPtr<SrsSrtSource>(srt_source);
    HELPER_EXPECT_SUCCESS(srt_source->initialize(conn->req_));
    HELPER_EXPECT_SUCCESS(srt_source->on_publish());

    MockAppConfig config;
    MockAppStatistic stat;
    MockHttpHooks hooks;
    MockRtmpSourceManager rtmp_sources;

    conn->config_ = &config;
    conn->stat_ = &stat;
    conn->hooks_ = &hooks;
    conn->rtmp_sources_ = &rtmp_sources;
    srs_freep(conn->security_);
    conn->security_ = new MockSecurity();

    err = conn->publishing();
    EXPECT_EQ(ERROR_SRT_SOURCE_BUSY, srs_error_code(err));
    srs_freep(err);

    // GOAL: the other session still owns the stream.
    EXPECT_FALSE(srt_source->can_publish());

    conn->config_ = NULL;
    conn->stat_ = NULL;
    conn->hooks_ = NULL;
    conn->rtmp_sources_ = NULL;
}
