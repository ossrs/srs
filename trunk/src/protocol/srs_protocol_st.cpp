//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_protocol_st.hpp>

#include <st.h>
#ifdef SRS_SANITIZER
#include <sys/resource.h>
#endif

#include <map>
using namespace std;

#include <srs_core_autofree.hpp>
#include <srs_core_deprecated.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_log.hpp>
#include <srs_kernel_utility.hpp>
#include <srs_protocol_utility.hpp>

// nginx also uses 512.
#define SERVER_LISTEN_BACKLOG 512

#ifdef __linux__
#include <sys/epoll.h>

bool srs_st_epoll_is_supported(void)
{
    struct epoll_event ev;

    ev.events = EPOLLIN;
    ev.data.ptr = NULL;
    /* Guaranteed to fail */
    epoll_ctl(-1, EPOLL_CTL_ADD, -1, &ev);

    return (errno != ENOSYS);
}
#endif

#ifdef SRS_SANITIZER
void srs_set_primordial_stack(void *stack_top)
{
    if (!stack_top) {
        return;
    }

    struct rlimit limit;
    if (getrlimit(RLIMIT_STACK, &limit) != 0) {
        return;
    }

    void *stack_bottom = (char *)stack_top - (uint64_t)limit.rlim_cur;
    st_set_primordial_stack(stack_top, stack_bottom);
}
#endif

srs_error_t srs_st_init()
{
#ifdef __linux__
    // Some old Linux kernels do not support epoll.
    if (!srs_st_epoll_is_supported()) {
        return srs_error_new(ERROR_ST_SET_EPOLL, "linux epoll disabled");
    }
#endif

    // ST_EVENTSYS_ALT is epoll on Linux and kqueue on BSD.
    if (st_set_eventsys(ST_EVENTSYS_ALT) == -1) {
        return srs_error_new(ERROR_ST_SET_EPOLL, "st enable st failed, current is %s", st_get_eventsys_name());
    }

    // The background cid may be set before ST init.
    SrsContextId cid = _srs_context->get_id();
    if (cid.empty()) {
        cid = _srs_context->generate_id();
    }

    int r0 = 0;
    if ((r0 = st_init()) != 0) {
        return srs_error_new(ERROR_ST_INITIALIZE, "st initialize failed, r0=%d", r0);
    }

    _srs_context->set_id(cid);
    srs_info("st_init success, use %s", st_get_eventsys_name());

    return srs_success;
}

void srs_st_destroy(void)
{
    st_destroy();
}

void srs_close_stfd(srs_netfd_t &stfd)
{
    if (stfd) {
        int r0 = st_netfd_close((st_netfd_t)stfd);
        if (r0) {
            // By _st_epoll_fd_close or _st_kq_fd_close
            if (errno == EBUSY)
                srs_assert(!r0);
            // By close
            if (errno == EBADF)
                srs_assert(!r0);
            if (errno == EINTR)
                srs_assert(!r0);
            if (errno == EIO)
                srs_assert(!r0);
            srs_assert(!r0);
        }
        stfd = NULL;
    }
}

void srs_close_stfd_ptr(srs_netfd_t *stfd)
{
    if (stfd && *stfd) {
        srs_close_stfd(*stfd);
    }
}

srs_error_t srs_fd_closeexec(int fd)
{
    if (srs_socket_cloexec(fd) == -1) {
        return srs_error_new(ERROR_SOCKET_SETCLOSEEXEC, "FD_CLOEXEC fd=%d", fd);
    }

    return srs_success;
}

srs_error_t srs_fd_reuseaddr(int fd)
{
    if (srs_socket_reuseaddr(fd) == -1) {
        return srs_error_new(ERROR_SOCKET_SETREUSEADDR, "SO_REUSEADDR fd=%d", fd);
    }

    return srs_success;
}

srs_error_t srs_fd_reuseport(int fd)
{
    if (srs_socket_reuseport(fd) == -1) {
        srs_warn("SO_REUSEPORT failed for fd=%d", fd);
    }

    return srs_success;
}

srs_error_t srs_fd_keepalive(int fd)
{
#ifdef SO_KEEPALIVE
    int v = 1;
    if (srs_setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &v, sizeof(int)) == -1) {
        return srs_error_new(ERROR_SOCKET_SETKEEPALIVE, "SO_KEEPALIVE fd=%d", fd);
    }
