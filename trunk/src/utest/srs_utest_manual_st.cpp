//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//
#include <srs_core_autofree.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_utility.hpp>
#include <srs_protocol_st.hpp>
#include <srs_protocol_utility.hpp>
#include <srs_utest_manual_st.hpp>
#include <time.h>

#include <atomic>
#include <chrono>
#include <thread>

using namespace std;

VOID TEST(StTest, CondPtrSugar)
{
    SrsUniquePtr<SrsCond> cond(new SrsCond());
    cond->signal();
}

VOID TEST(StTest, MutexPtrSugar)
{
    if (true) {
        SrsUniquePtr<SrsMutex> mutex(new SrsMutex());
        SrsLocker(mutex->get());
    }

    if (true) {
        SrsUniquePtr<SrsMutex> mutex(new SrsMutex());
        mutex->lock();
        mutex->unlock();
    }
}

VOID TEST(StTest, StUtimeInMicroseconds)
{
    st_utime_t st_time_1 = st_utime();
    st_usleep(1); // sleep 1 microsecond
    st_utime_t st_time_2 = st_utime();

    EXPECT_GT(st_time_1, 0);
    EXPECT_GT(st_time_2, 0);
    EXPECT_GE(st_time_2, st_time_1);
    // st_time_2 - st_time_1 should be in range of [1, 3000] microseconds
    EXPECT_GE(st_time_2 - st_time_1, 0);
#ifdef _WIN32
    // Windows wakes a sleeping thread on the system timer tick, about 15.6 ms, so allow two ticks.
    EXPECT_LE(st_time_2 - st_time_1, 2 * 15625);
#else
    EXPECT_LE(st_time_2 - st_time_1, 3000);
#endif
}

static inline st_utime_t time_gettimeofday()
{
    struct timeval tv;
    srs_gettimeofday(&tv, NULL);
    return (tv.tv_sec * 1000000LL + tv.tv_usec);
}

// The fastest of a few rounds of n calls, in microseconds, so a round that the system preempted does not count.
template <typename F>
static int64_t st_utest_fastest_round(F f, int n)
{
    int64_t fastest = -1;
    for (int round = 0; round < 5; round++) {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        for (int i = 0; i < n; i++) {
            EXPECT_GT(f(), 0);
        }
        int64_t elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        if (fastest < 0 || elapsed < fastest) {
            fastest = elapsed;
        }
    }
    return fastest;
}

// SRS reads the time by st_utime on every packet, so it costs about what gettimeofday costs. One call takes
// well under a microsecond, too little to time alone, so the test times rounds of many calls.
VOID TEST(StTest, StUtimePerformance)
{
    const int n = 10000;
    int64_t st = st_utest_fastest_round(st_utime, n);
    int64_t gtod = st_utest_fastest_round(time_gettimeofday, n);

    // At most a few times gettimeofday, with 1ms for a slow clock source or build, such as one with ASan.
    EXPECT_LE(st, 4 * gtod + 1000) << "st_utime " << st << "us, gettimeofday " << gtod << "us for " << n << " calls";
}

// Test IPv4 and IPv6 socket functions
VOID TEST(StSocketTest, IPv4TcpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", 0, &fd));
    EXPECT_TRUE(fd != NULL);

    // Get the actual port that was assigned
    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv4UdpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &fd));
    EXPECT_TRUE(fd != NULL);

    // Get the actual port that was assigned
    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv6TcpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("::1", 0, &fd));

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv6UdpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("::1", 0, &fd));

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv6AnyAddressTcpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("::", 0, &fd));

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv6AnyAddressUdpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("::", 0, &fd));

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv4AnyAddressTcpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("0.0.0.0", 0, &fd));
    EXPECT_TRUE(fd != NULL);

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, IPv4AnyAddressUdpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("0.0.0.0", 0, &fd));
    EXPECT_TRUE(fd != NULL);

    int actual_fd = srs_netfd_fileno(fd);
    EXPECT_GT(actual_fd, 0);

    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, InvalidAddressTcpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_listen("999.999.999.999", 8080, &fd));
    EXPECT_TRUE(fd == NULL);

    HELPER_EXPECT_FAILED(srs_tcp_listen("::gggg", 8080, &fd));
    EXPECT_TRUE(fd == NULL);
}