#endif

    return srs_success;
}

srs_thread_t srs_thread_self()
{
    return (srs_thread_t)st_thread_self();
}

void srs_thread_exit(void *retval)
{
    st_thread_exit(retval);
}

int srs_thread_join(srs_thread_t thread, void **retvalp)
{
    return st_thread_join((st_thread_t)thread, retvalp);
}

void srs_thread_interrupt(srs_thread_t thread)
{
    st_thread_interrupt((st_thread_t)thread);
}

void srs_thread_yield()
{
    st_thread_yield();
}

_ST_THREAD_CREATE_PFN _pfn_st_thread_create = (_ST_THREAD_CREATE_PFN)st_thread_create;

SRS_GETADDRINFO_PFN _pfn_srs_getaddrinfo = (SRS_GETADDRINFO_PFN)getaddrinfo;

// glibc gives up on a server that does not answer after 2 attempts of 5s.
srs_utime_t _srs_dns_timeout = 10 * SRS_UTIME_SECONDS;

// A lookup can't be cancelled, so this limits the threads left by a DNS server that does not answer.
#define SRS_DNS_MAX_LOOKUPS 64

// A lookup of a host in an OS thread, shared by the coroutines that connect to the host. The thread writes
// the result, then sets done_, and never uses the object after it.
struct SrsDnsLookup {
    string host_;
    SRS_GETADDRINFO_PFN pfn_;
    int waiters_;

    int r0_;
    sockaddr_storage addr_;
    int addrlen_;
    int done_;
};

// Never freed, because a lookup may still run when SRS quits.
static map<string, SrsDnsLookup *> *_srs_dns_lookups = new map<string, SrsDnsLookup *>();

static int srs_dns_getaddrinfo(SRS_GETADDRINFO_PFN pfn, const char *host, int flags, sockaddr_storage *addr, int *addrlen)
{
    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = flags;

    addrinfo *r = NULL;
    int r0 = pfn(host, NULL, &hints, &r);
    if (r0 != 0) {
        return r0;
    }

    memcpy(addr, r->ai_addr, r->ai_addrlen);
    *addrlen = (int)r->ai_addrlen;
    freeaddrinfo(r);
    return 0;
}

static void srs_dns_lookup_cycle(void *arg)
{
    SrsDnsLookup *lookup = (SrsDnsLookup *)arg;
    lookup->r0_ = srs_dns_getaddrinfo(lookup->pfn_, lookup->host_.c_str(), 0, &lookup->addr_, &lookup->addrlen_);
    srs_atomic_store(&lookup->done_, 1);
}

static void srs_dns_cleanup_lookups()
{
    map<string, SrsDnsLookup *>::iterator it;
    for (it = _srs_dns_lookups->begin(); it != _srs_dns_lookups->end();) {
        SrsDnsLookup *lookup = it->second;
        if (lookup->waiters_ > 0 || !srs_atomic_load(&lookup->done_)) {
            ++it;
            continue;
        }

        _srs_dns_lookups->erase(it++);
        srs_freep(lookup);
    }
}

static srs_error_t srs_dns_start_lookup(string host, SrsDnsLookup **plookup)
{
    map<string, SrsDnsLookup *>::iterator it = _srs_dns_lookups->find(host);
    if (it != _srs_dns_lookups->end()) {
        *plookup = it->second;
        return srs_success;
    }

    if (_srs_dns_lookups->size() >= SRS_DNS_MAX_LOOKUPS) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "too many lookups, max=%d", SRS_DNS_MAX_LOOKUPS);
    }

    SrsDnsLookup *lookup = new SrsDnsLookup();
    lookup->host_ = host;
    lookup->pfn_ = _pfn_srs_getaddrinfo;
    if (srs_os_thread_start(srs_dns_lookup_cycle, lookup) != 0) {
        srs_freep(lookup);
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "start lookup thread");
    }

    (*_srs_dns_lookups)[host] = lookup;
    *plookup = lookup;
    return srs_success;
}

// Resolve the host without blocking the other coroutines.
static srs_error_t srs_dns_resolve_host(string host, sockaddr_storage *addr, int *addrlen)
{
    srs_error_t err = srs_success;

    // An IP needs no lookup, so it needs no thread.
    if (srs_dns_getaddrinfo(_pfn_srs_getaddrinfo, host.c_str(), AI_NUMERICHOST, addr, addrlen) == 0) {
        return err;
    }

    srs_dns_cleanup_lookups(); // void

    SrsDnsLookup *lookup = NULL;
    if ((err = srs_dns_start_lookup(host, &lookup)) != srs_success) {
        return srs_error_wrap(err, "start lookup");
    }

    int r0 = 0;
    srs_utime_t interval = 1 * SRS_UTIME_MILLISECONDS;
    srs_utime_t deadline = srs_time_now_realtime() + _srs_dns_timeout;

    lookup->waiters_++;
    while (r0 == 0 && !srs_atomic_load(&lookup->done_) && srs_time_now_realtime() < deadline) {
        r0 = srs_usleep(interval);
        interval = srs_min(interval * 2, 20 * SRS_UTIME_MILLISECONDS);
    }
    lookup->waiters_--;

    if (r0 != 0) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "lookup interrupted");
    }

    if (!srs_atomic_load(&lookup->done_)) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "lookup timeout %dms", srsu2msi(_srs_dns_timeout));
    }

    if (lookup->r0_ != 0) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "get address info, r0=%d", lookup->r0_);
    }

    *addr = lookup->addr_;
    *addrlen = lookup->addrlen_;
    return err;
}

srs_error_t srs_tcp_connect(string server, int port, srs_utime_t tm, srs_netfd_t *pstfd)
{
    srs_error_t err = srs_success;

    st_utime_t timeout = ST_UTIME_NO_TIMEOUT;
    if (tm != SRS_UTIME_NO_TIMEOUT) {
        timeout = tm;
    }

    *pstfd = NULL;
    srs_netfd_t stfd = NULL;

    // The port comes from config or an origin's redirect, so refuse one that is not a TCP port.
    if (port < 0 || port > 65535) {
        return srs_error_new(ERROR_SYSTEM_PORT_INVALID, "invalid port=%d", port);
    }

    int addrlen = 0;
    sockaddr_storage addr;
    memset(&addr, 0, sizeof(addr));
    if ((err = srs_dns_resolve_host(server, &addr, &addrlen)) != srs_success) {
        return srs_error_wrap(err, "resolve %s", server.c_str());
    }

    if (addr.ss_family == AF_INET6) {
        ((sockaddr_in6 *)&addr)->sin6_port = htons((uint16_t)port);
    } else {
        ((sockaddr_in *)&addr)->sin_port = htons((uint16_t)port);
    }

    int sock = (int)socket(addr.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (sock == -1) {
        return srs_error_new(ERROR_SOCKET_CREATE, "create socket");
    }

    if (srs_socket_refuse_fast(sock, (sockaddr *)&addr) == -1) {
        srs_close_socket(sock);
        return srs_error_new(ERROR_SOCKET_CONNECT, "refuse fast for %s:%d", server.c_str(), port);
    }

    srs_assert(!stfd);
    stfd = st_netfd_open_socket(sock);
    if (stfd == NULL) {
        srs_close_socket(sock);
        return srs_error_new(ERROR_ST_OPEN_SOCKET, "open socket");
    }

    if (st_connect((st_netfd_t)stfd, (sockaddr *)&addr, addrlen, timeout) == -1) {
        srs_close_stfd(stfd);
        return srs_error_new(ERROR_ST_CONNECT, "connect to %s:%d", server.c_str(), port);
    }

    *pstfd = stfd;
    return err;
}

srs_error_t do_srs_tcp_listen(int fd, addrinfo *r, srs_netfd_t *pfd)
{
    srs_error_t err = srs_success;

    // @see https://github.com/ossrs/srs/issues/1044
    if ((err = srs_fd_keepalive(fd)) != srs_success) {
        return srs_error_wrap(err, "set keepalive");
    }

    if ((err = srs_fd_closeexec(fd)) != srs_success) {
        return srs_error_wrap(err, "set closeexec");
    }

    if ((err = srs_fd_reuseaddr(fd)) != srs_success) {
        return srs_error_wrap(err, "set reuseaddr");
    }

    if ((err = srs_fd_reuseport(fd)) != srs_success) {
        return srs_error_wrap(err, "set reuseport");
    }

    if (srs_bind(fd, r->ai_addr, (socklen_t)r->ai_addrlen) == -1) {
        return srs_error_new(ERROR_SOCKET_BIND, "bind");
    }

    if (::listen(fd, SERVER_LISTEN_BACKLOG) == -1) {
        return srs_error_new(ERROR_SOCKET_LISTEN, "listen");
    }

    if ((*pfd = srs_netfd_open_socket(fd)) == NULL) {
        return srs_error_new(ERROR_ST_OPEN_SOCKET, "st open");
    }

    return err;
}

srs_error_t srs_tcp_listen(std::string ip, int port, srs_netfd_t *pfd)
{
    srs_error_t err = srs_success;

    char sport[8];
    int r0 = snprintf(sport, sizeof(sport), "%d", port);
    srs_assert(r0 > 0 && r0 < (int)sizeof(sport));

    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;

    addrinfo *r_raw = NULL;
    if (getaddrinfo(ip.c_str(), sport, (const addrinfo *)&hints, &r_raw)) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "getaddrinfo hints=(%d,%d,%d)",
                             hints.ai_family, hints.ai_socktype, hints.ai_flags);
    }
    SrsUniquePtr<addrinfo> r(r_raw, freeaddrinfo);

    int fd = 0;
    if ((fd = (int)socket(r->ai_family, r->ai_socktype, r->ai_protocol)) == -1) {
        return srs_error_new(ERROR_SOCKET_CREATE, "socket domain=%d, type=%d, protocol=%d",
                             r->ai_family, r->ai_socktype, r->ai_protocol);
    }

    if ((err = do_srs_tcp_listen(fd, r.get(), pfd)) != srs_success) {
        srs_close_socket(fd);
        return srs_error_wrap(err, "fd=%d", fd);
    }

    return err;
}