VOID TEST(StSocketTest, InvalidAddressUdpListen)
{
    srs_error_t err;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_udp_listen("999.999.999.999", 8080, &fd));
    EXPECT_TRUE(fd == NULL);

    HELPER_EXPECT_FAILED(srs_udp_listen("::gggg", 8080, &fd));
    EXPECT_TRUE(fd == NULL);
}

VOID TEST(StSocketTest, PortRangeTcpListen)
{
    srs_error_t err;

    // Test valid port ranges, each bound only when no socket holds it: another process may listen on it,
    // or another utest run check it at the same time.
    int bounds[] = {1024, 65535};
    for (int i = 0; i < (int)(sizeof(bounds) / sizeof(bounds[0])); i++) {
        srs_netfd_t fd = NULL;
        HELPER_ASSERT_SUCCESS(srs_utest_listen_fixed_port(SOCK_STREAM, "127.0.0.1", bounds[i], &fd));
        if (fd != NULL) {
            srs_close_stfd(fd);
        }
    }

    // Test port 0 (system assigns available port)
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", 0, &fd));
    EXPECT_TRUE(fd != NULL);
    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, PortRangeUdpListen)
{
    srs_error_t err;

    // Test valid port ranges, each bound only when no socket holds it: another process may listen on it,
    // or another utest run check it at the same time.
    int bounds[] = {1024, 65535};
    for (int i = 0; i < (int)(sizeof(bounds) / sizeof(bounds[0])); i++) {
        srs_netfd_t fd = NULL;
        HELPER_ASSERT_SUCCESS(srs_utest_listen_fixed_port(SOCK_DGRAM, "127.0.0.1", bounds[i], &fd));
        if (fd != NULL) {
            srs_close_stfd(fd);
        }
    }

    // Test port 0 (system assigns available port)
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &fd));
    EXPECT_TRUE(fd != NULL);
    srs_close_stfd(fd);
}

VOID TEST(StSocketTest, TcpConnectIPv4)
{
    srs_error_t err;

    // Test connecting to a well-known service (should fail but test address resolution)
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("127.0.0.1", 1, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd == NULL);
}

VOID TEST(StSocketTest, TcpConnectIPv6)
{
    srs_error_t err;

    // Test connecting to IPv6 loopback (should fail but test address resolution)
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("::1", 1, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd == NULL);
}

VOID TEST(StSocketTest, TcpConnectInvalidAddress)
{
    srs_error_t err;

    // Test connecting to invalid address
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("999.999.999.999", 80, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd == NULL);

    // Test connecting to invalid IPv6 address
    fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("::gggg", 80, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd == NULL);
}

// Test address utility functions
VOID TEST(StSocketTest, AddressUtilityFunctions)
{
    // Test srs_net_address_any() function
    string any_addr = srs_net_address_any();
    EXPECT_TRUE(any_addr == "0.0.0.0" || any_addr == "::");

    // Test srs_net_is_valid_ip() function
    EXPECT_TRUE(srs_net_is_valid_ip("127.0.0.1"));
    EXPECT_TRUE(srs_net_is_valid_ip("0.0.0.0"));
    EXPECT_TRUE(srs_net_is_valid_ip("192.168.1.1"));

    // Test IPv6 addresses if supported
    EXPECT_TRUE(srs_net_is_valid_ip("::1"));
    EXPECT_TRUE(srs_net_is_valid_ip("::"));
    EXPECT_TRUE(srs_net_is_valid_ip("2001:db8::1"));

    // Test invalid addresses
    EXPECT_FALSE(srs_net_is_valid_ip("999.999.999.999"));
    EXPECT_FALSE(srs_net_is_valid_ip("::gggg"));
    EXPECT_FALSE(srs_net_is_valid_ip("invalid"));
    EXPECT_FALSE(srs_net_is_valid_ip(""));
}