srs_error_t do_srs_udp_listen(int fd, addrinfo *r, srs_netfd_t *pfd)
{
    srs_error_t err = srs_success;

    if ((err = srs_fd_closeexec(fd)) != srs_success) {
        return srs_error_wrap(err, "set closeexec");
    }

    if ((err = srs_fd_reuseaddr(fd)) != srs_success) {
        return srs_error_wrap(err, "set reuseaddr");
    }

    if ((err = srs_fd_reuseport(fd)) != srs_success) {
        return srs_error_wrap(err, "set reuseport");
    }

    if (srs_bind(fd, r->ai_addr, (socklen_t)r->ai_addrlen) == -1) {
        return srs_error_new(ERROR_SOCKET_BIND, "bind");
    }

    if (srs_socket_ignore_unreachable(fd) == -1) {
        return srs_error_new(ERROR_SOCKET_CREATE, "ignore port unreachable");
    }

    if ((*pfd = srs_netfd_open_socket(fd)) == NULL) {
        return srs_error_new(ERROR_ST_OPEN_SOCKET, "st open");
    }

    return err;
}

srs_error_t srs_udp_listen(std::string ip, int port, srs_netfd_t *pfd)
{
    srs_error_t err = srs_success;

    char sport[8];
    int r0 = snprintf(sport, sizeof(sport), "%d", port);
    srs_assert(r0 > 0 && r0 < (int)sizeof(sport));

    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST;

    addrinfo *r_raw = NULL;
    if (getaddrinfo(ip.c_str(), sport, (const addrinfo *)&hints, &r_raw)) {
        return srs_error_new(ERROR_SYSTEM_IP_INVALID, "getaddrinfo hints=(%d,%d,%d)",
                             hints.ai_family, hints.ai_socktype, hints.ai_flags);
    }
    SrsUniquePtr<addrinfo> r(r_raw, freeaddrinfo);

    int fd = 0;
    if ((fd = (int)socket(r->ai_family, r->ai_socktype, r->ai_protocol)) == -1) {
        return srs_error_new(ERROR_SOCKET_CREATE, "socket domain=%d, type=%d, protocol=%d",
                             r->ai_family, r->ai_socktype, r->ai_protocol);
    }

    if ((err = do_srs_udp_listen(fd, r.get(), pfd)) != srs_success) {
        srs_close_socket(fd);
        return srs_error_wrap(err, "fd=%d", fd);
    }

    return err;
}

srs_cond_t srs_cond_new()
{
    return (srs_cond_t)st_cond_new();
}

int srs_cond_destroy(srs_cond_t cond)
{
    if (!cond) {
        return 0;
    }

    int r0 = st_cond_destroy((st_cond_t)cond);
    srs_assert(r0 == 0);
    return r0;
}

int srs_cond_wait(srs_cond_t cond)
{
    return st_cond_wait((st_cond_t)cond);
}

int srs_cond_timedwait(srs_cond_t cond, srs_utime_t timeout)
{
    return st_cond_timedwait((st_cond_t)cond, (st_utime_t)timeout);
}

int srs_cond_signal(srs_cond_t cond)
{
    return st_cond_signal((st_cond_t)cond);
}

int srs_cond_broadcast(srs_cond_t cond)
{
    return st_cond_broadcast((st_cond_t)cond);
}

srs_mutex_t srs_mutex_new()
{
    return (srs_mutex_t)st_mutex_new();
}

int srs_mutex_destroy(srs_mutex_t mutex)
{
    if (!mutex) {
        return 0;
    }

    int r0 = st_mutex_destroy((st_mutex_t)mutex);
    srs_assert(r0 == 0);
    return r0;
}

int srs_mutex_lock(srs_mutex_t mutex)
{
    return st_mutex_lock((st_mutex_t)mutex);
}

int srs_mutex_unlock(srs_mutex_t mutex)
{
    return st_mutex_unlock((st_mutex_t)mutex);
}

SrsCond::SrsCond()
{
    cond_ = srs_cond_new();
}

SrsCond::~SrsCond()
{
    srs_cond_destroy(cond_);
}

int SrsCond::wait()
{
    return srs_cond_wait(cond_);
}

int SrsCond::timedwait(srs_utime_t timeout)
{
    return srs_cond_timedwait(cond_, timeout);
}

int SrsCond::signal()
{
    return srs_cond_signal(cond_);
}

int SrsCond::broadcast()
{
    return srs_cond_broadcast(cond_);
}

SrsMutex::SrsMutex()
{
    mutex_ = srs_mutex_new();
}

SrsMutex::~SrsMutex()
{
    srs_mutex_destroy(mutex_);
}

int SrsMutex::lock()
{
    return srs_mutex_lock(mutex_);
}

int SrsMutex::unlock()
{
    return srs_mutex_unlock(mutex_);
}

srs_mutex_t *SrsMutex::get()
{
    return &mutex_;
}

int srs_key_create(int *keyp, void (*destructor)(void *))
{
    return st_key_create(keyp, destructor);
}

int srs_thread_setspecific(int key, void *value)
{
    return st_thread_setspecific(key, value);
}

void *srs_thread_getspecific(int key)
{
    return st_thread_getspecific(key);
}

int srs_thread_setspecific2(srs_thread_t thread, int key, void *value)
{
    return st_thread_setspecific2((st_thread_t)thread, key, value);
}

int srs_netfd_fileno(srs_netfd_t stfd)
{
    return st_netfd_fileno((st_netfd_t)stfd);
}

int srs_usleep(srs_utime_t usecs)
{
    return st_usleep((st_utime_t)usecs);
}

srs_netfd_t srs_netfd_open_socket(int osfd)
{
    return (srs_netfd_t)st_netfd_open_socket(osfd);
}

srs_netfd_t srs_netfd_open(int osfd)
{
    return (srs_netfd_t)st_netfd_open(osfd);
}

int srs_recvfrom(srs_netfd_t stfd, void *buf, int len, struct sockaddr *from, int *fromlen, srs_utime_t timeout)
{
    return st_recvfrom((st_netfd_t)stfd, buf, len, from, fromlen, (st_utime_t)timeout);
}

int srs_sendto(srs_netfd_t stfd, void *buf, int len, const struct sockaddr *to, int tolen, srs_utime_t timeout)
{
    return st_sendto((st_netfd_t)stfd, buf, len, to, tolen, (st_utime_t)timeout);
}

int srs_recvmsg(srs_netfd_t stfd, struct msghdr *msg, int flags, srs_utime_t timeout)
{
    return st_recvmsg((st_netfd_t)stfd, msg, flags, (st_utime_t)timeout);
}