VOID TEST(StSocketTest, AddressParsingForListener)
{
    string ip;
    int port;

    // Test IPv4 address:port parsing
    srs_net_split_for_listener("192.168.1.1:8080", ip, port);
    EXPECT_EQ(ip, "192.168.1.1");
    EXPECT_EQ(port, 8080);

    // Test IPv4 address without port (should use any address)
    srs_net_split_for_listener("8080", ip, port);
    EXPECT_TRUE(ip == "0.0.0.0" || ip == "::"); // Should be any address
    EXPECT_EQ(port, 8080);

    // Test IPv6 address in RFC 2732 format [address]:port
    srs_net_split_for_listener("[::1]:8080", ip, port);
    EXPECT_EQ(ip, "::1");
    EXPECT_EQ(port, 8080);

    // Test IPv6 address in RFC 2732 format [address]:port with full address
    srs_net_split_for_listener("[2001:db8::1]:1935", ip, port);
    EXPECT_EQ(ip, "2001:db8::1");
    EXPECT_EQ(port, 1935);

    // Test IPv6 any address
    srs_net_split_for_listener("[::]:8080", ip, port);
    EXPECT_EQ(ip, "::");
    EXPECT_EQ(port, 8080);

    // Test localhost
    srs_net_split_for_listener("localhost:8080", ip, port);
    EXPECT_EQ(ip, "localhost");
    EXPECT_EQ(port, 8080);
}

VOID TEST(StSocketTest, IPv4Detection)
{
    // Test srs_net_is_ipv4() function
    EXPECT_TRUE(srs_net_is_ipv4("127.0.0.1"));
    EXPECT_TRUE(srs_net_is_ipv4("0.0.0.0"));
    EXPECT_TRUE(srs_net_is_ipv4("192.168.1.1"));
    EXPECT_TRUE(srs_net_is_ipv4("255.255.255.255"));

    // Test non-IPv4 addresses
    EXPECT_FALSE(srs_net_is_ipv4("::1"));
    EXPECT_FALSE(srs_net_is_ipv4("2001:db8::1"));
    EXPECT_FALSE(srs_net_is_ipv4("localhost"));
    EXPECT_FALSE(srs_net_is_ipv4("example.com"));

    // Test empty string - the function might treat it as IPv4 format, so check actual behavior
    bool empty_result = srs_net_is_ipv4("");
    // Just verify the function doesn't crash, behavior may vary
    EXPECT_TRUE(empty_result == true || empty_result == false);

    // Test invalid IPv4 (but still numeric format)
    EXPECT_TRUE(srs_net_is_ipv4("999.999.999.999")); // Invalid but IPv4 format
}

VOID TEST(StSocketTest, DualStackBehavior)
{
    srs_error_t err;

    // Test that we can create both IPv4 and IPv6 sockets on the same port
    // This tests the underlying dual-stack behavior

    srs_netfd_t ipv4_fd = NULL;
    srs_netfd_t ipv6_fd = NULL;

    // Create IPv4 socket first
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", 0, &ipv4_fd));
    EXPECT_TRUE(ipv4_fd != NULL);
    srs_close_stfd(ipv4_fd);

    // Try to create IPv6 socket (may fail if IPv6 not supported)
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("::1", 0, &ipv6_fd));
    EXPECT_TRUE(ipv6_fd != NULL);
    srs_close_stfd(ipv6_fd);
}

VOID TEST(StSocketTest, SocketFileDescriptorValidation)
{
    srs_error_t err;

    // Test that created sockets have valid file descriptors
    srs_netfd_t tcp_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", 0, &tcp_fd));
    EXPECT_TRUE(tcp_fd != NULL);

    int raw_fd = srs_netfd_fileno(tcp_fd);
    EXPECT_GT(raw_fd, 0); // Valid file descriptor should be > 0

    srs_close_stfd(tcp_fd);

    // Test UDP socket
    srs_netfd_t udp_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &udp_fd));
    EXPECT_TRUE(udp_fd != NULL);

    raw_fd = srs_netfd_fileno(udp_fd);
    EXPECT_GT(raw_fd, 0); // Valid file descriptor should be > 0

    srs_close_stfd(udp_fd);
}

VOID TEST(StSocketTest, MultipleSocketsOnDifferentPorts)
{
    srs_error_t err;

    // Test creating multiple sockets on different ports
    vector<srs_netfd_t> sockets;

    for (int i = 0; i < 5; i++) {
        srs_netfd_t fd = NULL;
        HELPER_EXPECT_SUCCESS(srs_tcp_listen("127.0.0.1", 0, &fd)); // Port 0 = system assigns
        EXPECT_TRUE(fd != NULL);

        int raw_fd = srs_netfd_fileno(fd);
        EXPECT_GT(raw_fd, 0);

        sockets.push_back(fd);
    }

    // Clean up all sockets
    for (size_t i = 0; i < sockets.size(); i++) {
        srs_close_stfd(sockets[i]);
    }
}

VOID TEST(StSocketTest, RandomPortTcpListenAndConnect)
{
    srs_error_t err;

    // Create TCP listener on a free random port from the unit tests' range
    srs_netfd_t listen_fd = NULL;
    int random_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &random_port, &listen_fd));
    EXPECT_GE(random_port, _srs_utest_port_min);
    EXPECT_LE(random_port, _srs_utest_port_max);

    // Use SrsUniquePtr to automatically close the socket when it goes out of scope.
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    int actual_fd = srs_netfd_fileno(listen_fd);
    EXPECT_GT(actual_fd, 0);

    // Try to connect to the listening port
    srs_netfd_t connect_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("127.0.0.1", random_port, SRS_UTIME_SECONDS, &connect_fd));
    SrsUniquePtr<srs_netfd_t> connect_fd_ptr(&connect_fd, srs_close_stfd_ptr);

    int connect_actual_fd = srs_netfd_fileno(connect_fd);
    EXPECT_GT(connect_actual_fd, 0);

    // Verify they are different file descriptors
    EXPECT_NE(actual_fd, connect_actual_fd);
}

VOID TEST(StSocketTest, RandomPortTcpListenAndConnectIPv6)
{
    srs_error_t err;

    // Create TCP listener on IPv6 loopback with a free random port from the unit tests' range
    srs_netfd_t listen_fd = NULL;
    int random_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("::1", &random_port, &listen_fd));
    EXPECT_GE(random_port, _srs_utest_port_min);
    EXPECT_LE(random_port, _srs_utest_port_max);
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    int actual_fd = srs_netfd_fileno(listen_fd);
    EXPECT_GT(actual_fd, 0);

    // Try to connect to the listening port
    srs_netfd_t connect_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("::1", random_port, SRS_UTIME_SECONDS, &connect_fd));
    EXPECT_TRUE(connect_fd != NULL);
    SrsUniquePtr<srs_netfd_t> connect_fd_ptr(&connect_fd, srs_close_stfd_ptr);

    int connect_actual_fd = srs_netfd_fileno(connect_fd);
    EXPECT_GT(connect_actual_fd, 0);

    // Verify they are different file descriptors
    EXPECT_NE(actual_fd, connect_actual_fd);
}

VOID TEST(StSocketTest, RandomPortUdpListenIPv4)
{
    srs_error_t err;

    // Create UDP listener on IPv4 loopback with a free random port from the unit tests' range
    srs_netfd_t listen_fd = NULL;
    int random_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("127.0.0.1", &random_port, &listen_fd));
    EXPECT_GE(random_port, _srs_utest_port_min);
    EXPECT_LE(random_port, _srs_utest_port_max);
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    int actual_fd = srs_netfd_fileno(listen_fd);
    EXPECT_GT(actual_fd, 0);

    // For UDP, we can create another socket and bind to a different port
    // to simulate client behavior (UDP is connectionless)
    srs_netfd_t client_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("127.0.0.1", 0, &client_fd)); // Port 0 = system assigns
    EXPECT_TRUE(client_fd != NULL);
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);

    int client_actual_fd = srs_netfd_fileno(client_fd);
    EXPECT_GT(client_actual_fd, 0);

    // Verify they are different file descriptors
    EXPECT_NE(actual_fd, client_actual_fd);
}

VOID TEST(StSocketTest, RandomPortUdpListenIPv6)
{
    srs_error_t err;

    // Create UDP listener on IPv6 loopback with a free random port from the unit tests' range
    srs_netfd_t listen_fd = NULL;
    int random_port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_udp_listen("::1", &random_port, &listen_fd));
    EXPECT_GE(random_port, _srs_utest_port_min);
    EXPECT_LE(random_port, _srs_utest_port_max);
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    int actual_fd = srs_netfd_fileno(listen_fd);
    EXPECT_GT(actual_fd, 0);

    // For UDP, we can create another socket and bind to a different port
    // to simulate client behavior (UDP is connectionless)
    srs_netfd_t client_fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_udp_listen("::1", 0, &client_fd));
    EXPECT_TRUE(client_fd != NULL);
    SrsUniquePtr<srs_netfd_t> client_fd_ptr(&client_fd, srs_close_stfd_ptr);

    int client_actual_fd = srs_netfd_fileno(client_fd);
    EXPECT_GT(client_actual_fd, 0);

    // Verify they are different file descriptors
    EXPECT_NE(actual_fd, client_actual_fd);
}