int srs_sendmsg(srs_netfd_t stfd, const struct msghdr *msg, int flags, srs_utime_t timeout)
{
    return st_sendmsg((st_netfd_t)stfd, msg, flags, (st_utime_t)timeout);
}

srs_netfd_t srs_accept(srs_netfd_t stfd, struct sockaddr *addr, int *addrlen, srs_utime_t timeout)
{
    return (srs_netfd_t)st_accept((st_netfd_t)stfd, addr, addrlen, (st_utime_t)timeout);
}

ssize_t srs_read(srs_netfd_t stfd, void *buf, size_t nbyte, srs_utime_t timeout)
{
    return st_read((st_netfd_t)stfd, buf, nbyte, (st_utime_t)timeout);
}

bool srs_is_never_timeout(srs_utime_t tm)
{
    return tm == SRS_UTIME_NO_TIMEOUT;
}

SrsStSocket::SrsStSocket()
{
    init(NULL);
}

SrsStSocket::SrsStSocket(srs_netfd_t fd)
{
    init(fd);
}

SrsStSocket::~SrsStSocket()
{
}

void SrsStSocket::init(srs_netfd_t fd)
{
    stfd_ = fd;
    stm_ = rtm_ = SRS_UTIME_NO_TIMEOUT;
    rbytes_ = sbytes_ = 0;
}

void SrsStSocket::set_recv_timeout(srs_utime_t tm)
{
    rtm_ = tm;
}

srs_utime_t SrsStSocket::get_recv_timeout()
{
    return rtm_;
}

void SrsStSocket::set_send_timeout(srs_utime_t tm)
{
    stm_ = tm;
}

srs_utime_t SrsStSocket::get_send_timeout()
{
    return stm_;
}

int64_t SrsStSocket::get_recv_bytes()
{
    return rbytes_;
}

int64_t SrsStSocket::get_send_bytes()
{
    return sbytes_;
}

srs_error_t SrsStSocket::read(void *buf, size_t size, ssize_t *nread)
{
    srs_error_t err = srs_success;

    srs_assert(stfd_);

    ssize_t nb_read;
    if (rtm_ == SRS_UTIME_NO_TIMEOUT) {
        nb_read = st_read((st_netfd_t)stfd_, buf, size, ST_UTIME_NO_TIMEOUT);
    } else {
        nb_read = st_read((st_netfd_t)stfd_, buf, size, rtm_);
    }

    if (nread) {
        *nread = nb_read;
    }

    // st_read returns 0 when the connection is closed, and -1 with errno on error.
    if (nb_read <= 0) {
        if (nb_read < 0 && errno == ETIME) {
            return srs_error_new(ERROR_SOCKET_TIMEOUT, "timeout %d ms", srsu2msi(rtm_));
        }

        if (nb_read == 0) {
            errno = ECONNRESET;
        }

        return srs_error_new(ERROR_SOCKET_READ, "read");
    }

    rbytes_ += nb_read;

    return err;
}

srs_error_t SrsStSocket::read_fully(void *buf, size_t size, ssize_t *nread)
{
    srs_error_t err = srs_success;

    srs_assert(stfd_);

    ssize_t nb_read;
    if (rtm_ == SRS_UTIME_NO_TIMEOUT) {
        nb_read = st_read_fully((st_netfd_t)stfd_, buf, size, ST_UTIME_NO_TIMEOUT);
    } else {
        nb_read = st_read_fully((st_netfd_t)stfd_, buf, size, rtm_);
    }

    if (nread) {
        *nread = nb_read;
    }

    // st_read_fully returns less than size when the connection is closed, and -1 with errno on error.
    if (nb_read != (ssize_t)size) {
        if (nb_read < 0 && errno == ETIME) {
            return srs_error_new(ERROR_SOCKET_TIMEOUT, "timeout %d ms", srsu2msi(rtm_));
        }

        if (nb_read >= 0) {
            errno = ECONNRESET;
        }

        return srs_error_new(ERROR_SOCKET_READ_FULLY, "read fully, size=%d, nn=%d", size, nb_read);
    }

    rbytes_ += nb_read;

    return err;
}