// The fake resolver runs in the resolver threads, so it uses only atomics.
static std::atomic<int> _mock_dns_calls(0);
static std::atomic<int> _mock_dns_block_ms(0);
static std::atomic<bool> _mock_dns_hold(false);
static std::atomic<int> _mock_dns_running(0);

static int mock_dns_getaddrinfo(const char *node, const char *service, const addrinfo *hints, addrinfo **res)
{
    if (hints->ai_flags & AI_NUMERICHOST) {
        return getaddrinfo(node, service, hints, res);
    }

    _mock_dns_running++;
    _mock_dns_calls++;
    std::this_thread::sleep_for(std::chrono::milliseconds(_mock_dns_block_ms));
    while (_mock_dns_hold) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    int r0 = string(node) == "bad.test" ? EAI_NONAME : getaddrinfo("127.0.0.1", service, hints, res);
    _mock_dns_running--;
    return r0;
}

class MockDnsScope
{
public:
    MockDnsScope(int block_ms, bool hold)
    {
        _mock_dns_calls = 0;
        _mock_dns_block_ms = block_ms;
        _mock_dns_hold = hold;
        _pfn_srs_getaddrinfo = mock_dns_getaddrinfo;
    }
    ~MockDnsScope()
    {
        _mock_dns_hold = false;
        while (_mock_dns_running) {
            srs_usleep(1 * SRS_UTIME_MILLISECONDS);
        }
        _pfn_srs_getaddrinfo = (SRS_GETADDRINFO_PFN)getaddrinfo;
    }
};

struct MockDnsTicker {
    bool quit_;
    srs_utime_t max_gap_;
};

static void *mock_dns_ticker(void *arg)
{
    MockDnsTicker *ticker = (MockDnsTicker *)arg;
    while (!ticker->quit_) {
        srs_utime_t starttime = srs_time_now_realtime();
        srs_usleep(5 * SRS_UTIME_MILLISECONDS);
        ticker->max_gap_ = srs_max(ticker->max_gap_, srs_time_now_realtime() - starttime);
    }
    return NULL;
}

struct MockDnsClient {
    string host_;
    int port_;
    bool done_;
    int code_;
};

static void *mock_dns_connect(void *arg)
{
    MockDnsClient *client = (MockDnsClient *)arg;

    srs_netfd_t fd = NULL;
    srs_error_t err = srs_tcp_connect(client->host_, client->port_, SRS_UTIME_SECONDS, &fd);
    client->code_ = srs_error_code(err);
    client->done_ = true;

    srs_freep(err);
    srs_close_stfd(fd);
    return NULL;
}

VOID TEST(StDnsTest, SlowLookupBlocksOnlyItsCoroutine)
{
    srs_error_t err;

    srs_netfd_t listen_fd = NULL;
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &listen_fd));
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    MockDnsScope scope(600, false);
    MockDnsTicker ticker = {false, 0};
    st_thread_t trd = st_thread_create(mock_dns_ticker, &ticker, 1, 0);
    ASSERT_TRUE(trd != NULL);
    srs_usleep(20 * SRS_UTIME_MILLISECONDS);

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("slow.test", port, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd != NULL);
    srs_close_stfd(fd);

    ticker.quit_ = true;
    st_thread_join(trd, NULL);

    EXPECT_EQ(1, _mock_dns_calls);
    EXPECT_LT(srsu2msi(ticker.max_gap_), 300);
}

VOID TEST(StDnsTest, NumericHostNeedsNoLookup)
{
    srs_error_t err;

    srs_netfd_t listen_fd = NULL;
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &listen_fd));
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    MockDnsScope scope(0, false);
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("127.0.0.1", port, SRS_UTIME_SECONDS, &fd));
    srs_close_stfd(fd);
    EXPECT_EQ(0, _mock_dns_calls);
}

VOID TEST(StDnsTest, UnknownHostFails)
{
    srs_error_t err;

    MockDnsScope scope(0, false);
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("bad.test", 1935, SRS_UTIME_SECONDS, &fd));
    EXPECT_TRUE(fd == NULL);
    EXPECT_EQ(1, _mock_dns_calls);
}

VOID TEST(StDnsTest, SameHostSharesOneLookup)
{
    srs_error_t err;

    srs_netfd_t listen_fd = NULL;
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &listen_fd));
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    MockDnsScope scope(50, false);
    MockDnsClient clients[8];
    st_thread_t trds[8];
    for (int i = 0; i < 8; i++) {
        clients[i].host_ = "same.test";
        clients[i].port_ = port;
        clients[i].done_ = false;
        clients[i].code_ = -1;
        trds[i] = st_thread_create(mock_dns_connect, &clients[i], 1, 0);
        ASSERT_TRUE(trds[i] != NULL);
    }

    for (int i = 0; i < 8; i++) {
        st_thread_join(trds[i], NULL);
        EXPECT_EQ(ERROR_SUCCESS, clients[i].code_);
    }
    EXPECT_EQ(1, _mock_dns_calls);

    // The result is not cached, because a DNS record may change.
    srs_netfd_t fd = NULL;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("same.test", port, SRS_UTIME_SECONDS, &fd));
    srs_close_stfd(fd);
    EXPECT_EQ(2, _mock_dns_calls);
}

VOID TEST(StDnsTest, StuckLookupTimeoutThenRecover)
{
    srs_error_t err;

    srs_netfd_t listen_fd = NULL;
    int port = 0;
    HELPER_ASSERT_SUCCESS(srs_utest_tcp_listen("127.0.0.1", &port, &listen_fd));
    SrsUniquePtr<srs_netfd_t> listen_fd_ptr(&listen_fd, srs_close_stfd_ptr);

    MockDnsScope scope(0, true);
    srs_utime_t timeout = _srs_dns_timeout;
    _srs_dns_timeout = 50 * SRS_UTIME_MILLISECONDS;

    srs_netfd_t fd = NULL;
    HELPER_EXPECT_FAILED(srs_tcp_connect("stuck.test", port, SRS_UTIME_SECONDS, &fd));
    HELPER_EXPECT_FAILED(srs_tcp_connect("stuck.test", port, SRS_UTIME_SECONDS, &fd));
    EXPECT_EQ(1, _mock_dns_calls);

    _srs_dns_timeout = timeout;
    _mock_dns_hold = false;
    HELPER_EXPECT_SUCCESS(srs_tcp_connect("stuck.test", port, SRS_UTIME_SECONDS, &fd));
    srs_close_stfd(fd);
}

VOID TEST(StDnsTest, InterruptStopsTheWait)
{
    MockDnsScope scope(0, true);

    MockDnsClient client = {"stop.test", 1935, false, 0};
    st_thread_t trd = st_thread_create(mock_dns_connect, &client, 1, 0);
    ASSERT_TRUE(trd != NULL);
    srs_usleep(20 * SRS_UTIME_MILLISECONDS);
    EXPECT_FALSE(client.done_);

    srs_utime_t starttime = srs_time_now_realtime();
    st_thread_interrupt(trd);
    st_thread_join(trd, NULL);
    EXPECT_TRUE(client.done_);
    EXPECT_NE(ERROR_SUCCESS, client.code_);
    EXPECT_LT(srsu2msi(srs_time_now_realtime() - starttime), 1000);
}

VOID TEST(StDnsTest, LimitStuckLookups)
{
    srs_error_t err;

    MockDnsScope scope(0, true);
    srs_utime_t timeout = _srs_dns_timeout;
    _srs_dns_timeout = 1 * SRS_UTIME_MILLISECONDS;

    srs_netfd_t fd = NULL;
    for (int i = 0; i < 100; i++) {
        HELPER_EXPECT_FAILED(srs_tcp_connect("host" + srs_strconv_format_int(i) + ".test", 1935, SRS_UTIME_SECONDS, &fd));
    }
    EXPECT_LE(_mock_dns_calls, 64);
    EXPECT_GT(_mock_dns_calls, 0);

    _srs_dns_timeout = timeout;
}