srs_error_t SrsStSocket::write(void *buf, size_t size, ssize_t *nwrite)
{
    srs_error_t err = srs_success;

    srs_assert(stfd_);

    ssize_t nb_write;
    if (stm_ == SRS_UTIME_NO_TIMEOUT) {
        nb_write = st_write((st_netfd_t)stfd_, buf, size, ST_UTIME_NO_TIMEOUT);
    } else {
        nb_write = st_write((st_netfd_t)stfd_, buf, size, stm_);
    }

    if (nwrite) {
        *nwrite = nb_write;
    }

    // st_write returns size on success, and -1 with errno on error.
    if (nb_write <= 0) {
        if (nb_write < 0 && errno == ETIME) {
            return srs_error_new(ERROR_SOCKET_TIMEOUT, "write timeout %d ms", srsu2msi(stm_));
        }

        return srs_error_new(ERROR_SOCKET_WRITE, "write");
    }

    sbytes_ += nb_write;

    return err;
}

srs_error_t SrsStSocket::writev(const iovec *iov, int iov_size, ssize_t *nwrite)
{
    srs_error_t err = srs_success;

    srs_assert(stfd_);

    ssize_t nb_write;
    if (stm_ == SRS_UTIME_NO_TIMEOUT) {
        nb_write = st_writev((st_netfd_t)stfd_, iov, iov_size, ST_UTIME_NO_TIMEOUT);
    } else {
        nb_write = st_writev((st_netfd_t)stfd_, iov, iov_size, stm_);
    }

    if (nwrite) {
        *nwrite = nb_write;
    }

    // st_writev returns the total size on success, and -1 with errno on error.
    if (nb_write <= 0) {
        if (nb_write < 0 && errno == ETIME) {
            return srs_error_new(ERROR_SOCKET_TIMEOUT, "writev timeout %d ms", srsu2msi(stm_));
        }

        return srs_error_new(ERROR_SOCKET_WRITE, "writev");
    }

    sbytes_ += nb_write;

    return err;
}

SrsTcpClient::SrsTcpClient(string h, int p, srs_utime_t tm)
{
    stfd_ = NULL;
    io_ = new SrsStSocket();

    host_ = h;
    port_ = p;
    timeout_ = tm;
}

SrsTcpClient::~SrsTcpClient()
{
    srs_freep(io_);
    srs_close_stfd(stfd_);
}

srs_error_t SrsTcpClient::connect()
{
    srs_error_t err = srs_success;

    srs_netfd_t stfd = NULL;
    if ((err = srs_tcp_connect(host_, port_, timeout_, &stfd)) != srs_success) {
        return srs_error_wrap(err, "tcp: connect %s:%d to=%dms", host_.c_str(), port_, srsu2msi(timeout_));
    }

    // TODO: FIXME: Set the timeouts of the old io_ on the new object.
    srs_freep(io_);
    io_ = new SrsStSocket(stfd);

    srs_close_stfd(stfd_);
    stfd_ = stfd;

    return err;
}

void SrsTcpClient::set_recv_timeout(srs_utime_t tm)
{
    io_->set_recv_timeout(tm);
}

srs_utime_t SrsTcpClient::get_recv_timeout()
{
    return io_->get_recv_timeout();
}

void SrsTcpClient::set_send_timeout(srs_utime_t tm)
{
    io_->set_send_timeout(tm);
}

srs_utime_t SrsTcpClient::get_send_timeout()
{
    return io_->get_send_timeout();
}

int64_t SrsTcpClient::get_recv_bytes()
{
    return io_->get_recv_bytes();
}

int64_t SrsTcpClient::get_send_bytes()
{
    return io_->get_send_bytes();
}

srs_error_t SrsTcpClient::read(void *buf, size_t size, ssize_t *nread)
{
    return io_->read(buf, size, nread);
}

srs_error_t SrsTcpClient::read_fully(void *buf, size_t size, ssize_t *nread)
{
    return io_->read_fully(buf, size, nread);
}

srs_error_t SrsTcpClient::write(void *buf, size_t size, ssize_t *nwrite)
{
    return io_->write(buf, size, nwrite);
}

srs_error_t SrsTcpClient::writev(const iovec *iov, int iov_size, ssize_t *nwrite)
{
    return io_->writev(iov, iov_size, nwrite);
}
