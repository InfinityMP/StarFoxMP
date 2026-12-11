// The game's sockets and its network state, on the host.
//
// SpaceAnimalsRecomp has no network: its bsd service keeps sockets inside the game and its nifm says "not connected".
// So the mod answers the SDK's socket functions itself (nn::socket, the nnsocket* C forms and the C library's names:
// main and subsdk0 reach all of them through the PLT) with the host's sockets, and nn::nifm with "connected, at the
// host's IPv4 address". Nothing here calls the runtime's version of a socket function: a descriptor the game holds is
// always one of this table's.
//
// What the game expects (its update 2.0.0's SDK):
//   - descriptors are small ints. The mod's are FD_BASE.., above what the C library gives files, so read / write /
//     close / fcntl on a file still go to the SDK;
//   - errno is numbered as Linux does (EAGAIN 11, EINPROGRESS 115...), read through __errno_location and
//     nn::socket::GetLastError;
//   - families and sockaddr are FreeBSD's: a length byte, then the family byte; AF_INET 2, AF_INET6 28. IPv6 sockets
//     are refused (EAFNOSUPPORT) so gRPC falls back to IPv4, the only family carried;
//   - socket levels and options are FreeBSD's (SOL_SOCKET 0xffff, SO_REUSEADDR 4...), Linux's are accepted too;
//     O_NONBLOCK is 0x800 (4 accepted), MSG_PEEK 2, MSG_WAITALL 0x40, MSG_DONTWAIT 0x80;
//   - pollfd is {int fd; short events, revents} with POLLIN 1, POLLOUT 4, POLLERR 8, POLLHUP 0x10, POLLNVAL 0x20;
//   - addrinfo is FreeBSD's (flags 0, family 4, socktype 8, protocol 0xc, addrlen 0x10, canonname 0x18, addr 0x20,
//     next 0x28); a result list is one block of the game's heap (its malloc), freed by freeaddrinfo;
//   - msghdr is name 0, namelen 8, iov 0x10, iovlen 0x18, control 0x20, controllen 0x28, flags 0x2c.
// Names: the console maker's NPLN names resolve to the lobby (online mode), its other names to nothing (hostmap.c).
// An eventfd (gRPC's and the engine's wake-up) is a UDP socket connected to itself, so it polls with the others.
#include "sfmp.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET HSock;
typedef WSAPOLLFD HPoll;
typedef int HLen;
#define H_NONE INVALID_SOCKET
#define H_POLLIN POLLRDNORM
#define H_POLLOUT POLLWRNORM
static int h_err(void) { return WSAGetLastError(); }
static void h_close(HSock s) { closesocket(s); }
static int h_poll_now(HPoll *p, size_t n, int ms) { return WSAPoll(p, (ULONG)n, ms); }
static void h_sleep_now(int ms) { Sleep((DWORD)ms); }
static void h_nonblock(HSock s, int on) { u_long v = on ? 1 : 0; ioctlsocket(s, FIONBIO, &v); }
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#define H_NOSIGNAL 0
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
typedef int HSock;
typedef struct pollfd HPoll;
typedef socklen_t HLen;
#define H_NONE (-1)
#define H_POLLIN POLLIN
#define H_POLLOUT POLLOUT
static int h_err(void) { return errno; }
static void h_close(HSock s) { close(s); }
static int h_poll_now(HPoll *p, size_t n, int ms) { return poll(p, (nfds_t)n, ms); }
static void h_sleep_now(int ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }
static void h_nonblock(HSock s, int on) {
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
}
#define H_NOSIGNAL MSG_NOSIGNAL
#endif
// The calls that block the calling thread until the network or a timeout says otherwise: marked as waiting for the
// frame-hitch report (prof.c), which then tells a function that waited from one that worked.
static int h_poll(HPoll *p, size_t n, int ms) {
    if (!ms) return h_poll_now(p, n, 0);
    uint64_t w = prof_wait_begin();
    int r = h_poll_now(p, n, ms);
    prof_wait_end(w);
    return r;
}
static void h_sleep(int ms) {
    uint64_t w = prof_wait_begin();
    h_sleep_now(ms);
    prof_wait_end(w);
}

// ---- the game's numbers ---------------------------------------------------------------------------------------------
enum {
    G_EINTR = 4, G_EBADF = 9, G_EAGAIN = 11, G_ENOMEM = 12, G_EFAULT = 14, G_EINVAL = 22, G_EMFILE = 24, G_EPIPE = 32,
    G_EMSGSIZE = 90, G_EPROTONOSUPPORT = 93, G_EOPNOTSUPP = 95, G_EAFNOSUPPORT = 97, G_EADDRINUSE = 98,
    G_EADDRNOTAVAIL = 99, G_ENETDOWN = 100, G_ENETUNREACH = 101, G_ECONNABORTED = 103, G_ECONNRESET = 104,
    G_ENOBUFS = 105, G_EISCONN = 106, G_ENOTCONN = 107, G_ESHUTDOWN = 108, G_ETIMEDOUT = 110, G_ECONNREFUSED = 111,
    G_EHOSTUNREACH = 113, G_EALREADY = 114, G_EINPROGRESS = 115,
};
enum { G_AF_INET = 2, G_AF_INET6 = 28, G_O_NONBLOCK = 0x800, G_O_NONBLOCK_BSD = 4 };
enum { G_MSG_PEEK = 2, G_MSG_WAITALL = 0x40, G_MSG_DONTWAIT = 0x80 };
enum { G_POLLIN = 1, G_POLLOUT = 4, G_POLLERR = 8, G_POLLHUP = 0x10, G_POLLNVAL = 0x20, G_POLLRDNORM = 0x40, G_POLLWRNORM = 0x100 };
enum { G_EAI_AGAIN = 2, G_EAI_FAIL = 4, G_EAI_FAMILY = 5, G_EAI_MEMORY = 6, G_EAI_NONAME = 8, G_EAI_SERVICE = 9, G_EAI_SOCKTYPE = 10 };

static int game_errno(int e) {
#ifdef _WIN32
    switch (e) {
    case WSAEWOULDBLOCK: return G_EAGAIN;
    case WSAEINPROGRESS: return G_EINPROGRESS;
    case WSAEALREADY: return G_EALREADY;
    case WSAEMSGSIZE: return G_EMSGSIZE;
    case WSAEADDRINUSE: return G_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return G_EADDRNOTAVAIL;
    case WSAENETDOWN: return G_ENETDOWN;
    case WSAENETUNREACH: return G_ENETUNREACH;
    case WSAECONNABORTED: return G_ECONNABORTED;
    case WSAECONNRESET: return G_ECONNRESET;
    case WSAENOBUFS: return G_ENOBUFS;
    case WSAEISCONN: return G_EISCONN;
    case WSAENOTCONN: return G_ENOTCONN;
    case WSAESHUTDOWN: return G_ESHUTDOWN;
    case WSAETIMEDOUT: return G_ETIMEDOUT;
    case WSAECONNREFUSED: return G_ECONNREFUSED;
    case WSAEHOSTUNREACH: return G_EHOSTUNREACH;
    case WSAEINTR: return G_EINTR;
    case WSAEMFILE: return G_EMFILE;
    case WSAEAFNOSUPPORT: return G_EAFNOSUPPORT;
    case WSAEPROTONOSUPPORT: return G_EPROTONOSUPPORT;
    case WSAEOPNOTSUPP: return G_EOPNOTSUPP;
    case WSAEFAULT: return G_EFAULT;
    case WSAENOTSOCK: case WSAEBADF: return G_EBADF;
    default: return G_EINVAL;
    }
#else
    switch (e) {
    case EAGAIN: return G_EAGAIN;
    case EINPROGRESS: return G_EINPROGRESS;
    case EALREADY: return G_EALREADY;
    case EMSGSIZE: return G_EMSGSIZE;
    case EADDRINUSE: return G_EADDRINUSE;
    case EADDRNOTAVAIL: return G_EADDRNOTAVAIL;
    case ENETDOWN: return G_ENETDOWN;
    case ENETUNREACH: return G_ENETUNREACH;
    case ECONNABORTED: return G_ECONNABORTED;
    case ECONNRESET: return G_ECONNRESET;
    case ENOBUFS: return G_ENOBUFS;
    case EISCONN: return G_EISCONN;
    case ENOTCONN: return G_ENOTCONN;
    case ESHUTDOWN: return G_ESHUTDOWN;
    case ETIMEDOUT: return G_ETIMEDOUT;
    case ECONNREFUSED: return G_ECONNREFUSED;
    case EHOSTUNREACH: return G_EHOSTUNREACH;
    case EPIPE: return G_EPIPE;
    case EINTR: return G_EINTR;
    case EMFILE: return G_EMFILE;
    case EAFNOSUPPORT: return G_EAFNOSUPPORT;
    case EPROTONOSUPPORT: return G_EPROTONOSUPPORT;
    case EOPNOTSUPP: return G_EOPNOTSUPP;
    case EFAULT: return G_EFAULT;
    case EBADF: case ENOTSOCK: return G_EBADF;
    default: return G_EINVAL;
    }
#endif
}

// The error of a failed call: for nn::socket::GetLastError, and in the C library's errno (the game's gRPC reads that).
static _Thread_local int t_errno;
static uint64_t g_errno_loc_fn, g_malloc_fn, g_free_fn;
static atomic_int g_resolved;
static void resolve(void) {
    if (atomic_exchange(&g_resolved, 1)) return;
    g_errno_loc_fn = sfmp_sym("__errno_location");
    g_malloc_fn = sfmp_sym("malloc");
    g_free_fn = sfmp_sym("free");
}
static void set_errno(SarCpu *c, int e) {
    t_errno = e;
    resolve();
    uint64_t loc = g_errno_loc_fn ? g_api->call(c, g_errno_loc_fn, 0) : 0;
    if (loc) *(int *)sar_guest_ptr(loc) = e;
}
static void fail(SarCpu *c, int e) { set_errno(c, e); ret_x(c, (uint64_t)(int64_t)-1); }
static void fail_host(SarCpu *c) { fail(c, game_errno(h_err())); }

// ---- descriptors ----------------------------------------------------------------------------------------------------
enum { FD_BASE = 256, FD_SLOTS = 256, OPT_SLOTS = 8, LO_SLOTS = 4 };
enum { K_FREE = 0, K_SOCK, K_EVENT };
typedef struct {
    int kind;
    HSock s;
    int type;            // 1 stream, 2 datagram
    int nonblock;        // O_NONBLOCK as the game set it (the host socket follows)
    int fl;              // the other F_SETFL flags, given back by F_GETFL
    uint64_t counter;    // K_EVENT: the eventfd's count; its socket holds one datagram while it is not 0
    int semaphore;
    struct { int level, opt, val, used; } opts[OPT_SLOTS];   // int options as the game set them, for the read-back
    uint32_t local;      // a datagram socket bound to one of the host's own addresses (not the loopback): that address
    struct { uint32_t ip; uint16_t port; } lo[LO_SLOTS];   // loopback addresses it sent to (see udp_out), network order
} Fd;
static Fd g_fds[FD_SLOTS];
static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static void lock(void) { while (atomic_flag_test_and_set(&g_lock)) {} }
static void unlock(void) { atomic_flag_clear(&g_lock); }

static int fd_mine(int fd) {
    if (fd < FD_BASE || fd >= FD_BASE + FD_SLOTS) return 0;
    lock();
    int k = g_fds[fd - FD_BASE].kind;
    unlock();
    return k != K_FREE;
}
// a copy of the descriptor's entry: 0 when the game holds no such descriptor
static int fd_get(int fd, Fd *out) {
    if (fd < FD_BASE || fd >= FD_BASE + FD_SLOTS) return 0;
    lock();
    *out = g_fds[fd - FD_BASE];
    unlock();
    return out->kind != K_FREE;
}
static int fd_new(int kind, HSock s, int type, int nonblock) {
    lock();
    for (int i = 0; i < FD_SLOTS; i++)
        if (g_fds[i].kind == K_FREE) {
            memset(&g_fds[i], 0, sizeof g_fds[i]);
            g_fds[i].kind = kind;
            g_fds[i].s = s;
            g_fds[i].type = type;
            g_fds[i].nonblock = nonblock;
            unlock();
            return FD_BASE + i;
        }
    unlock();
    return -1;
}

// ---- addresses ------------------------------------------------------------------------------------------------------
// the game's sockaddr_in -> the host's; 0 when it is not an IPv4 address
static int sa_host(const uint8_t *g, uint64_t len, struct sockaddr_in *h) {
    if (!g || len < 8 || !(g[1] == G_AF_INET || (g[0] == G_AF_INET && g[1] == 0))) return 0;
    memset(h, 0, sizeof *h);
    h->sin_family = AF_INET;
    memcpy(&h->sin_port, g + 2, 2);
    memcpy(&h->sin_addr, g + 4, 4);
    return 1;
}
// the host's -> the game's, into out with *len bytes of room (both may be NULL)
static void sa_game(const struct sockaddr_in *h, uint8_t *out, uint32_t *len) {
    uint8_t g[16] = {16, G_AF_INET};
    memcpy(g + 2, &h->sin_port, 2);
    memcpy(g + 4, &h->sin_addr, 4);
    if (out && len) memcpy(out, g, *len < 16 ? *len : 16);
    if (len) *len = 16;
}
static void sa_text(char *out, size_t cap, const struct sockaddr_in *h) {
    const uint8_t *a = (const uint8_t *)&h->sin_addr;
    snprintf(out, cap, "%u.%u.%u.%u:%u", a[0], a[1], a[2], a[3], (unsigned)ntohs(h->sin_port));
}

// ---- sockets --------------------------------------------------------------------------------------------------------
// Socket(family, type, protocol)
static void ov_socket(SarCpu *c) {
    int family = (int)arg_x(c, 0), type = (int)arg_x(c, 1), proto = (int)arg_x(c, 2);
    if (family != G_AF_INET) {
        static atomic_int said;
        if (family == G_AF_INET6 && !atomic_exchange(&said, 1))
            sfmp_log("net: IPv6 sockets refused (the mod's network is IPv4): gRPC uses IPv4");
        fail(c, G_EAFNOSUPPORT);
        return;
    }
    int kind = type & 0xf, nonblock = (type & (0x20000000 | G_O_NONBLOCK)) != 0;
    if (kind != 1 && kind != 2) { fail(c, G_EPROTONOSUPPORT); return; }
    HSock s = socket(AF_INET, kind == 2 ? SOCK_DGRAM : SOCK_STREAM, kind == 2 ? IPPROTO_UDP : IPPROTO_TCP);
    if (s == H_NONE) { fail_host(c); return; }
#ifdef _WIN32
    if (kind == 2) {   // no WSAECONNRESET on a UDP socket after an ICMP "port unreachable" (ICE probes dead candidates)
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);
    }
#endif
    if (nonblock) h_nonblock(s, 1);
    int fd = fd_new(K_SOCK, s, kind, nonblock);
    if (fd < 0) { h_close(s); fail(c, G_EMFILE); return; }
    sfmp_trace("net: socket(%s%s) -> fd %d (protocol %d)", kind == 2 ? "udp" : "tcp", nonblock ? ", nonblocking" : "", fd, proto);
    ret_x(c, (uint64_t)fd);
}
static void close_fd(SarCpu *c, int fd) {
    HSock s = H_NONE;
    lock();
    Fd *f = &g_fds[fd - FD_BASE];
    if (f->kind != K_FREE) { s = f->s; f->kind = K_FREE; }
    unlock();
    if (s == H_NONE) { fail(c, G_EBADF); return; }
    h_close(s);
    sfmp_trace("net: close fd %d", fd);
    ret_x(c, 0);
}
static void ov_close(SarCpu *c) {
    int fd = (int)arg_x(c, 0);
    if (fd < FD_BASE || fd >= FD_BASE + FD_SLOTS) { fail(c, G_EBADF); return; }
    close_fd(c, fd);
}
// A TCP socket bound or connected to "any address" (0.0.0.0) is the game talking to itself (the engine's and gRPC's
// socket pairs; peers talk over UDP): it stays on the loopback, so the game never listens on the network for it (and
// Winsock cannot connect to 0.0.0.0).
static void local_tcp(const Fd *f, struct sockaddr_in *a) {
    if (f->type == 1 && a->sin_addr.s_addr == 0) a->sin_addr.s_addr = htonl(0x7f000001);
}
// Bind / Connect(fd, sockaddr, len)
static void ov_bind(SarCpu *c) {
    Fd f;
    struct sockaddr_in a;
    if (!fd_get((int)arg_x(c, 0), &f)) { fail(c, G_EBADF); return; }
    if (!sa_host(arg_p(c, 1), arg_x(c, 2), &a)) { fail(c, G_EAFNOSUPPORT); return; }
    local_tcp(&f, &a);
    char text[32];
    sa_text(text, sizeof text, &a);
    if (bind(f.s, (const struct sockaddr *)&a, sizeof a) != 0) {
        int e = game_errno(h_err());
        sfmp_trace("net: bind fd %d (%s) to %s -> errno %d", (int)arg_x(c, 0), f.type == 2 ? "udp" : "tcp", text, e);
        fail(c, e);
        return;
    }
    if (f.type == 2 && f.kind == K_SOCK && a.sin_addr.s_addr && *(const uint8_t *)&a.sin_addr != 127) {
        lock();
        g_fds[(int)arg_x(c, 0) - FD_BASE].local = a.sin_addr.s_addr;
        unlock();
    }
    if (f.type == 2 || g_cfg.verbose) {
        struct sockaddr_in got;
        HLen glen = sizeof got;
        memset(&got, 0, sizeof got);
        getsockname(f.s, (struct sockaddr *)&got, &glen);
        sfmp_trace("net: bind fd %d (%s) to %s -> port %u", (int)arg_x(c, 0), f.type == 2 ? "udp" : "tcp", text,
                   (unsigned)ntohs(got.sin_port));
    }
    ret_x(c, 0);
}
static void ov_connect(SarCpu *c) {
    Fd f;
    struct sockaddr_in a;
    int fd = (int)arg_x(c, 0);
    char text[32];
    if (!fd_get(fd, &f)) { fail(c, G_EBADF); return; }
    if (!sa_host(arg_p(c, 1), arg_x(c, 2), &a)) { fail(c, G_EAFNOSUPPORT); return; }
    local_tcp(&f, &a);
    sa_text(text, sizeof text, &a);
    uint64_t w = f.nonblock ? 0 : prof_wait_begin();   // a blocking connect waits for the peer
    int failed = connect(f.s, (const struct sockaddr *)&a, sizeof a) != 0;
    int he = failed ? h_err() : 0;
    if (!f.nonblock) prof_wait_end(w);
    if (failed) {
        int e = game_errno(he);
#ifdef _WIN32
        if (e == G_EAGAIN) e = G_EINPROGRESS;   // Winsock's WSAEWOULDBLOCK for a non-blocking connect
#endif
        sfmp_trace("net: connect fd %d to %s -> errno %d%s", fd, text, e, e == G_EINPROGRESS ? " (in progress)" : "");
        fail(c, e);
        return;
    }
    sfmp_trace("net: connect fd %d to %s", fd, text);
    ret_x(c, 0);
}
static void ov_listen(SarCpu *c) {
    Fd f;
    if (!fd_get((int)arg_x(c, 0), &f)) { fail(c, G_EBADF); return; }
    if (listen(f.s, (int)arg_x(c, 1)) != 0) { fail_host(c); return; }
    ret_x(c, 0);
}
// Accept(fd, sockaddr *out, socklen_t *len)
static void ov_accept(SarCpu *c) {
    Fd f;
    uint8_t *out = arg_p(c, 1);
    uint32_t *len = arg_p(c, 2);
    if (!fd_get((int)arg_x(c, 0), &f)) { fail(c, G_EBADF); return; }
    struct sockaddr_in a;
    HLen alen = sizeof a;
    memset(&a, 0, sizeof a);
    uint64_t w = f.nonblock ? 0 : prof_wait_begin();   // a blocking accept waits for a peer
    HSock s = accept(f.s, (struct sockaddr *)&a, &alen);
    int he = s == H_NONE ? h_err() : 0;
    if (!f.nonblock) prof_wait_end(w);
    if (s == H_NONE) { fail(c, game_errno(he)); return; }
    h_nonblock(s, 0);   // Winsock hands the listener's mode on; the game's rule is Linux's (blocking until it says)
    int fd = fd_new(K_SOCK, s, 1, 0);
    if (fd < 0) { h_close(s); fail(c, G_EMFILE); return; }
    sa_game(&a, out, len);
    ret_x(c, (uint64_t)fd);
}
static void name_common(SarCpu *c, int peer) {
    Fd f;
    uint8_t *out = arg_p(c, 1);
    uint32_t *len = arg_p(c, 2);
    if (!fd_get((int)arg_x(c, 0), &f)) { fail(c, G_EBADF); return; }
    struct sockaddr_in a;
    HLen alen = sizeof a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    int r = peer ? getpeername(f.s, (struct sockaddr *)&a, &alen) : getsockname(f.s, (struct sockaddr *)&a, &alen);
    if (r != 0) {
#ifdef _WIN32
        if (!peer && h_err() == WSAEINVAL) { sa_game(&a, out, len); ret_x(c, 0); return; }   // not bound yet: 0.0.0.0:0
#endif
        fail_host(c);
        return;
    }
    sa_game(&a, out, len);
    ret_x(c, 0);
}
static void ov_getsockname(SarCpu *c) { name_common(c, 0); }
static void ov_getpeername(SarCpu *c) { name_common(c, 1); }
static void ov_shutdown(SarCpu *c) {
    Fd f;
    if (!fd_get((int)arg_x(c, 0), &f)) { fail(c, G_EBADF); return; }
    if (shutdown(f.s, (int)arg_x(c, 1)) != 0) { fail_host(c); return; }
    ret_x(c, 0);
}

// ---- eventfd --------------------------------------------------------------------------------------------------------
static void ov_eventfd(SarCpu *c) {   // EventFd(initial, flags)
    uint64_t initial = arg_x(c, 0);
    int flags = (int)arg_x(c, 1);
    HSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a;
    HLen alen = sizeof a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    if (s == H_NONE || bind(s, (const struct sockaddr *)&a, sizeof a) != 0 ||
        getsockname(s, (struct sockaddr *)&a, &alen) != 0 || connect(s, (const struct sockaddr *)&a, sizeof a) != 0) {
        int e = game_errno(h_err());
        if (s != H_NONE) h_close(s);
        fail(c, e);
        return;
    }
    h_nonblock(s, 1);
    int fd = fd_new(K_EVENT, s, 2, (flags & (G_O_NONBLOCK | G_O_NONBLOCK_BSD)) != 0);
    if (fd < 0) { h_close(s); fail(c, G_EMFILE); return; }
    lock();
    g_fds[fd - FD_BASE].counter = initial;
    g_fds[fd - FD_BASE].semaphore = flags & 1;
    if (initial) send(s, "e", 1, 0);
    unlock();
    ret_x(c, (uint64_t)fd);
}
static int event_write(int fd, uint64_t add) {   // 0, or the game's errno
    lock();
    Fd *f = &g_fds[fd - FD_BASE];
    if (f->kind != K_EVENT) { unlock(); return G_EBADF; }
    uint64_t was = f->counter;
    f->counter = was + add < was ? UINT64_MAX - 1 : was + add;
    if (!was && f->counter) send(f->s, "e", 1, 0);
    unlock();
    return 0;
}
static int event_read(int fd, uint64_t *out) {
    for (;;) {
        lock();
        Fd *f = &g_fds[fd - FD_BASE];
        if (f->kind != K_EVENT) { unlock(); return G_EBADF; }
        HSock s = f->s;
        int nonblock = f->nonblock;
        if (f->counter) {
            *out = f->semaphore ? 1 : f->counter;
            f->counter -= *out;
            if (!f->counter) { char b[4]; recv(s, b, sizeof b, 0); }
            unlock();
            return 0;
        }
        unlock();
        if (nonblock) return G_EAGAIN;
        HPoll p = {0};
        p.fd = s;
        p.events = H_POLLIN;
        h_poll(&p, 1, 100);
    }
}
static void ov_eventfd_read(SarCpu *c) {   // EventFdRead(fd, uint64_t *value)
    int fd = (int)arg_x(c, 0);
    uint64_t *out = arg_p(c, 1), v = 0;
    int e = fd_mine(fd) ? event_read(fd, &v) : G_EBADF;
    if (e) { fail(c, e); return; }
    if (out) *out = v;
    ret_x(c, 0);
}
static void ov_eventfd_write(SarCpu *c) {   // EventFdWrite(fd, value)
    int fd = (int)arg_x(c, 0);
    int e = fd_mine(fd) ? event_write(fd, arg_x(c, 1)) : G_EBADF;
    if (e) { fail(c, e); return; }
    ret_x(c, 0);
}

// ---- data -----------------------------------------------------------------------------------------------------------
static int ready_now(HSock s, short events) {
    HPoll p = {0};
    p.fd = s;
    p.events = events;
    return h_poll(&p, 1, 0) > 0;
}
static int io_len(uint64_t len) { return len > 0x7fffffffu ? 0x7fffffff : (int)len; }
// recv / recvfrom: -1 with the game's errno in *err
static int64_t do_recv(const Fd *f, void *buf, uint64_t len, int flags, struct sockaddr_in *from, int *got_from, int *err) {
    int hf = (flags & G_MSG_PEEK ? MSG_PEEK : 0) | (flags & G_MSG_WAITALL ? MSG_WAITALL : 0);
    if ((flags & G_MSG_DONTWAIT) && !f->nonblock && !ready_now(f->s, H_POLLIN)) { *err = G_EAGAIN; return -1; }
    HLen alen = sizeof *from;
    memset(from, 0, sizeof *from);
    uint64_t w = f->nonblock ? 0 : prof_wait_begin();   // a blocking socket waits for data
    int n = (int)recvfrom(f->s, buf, io_len(len), hf, (struct sockaddr *)from, &alen);
    int he = n < 0 ? h_err() : 0;
    if (!f->nonblock) prof_wait_end(w);
    *got_from = n >= 0 && alen >= (HLen)sizeof *from && from->sin_family == AF_INET;
    if (n < 0) {
#ifdef _WIN32
        if (he == WSAEMSGSIZE) { *got_from = from->sin_family == AF_INET; return io_len(len); }   // a datagram cut short
#endif
        *err = game_errno(he);
        return -1;
    }
    return n;
}
static int64_t do_send(const Fd *f, const void *buf, uint64_t len, int flags, const struct sockaddr_in *to, int *err) {
    if ((flags & G_MSG_DONTWAIT) && !f->nonblock && !ready_now(f->s, H_POLLOUT)) { *err = G_EAGAIN; return -1; }
    uint64_t w = f->nonblock ? 0 : prof_wait_begin();   // a blocking socket waits for room
    int n = to ? (int)sendto(f->s, buf, io_len(len), H_NOSIGNAL, (const struct sockaddr *)to, sizeof *to)
               : (int)send(f->s, buf, io_len(len), H_NOSIGNAL);
    int he = n < 0 ? h_err() : 0;
    if (!f->nonblock) prof_wait_end(w);
    if (n < 0) { *err = game_errno(he); return -1; }
    return n;
}
// A datagram socket bound to the host's network address cannot send to the loopback (Winsock: WSAEADDRNOTAVAIL), and
// that is how ICE sockets are bound (one per interface address). A server on this machine named by 127.0.0.1 (the
// lobby's STUN / TURN relay in a local test) is the same server at the host's own address: the datagram goes there,
// and its answers are given back to the game as coming from the loopback address it wrote to (ICE drops a STUN or
// TURN answer from any other address than the server's).
static void udp_out(int fd, const Fd *f, struct sockaddr_in *to) {
    if (f->kind != K_SOCK || f->type != 2 || !f->local || *(const uint8_t *)&to->sin_addr != 127) return;
    uint32_t ip = to->sin_addr.s_addr;
    int known = 0;
    for (int i = 0; i < LO_SLOTS; i++) known |= f->lo[i].ip == ip && f->lo[i].port == to->sin_port;
    if (!known) {
        static atomic_uint next;
        lock();
        Fd *g = &g_fds[fd - FD_BASE];
        int slot = -1;
        for (int i = 0; i < LO_SLOTS && slot < 0; i++)
            if (!g->lo[i].ip) slot = i;
        if (slot < 0) slot = (int)(atomic_fetch_add(&next, 1) % LO_SLOTS);
        if (g->kind == K_SOCK) { g->lo[slot].ip = ip; g->lo[slot].port = to->sin_port; }
        unlock();
        char was[32], now[32];
        sa_text(was, sizeof was, to);
        to->sin_addr.s_addr = f->local;
        sa_text(now, sizeof now, to);
        sfmp_trace("net: fd %d is bound to the host's address: datagrams for %s go to %s", fd, was, now);
    }
    to->sin_addr.s_addr = f->local;
}
static void udp_in(const Fd *f, struct sockaddr_in *from) {
    if (f->kind != K_SOCK || f->type != 2 || !f->local || from->sin_addr.s_addr != f->local) return;
    for (int i = 0; i < LO_SLOTS; i++)
        if (f->lo[i].ip && f->lo[i].port == from->sin_port) { from->sin_addr.s_addr = f->lo[i].ip; return; }
}
// Debug mode: the datagrams of the game's UDP sockets (the P2P layer's ICE: STUN, TURN, then the game's packets). The
// first 300 of each direction, then every 256th; a failure other than "nothing yet" is always logged.
static void udp_trace(const char *what, int fd, const struct sockaddr_in *peer, const uint8_t *buf, uint64_t len, int64_t n, int err) {
    static atomic_uint count[2];
    int failed = n < 0 && err != G_EAGAIN;
    if (n < 0 && !failed) return;
    if (!failed) {
        if (!g_cfg.verbose) return;
        unsigned k = atomic_fetch_add(&count[what[0] == 's'], 1);
        if (k >= 300 && (k & 255)) return;
    }
    char text[32] = "(connected)";
    if (peer) sa_text(text, sizeof text, peer);
    uint64_t shown = n < 0 ? len : (uint64_t)n;
    // a STUN message: two zero bits, the type, the length, the magic cookie 0x2112a442
    int stun = buf && shown >= 20 && buf[0] < 4 && buf[4] == 0x21 && buf[5] == 0x12 && buf[6] == 0xa4 && buf[7] == 0x42;
    if (stun)
        sfmp_trace("net: %s fd %d %s: %lld of %llu bytes, STUN type %#06x (errno %d)", what, fd, text, (long long)n,
                   (unsigned long long)len, (unsigned)(buf[0] << 8 | buf[1]), err);
    else
        sfmp_trace("net: %s fd %d %s: %lld of %llu bytes, first %02x%02x%02x%02x (errno %d)", what, fd, text, (long long)n,
                   (unsigned long long)len, buf && shown > 0 ? buf[0] : 0, buf && shown > 1 ? buf[1] : 0,
                   buf && shown > 2 ? buf[2] : 0, buf && shown > 3 ? buf[3] : 0, err);
}
// Recv(fd, buf, len, flags) and RecvFrom(fd, buf, len, flags, sockaddr *from, socklen_t *fromlen)
static void recv_common(SarCpu *c, int with_from) {
    Fd f;
    int fd = (int)arg_x(c, 0), err = 0, got = 0;
    void *buf = arg_p(c, 1);
    uint64_t len = arg_x(c, 2);
    int flags = (int)arg_x(c, 3);
    uint8_t *from = with_from ? arg_p(c, 4) : NULL;
    uint32_t *fromlen = with_from ? arg_p(c, 5) : NULL;
    struct sockaddr_in a;
    if (!fd_get(fd, &f) || f.kind != K_SOCK) { fail(c, G_EBADF); return; }
    int64_t n = do_recv(&f, buf, len, flags, &a, &got, &err);
    if (got) udp_in(&f, &a);
    if (f.type == 2) udp_trace("recvfrom", fd, got ? &a : NULL, buf, len, n, err);
    if (n < 0) { fail(c, err); return; }
    if (from && fromlen) {
        if (got) sa_game(&a, from, fromlen);
        else *fromlen = 0;
    }
    ret_x(c, (uint64_t)n);
}
static void ov_recv(SarCpu *c) { recv_common(c, 0); }
static void ov_recvfrom(SarCpu *c) { recv_common(c, 1); }
// Send(fd, buf, len, flags) and SendTo(fd, buf, len, flags, const sockaddr *to, socklen_t tolen)
static void send_common(SarCpu *c, int with_to) {
    Fd f;
    int fd = (int)arg_x(c, 0), err = 0;
    struct sockaddr_in a;
    int has_to = with_to && arg_x(c, 4);
    if (!fd_get(fd, &f) || f.kind != K_SOCK) { fail(c, G_EBADF); return; }
    if (has_to && !sa_host(arg_p(c, 4), arg_x(c, 5), &a)) { fail(c, G_EAFNOSUPPORT); return; }
    if (has_to) udp_out(fd, &f, &a);
    int64_t n = do_send(&f, arg_p(c, 1), arg_x(c, 2), (int)arg_x(c, 3), has_to ? &a : NULL, &err);
    if (f.type == 2) udp_trace("sendto", fd, has_to ? &a : NULL, arg_p(c, 1), arg_x(c, 2), n, err);
    if (n < 0) { fail(c, err); return; }
    ret_x(c, (uint64_t)n);
}
static void ov_send(SarCpu *c) { send_common(c, 0); }
static void ov_sendto(SarCpu *c) { send_common(c, 1); }
// Read / Write(fd, buf, len): a socket's bytes, or an eventfd's count
static void ov_read(SarCpu *c) {
    Fd f;
    int fd = (int)arg_x(c, 0);
    if (!fd_get(fd, &f)) { fail(c, G_EBADF); return; }
    if (f.kind == K_EVENT) {
        uint64_t v = 0;
        int e = arg_x(c, 2) < 8 ? G_EINVAL : event_read(fd, &v);
        if (e) { fail(c, e); return; }
        memcpy(arg_p(c, 1), &v, 8);
        ret_x(c, 8);
        return;
    }
    c->x[3] = 0;
    recv_common(c, 0);
}
static void ov_write(SarCpu *c) {
    Fd f;
    int fd = (int)arg_x(c, 0);
    if (!fd_get(fd, &f)) { fail(c, G_EBADF); return; }
    if (f.kind == K_EVENT) {
        uint64_t v = 0;
        if (arg_x(c, 2) < 8 || !arg_x(c, 1)) { fail(c, G_EINVAL); return; }
        memcpy(&v, arg_p(c, 1), 8);
        int e = event_write(fd, v);
        if (e) { fail(c, e); return; }
        ret_x(c, 8);
        return;
    }
    c->x[3] = 0;
    send_common(c, 0);
}
// SendMsg / RecvMsg(fd, msghdr *, flags): the pieces as one write or one read (a datagram stays one datagram)
enum { MSG_MAX = 1 << 20 };
static uint64_t msg_total(const uint8_t *m, uint64_t *iov, int *n) {
    int32_t count;
    memcpy(iov, m + 0x10, 8);
    memcpy(&count, m + 0x18, 4);
    *n = *iov && count > 0 ? count : 0;
    uint64_t total = 0;
    for (int i = 0; i < *n; i++) {
        uint64_t len;
        memcpy(&len, sar_guest_ptr(*iov + 16 * (uint64_t)i + 8), 8);
        total += len;
    }
    return total > MSG_MAX ? MSG_MAX : total;
}
static void ov_sendmsg(SarCpu *c) {
    Fd f;
    int fd = (int)arg_x(c, 0), flags = (int)arg_x(c, 2), n, err = 0;
    const uint8_t *m = arg_p(c, 1);
    uint64_t iov, name;
    uint32_t namelen;
    struct sockaddr_in a;
    if (!fd_get(fd, &f) || f.kind != K_SOCK) { fail(c, G_EBADF); return; }
    if (!m) { fail(c, G_EFAULT); return; }
    uint64_t total = msg_total(m, &iov, &n), at = 0;
    memcpy(&name, m, 8);
    memcpy(&namelen, m + 8, 4);
    int has_to = name && sa_host(sar_guest_ptr(name), namelen, &a);
    if (has_to) udp_out(fd, &f, &a);
    uint8_t *buf = malloc(total ? (size_t)total : 1);
    if (!buf) { fail(c, G_ENOMEM); return; }
    for (int i = 0; i < n && at < total; i++) {
        uint64_t base, len;
        memcpy(&base, sar_guest_ptr(iov + 16 * (uint64_t)i), 8);
        memcpy(&len, sar_guest_ptr(iov + 16 * (uint64_t)i + 8), 8);
        if (len > total - at) len = total - at;
        if (len) memcpy(buf + at, sar_guest_ptr(base), (size_t)len);
        at += len;
    }
    int64_t r = do_send(&f, buf, total, flags, has_to ? &a : NULL, &err);
    free(buf);
    if (g_cfg.verbose) sfmp_trace("net: sendmsg fd %d: %llu bytes in %d pieces -> %lld (errno %d)", fd, (unsigned long long)total, n, (long long)r, err);
    if (r < 0) { fail(c, err); return; }
    ret_x(c, (uint64_t)r);
}
static void ov_recvmsg(SarCpu *c) {
    Fd f;
    int fd = (int)arg_x(c, 0), flags = (int)arg_x(c, 2), n, err = 0, got = 0;
    uint8_t *m = arg_p(c, 1);
    uint64_t iov, name;
    uint32_t namelen;
    struct sockaddr_in a;
    if (!fd_get(fd, &f) || f.kind != K_SOCK) { fail(c, G_EBADF); return; }
    if (!m) { fail(c, G_EFAULT); return; }
    uint64_t total = msg_total(m, &iov, &n), at = 0;
    uint8_t *buf = malloc(total ? (size_t)total : 1);
    if (!buf) { fail(c, G_ENOMEM); return; }
    int64_t r = do_recv(&f, buf, total, flags, &a, &got, &err);
    if (got) udp_in(&f, &a);
    if (g_cfg.verbose) sfmp_trace("net: recvmsg fd %d: room %llu flags %#x -> %lld (errno %d)", fd, (unsigned long long)total, (unsigned)flags, (long long)r, err);
    if (r < 0) { free(buf); fail(c, err); return; }
    for (int i = 0; i < n && at < (uint64_t)r; i++) {
        uint64_t base, len;
        memcpy(&base, sar_guest_ptr(iov + 16 * (uint64_t)i), 8);
        memcpy(&len, sar_guest_ptr(iov + 16 * (uint64_t)i + 8), 8);
        if (len > (uint64_t)r - at) len = (uint64_t)r - at;
        if (len) memcpy(sar_guest_ptr(base), buf + at, (size_t)len);
        at += len;
    }
    free(buf);
    memcpy(&name, m, 8);
    memcpy(&namelen, m + 8, 4);
    if (name && got) sa_game(&a, sar_guest_ptr(name), &namelen);
    else namelen = 0;
    memcpy(m + 8, &namelen, 4);   // the source address, when there is one
    memset(m + 0x28, 0, 8);       // no control data, no flags
    ret_x(c, (uint64_t)r);
}

// ---- waiting --------------------------------------------------------------------------------------------------------
typedef struct { int32_t fd; int16_t events, revents; } GPoll;
static short poll_host(int ev) { return (short)((ev & (G_POLLIN | G_POLLRDNORM) ? H_POLLIN : 0) | (ev & (G_POLLOUT | G_POLLWRNORM) ? H_POLLOUT : 0)); }
static int16_t poll_game(int hev, int ev) {
    int r = 0;
    if (hev & H_POLLIN) r |= ev & (G_POLLIN | G_POLLRDNORM) ? ev & (G_POLLIN | G_POLLRDNORM) : G_POLLIN;
    if (hev & H_POLLOUT) r |= ev & (G_POLLOUT | G_POLLWRNORM) ? ev & (G_POLLOUT | G_POLLWRNORM) : G_POLLOUT;
    if (hev & POLLERR) r |= G_POLLERR;
    if (hev & POLLHUP) r |= G_POLLHUP;
    if (hev & POLLNVAL) r |= G_POLLNVAL;
    return (int16_t)r;
}
// the game's entries -> how many are ready (-1: the host's poll failed, *err set); entries not the mod's are POLLNVAL
static int poll_run(GPoll *g, size_t n, int timeout, int *err) {
    HPoll stack[64], *h = n <= 64 ? stack : malloc(n * sizeof *h);
    int *which = malloc((n ? n : 1) * sizeof *which), nh = 0, ready = 0;
    if (!h || !which) { if (h != stack) free(h); free(which); *err = G_ENOMEM; return -1; }
    for (size_t i = 0; i < n; i++) {
        Fd f;
        g[i].revents = 0;
        if (g[i].fd < 0) continue;
        if (!fd_get(g[i].fd, &f)) { g[i].revents = G_POLLNVAL; ready++; continue; }
        memset(&h[nh], 0, sizeof h[nh]);
        h[nh].fd = f.s;
        h[nh].events = poll_host(g[i].events);
        which[nh++] = (int)i;
    }
    if (ready) timeout = 0;
    int rc = 0;
    if (nh) rc = h_poll(h, (size_t)nh, timeout);
    else if (timeout) h_sleep(timeout < 0 || timeout > 1000 ? 1000 : timeout);   // nothing to wait on
    if (rc < 0) {
        *err = game_errno(h_err());
        ready = -1;
    } else {
        for (int k = 0; k < nh; k++) {
            int16_t r = poll_game(h[k].revents, g[which[k]].events);
            g[which[k]].revents = r;
            if (r) ready++;
        }
    }
    if (h != stack) free(h);
    free(which);
    return ready;
}
// Poll(pollfd *, nfds, timeout ms)
static void ov_poll(SarCpu *c) {
    GPoll *g = arg_p(c, 0);
    uint64_t n = arg_x(c, 1), lr = c->x[30];
    int timeout = (int)(int32_t)arg_x(c, 2), err = 0;
    if (n > 4096 || (n && !g)) { fail(c, G_EINVAL); return; }
    int r = poll_run(g, (size_t)n, timeout, &err);
    if (g_cfg.verbose && n && n <= 16) {
        static atomic_int shown;
        if (atomic_fetch_add(&shown, 1) < 400) {
            char line[512];
            int o = snprintf(line, sizeof line, "net: poll(%llu, %d ms) -> %d:", (unsigned long long)n, timeout, r);
            for (uint64_t i = 0; i < n && o < (int)sizeof line - 40; i++)
                o += snprintf(line + o, sizeof line - o, " fd %d %#x/%#x", g[i].fd, (unsigned)(uint16_t)g[i].events, (unsigned)(uint16_t)g[i].revents);
            sfmp_trace("%s [caller %#llx]", line, (unsigned long long)lr);
        }
    }
    if (r < 0) { fail(c, err); return; }
    ret_x(c, (uint64_t)r);
}
// Select(nfds, fd_set *read, *write, *except, timeval *): bit n of a set is descriptor n; timeval is two 64-bit numbers
static int set_has(const uint8_t *s, int fd) { return s && (s[fd >> 3] >> (fd & 7) & 1); }
static void ov_select(SarCpu *c) {
    int nfds = (int)arg_x(c, 0), err = 0, n = 0;
    uint8_t *rs = arg_p(c, 1), *ws = arg_p(c, 2), *es = arg_p(c, 3);
    const int64_t *tv = arg_p(c, 4);
    if (nfds < 0 || nfds > 1024) { fail(c, G_EINVAL); return; }
    static _Thread_local GPoll g[FD_SLOTS];
    for (int fd = FD_BASE; fd < nfds && fd < FD_BASE + FD_SLOTS; fd++) {
        int ev = (set_has(rs, fd) ? G_POLLIN : 0) | (set_has(ws, fd) ? G_POLLOUT : 0);
        if (!ev && !set_has(es, fd)) continue;
        g[n].fd = fd;
        g[n].events = (int16_t)ev;
        g[n++].revents = 0;
    }
    int timeout = -1;
    if (tv) {
        int64_t ms = tv[0] * 1000 + (tv[1] + 999) / 1000;
        timeout = ms < 0 ? 0 : ms > 0x7fffffff ? 0x7fffffff : (int)ms;
    }
    int ready = poll_run(g, (size_t)n, timeout, &err);
    if (g_cfg.verbose) {   // debug mode: a select whose set of descriptors is new (the P2P layer's socket server)
        static _Thread_local uint32_t last;
        uint32_t sum = (uint32_t)n * 2654435761u;
        for (int i = 0; i < n; i++) sum = (sum ^ (uint32_t)(g[i].fd << 4 | (g[i].events & 15))) * 16777619u;
        if (sum != last) {
            char line[512];
            int o = snprintf(line, sizeof line, "net: select(%d, %d ms) -> %d:", nfds, timeout, ready);
            for (int i = 0; i < n && o < (int)sizeof line - 40; i++)
                o += snprintf(line + o, sizeof line - o, " fd %d %#x/%#x", g[i].fd, (unsigned)(uint16_t)g[i].events, (unsigned)(uint16_t)g[i].revents);
            sfmp_trace("%s [caller %#llx]", line, (unsigned long long)c->x[30]);
            last = sum;
        }
    }
    if (ready < 0) { fail(c, err); return; }
    size_t bytes = (size_t)(nfds + 7) / 8;
    if (rs) memset(rs, 0, bytes);
    if (ws) memset(ws, 0, bytes);
    if (es) memset(es, 0, bytes);
    int bits = 0;
    for (int i = 0; i < n; i++) {
        int fd = g[i].fd, r = g[i].revents;
        if (rs && (g[i].events & G_POLLIN) && (r & (G_POLLIN | G_POLLHUP | G_POLLERR))) { rs[fd >> 3] |= (uint8_t)(1 << (fd & 7)); bits++; }
        if (ws && (g[i].events & G_POLLOUT) && (r & (G_POLLOUT | G_POLLERR))) { ws[fd >> 3] |= (uint8_t)(1 << (fd & 7)); bits++; }
    }
    ret_x(c, (uint64_t)bits);
}

// ---- modes and options ------------------------------------------------------------------------------------------------
// Fcntl(fd, command, argument): F_GETFL 3, F_SETFL 4
static void ov_fcntl(SarCpu *c) {
    int fd = (int)arg_x(c, 0), cmd = (int)arg_x(c, 1), arg = (int)arg_x(c, 2);
    if (fd < FD_BASE || fd >= FD_BASE + FD_SLOTS) { fail(c, G_EBADF); return; }
    lock();
    Fd *f = &g_fds[fd - FD_BASE];
    if (f->kind == K_FREE) { unlock(); fail(c, G_EBADF); return; }
    int r = 0;
    if (cmd == 3) {
        r = f->fl | (f->nonblock ? G_O_NONBLOCK : 0);
    } else if (cmd == 4) {
        f->nonblock = (arg & (G_O_NONBLOCK | G_O_NONBLOCK_BSD)) != 0;
        f->fl = arg & ~(G_O_NONBLOCK | G_O_NONBLOCK_BSD);
        if (f->kind == K_SOCK) h_nonblock(f->s, f->nonblock);
    }
    unlock();
    ret_x(c, (uint64_t)(int64_t)r);
}
// the game's (level, option) -> the host's; 0 when the host has no such option (the value is only remembered)
static int opt_host(int level, int opt, int stream, int *hl, int *ho) {
    (void)stream;
    if (level == 0xffff || level == 1) {
        *hl = SOL_SOCKET;
        if (level == 0xffff) switch (opt) {
            case 0x8: *ho = SO_KEEPALIVE; return 1;
            case 0x20: *ho = SO_BROADCAST; return 1;
            case 0x1001: *ho = SO_SNDBUF; return 1;
            case 0x1002: *ho = SO_RCVBUF; return 1;
#ifndef _WIN32
            case 0x4: if (stream) { *ho = SO_REUSEADDR; return 1; } return 0;
#endif
            default: return 0;
        }
        switch (opt) {
        case 9: *ho = SO_KEEPALIVE; return 1;
        case 6: *ho = SO_BROADCAST; return 1;
        case 7: *ho = SO_SNDBUF; return 1;
        case 8: *ho = SO_RCVBUF; return 1;
#ifndef _WIN32
        case 2: if (stream) { *ho = SO_REUSEADDR; return 1; } return 0;
#endif
        default: return 0;
        }
    }
    if (level == 6 && opt == 1) { *hl = IPPROTO_TCP; *ho = TCP_NODELAY; return 1; }
    if (level == 0 && opt == 4) { *hl = IPPROTO_IP; *ho = IP_TTL; return 1; }
    return 0;
}
static int is_so_error(int level, int opt) { return (level == 0xffff && opt == 0x1007) || (level == 1 && opt == 4); }
static int is_so_type(int level, int opt) { return (level == 0xffff && opt == 0x1008) || (level == 1 && opt == 3); }
// SetSockOpt(fd, level, option, const void *value, socklen_t len): given to the host when it has the option, and
// remembered, so the read-back gives what was set (gRPC checks TCP_NODELAY that way)
static void ov_setsockopt(SarCpu *c) {
    int fd = (int)arg_x(c, 0), level = (int)arg_x(c, 1), opt = (int)arg_x(c, 2), hl, ho;
    const void *v = arg_p(c, 3);
    uint64_t len = arg_x(c, 4);
    Fd f;
    if (!fd_get(fd, &f)) { fail(c, G_EBADF); return; }
    if (!v || len < sizeof(int)) { ret_x(c, 0); return; }   // lingers, timeouts given as structures: accepted, not applied
    int val;
    memcpy(&val, v, sizeof val);
    if (len == sizeof(int) && f.kind == K_SOCK && opt_host(level, opt, f.type == 1, &hl, &ho))
        setsockopt(f.s, hl, ho, (const char *)&val, sizeof val);
    lock();
    Fd *g = &g_fds[fd - FD_BASE];
    int slot = -1;
    for (int i = 0; i < OPT_SLOTS; i++) {
        if (g->opts[i].used && g->opts[i].level == level && g->opts[i].opt == opt) { slot = i; break; }
        if (!g->opts[i].used && slot < 0) slot = i;
    }
    if (slot < 0) slot = opt & (OPT_SLOTS - 1);
    if (g->kind != K_FREE && len == sizeof(int)) {
        g->opts[slot].level = level; g->opts[slot].opt = opt; g->opts[slot].val = val; g->opts[slot].used = 1;
    }
    unlock();
    ret_x(c, 0);
}
// GetSockOpt(fd, level, option, void *value, socklen_t *len)
static void ov_getsockopt(SarCpu *c) {
    int fd = (int)arg_x(c, 0), level = (int)arg_x(c, 1), opt = (int)arg_x(c, 2), hl, ho, val = 0;
    void *v = arg_p(c, 3);
    uint32_t *len = arg_p(c, 4);
    Fd f;
    if (!fd_get(fd, &f)) { fail(c, G_EBADF); return; }
    if (!v || !len || *len < sizeof(int)) { fail(c, G_EINVAL); return; }
    HLen hlen = sizeof val;
    int found = 0;
    if (is_so_error(level, opt)) {   // the outcome of a non-blocking connect
        int he = 0;
        getsockopt(f.s, SOL_SOCKET, SO_ERROR, (char *)&he, &hlen);
        val = he ? game_errno(he) : 0;
        found = 1;
    } else if (is_so_type(level, opt)) {
        val = f.type;
        found = 1;
    }
    for (int i = 0; i < OPT_SLOTS && !found; i++)
        if (f.opts[i].used && f.opts[i].level == level && f.opts[i].opt == opt) { val = f.opts[i].val; found = 1; }
    if (!found && f.kind == K_SOCK && opt_host(level, opt, f.type == 1, &hl, &ho)) getsockopt(f.s, hl, ho, (char *)&val, &hlen);
    memcpy(v, &val, sizeof val);
    *len = sizeof val;
    ret_x(c, 0);
}

// ---- names ----------------------------------------------------------------------------------------------------------
#ifdef SFMP_TESTING
char netsock_test_node[256], netsock_test_service[32];   // what the host's resolver was last asked
int netsock_test_no_dns = 1;                             // the tests resolve IPv4 literals only
#endif
static int literal_only(void) {
#ifdef SFMP_TESTING
    return netsock_test_no_dns;
#else
    return 0;
#endif
}
static int eai_game(int e) {
    switch (e) {
    case EAI_AGAIN: return G_EAI_AGAIN;
    case EAI_FAIL: return G_EAI_FAIL;
    case EAI_MEMORY: return G_EAI_MEMORY;
    case EAI_SERVICE: return G_EAI_SERVICE;
    case EAI_SOCKTYPE: return G_EAI_SOCKTYPE;
    default: return G_EAI_NONAME;
    }
}
// Where a name really goes: 0 with node/service rewritten for the lobby, or the game's EAI error for a refused name.
static int route_name(const char *label, const char *node, const char **out_node, const char **out_service,
                      char *host, size_t hcap, char *port, size_t pcap) {
    if (!node) return 0;
    HostKind kind = hostmap_classify(node);
    if (kind == HOST_NPLN && g_cfg.mode == SFMP_ONLINE && online_lobby(host, hcap, port, pcap)) {
        sfmp_trace("net: %s \"%.100s\" -> the lobby %s:%s", label, node, host, port);
        *out_node = host;
        if (out_service) *out_service = port;
        return 0;
    }
    if (kind == HOST_NPLN || kind == HOST_VENDOR) {
        sfmp_log("net: %s \"%.100s\" refused (not a SpaceAnimalsMP server)", label, node);
        return G_EAI_NONAME;
    }
    return 0;
}
// the host's resolver, IPv4 only
static int resolve_host(const char *node, const char *service, int flags, int socktype, int protocol, struct addrinfo **res) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = socktype == 1 ? SOCK_STREAM : socktype == 2 ? SOCK_DGRAM : 0;
    hints.ai_protocol = protocol == 6 ? IPPROTO_TCP : protocol == 17 ? IPPROTO_UDP : 0;
    hints.ai_flags = (flags & 1 ? AI_PASSIVE : 0) | (flags & 2 ? AI_CANONNAME : 0) | (flags & 4 ? AI_NUMERICHOST : 0);
#ifdef SFMP_TESTING
    snprintf(netsock_test_node, sizeof netsock_test_node, "%s", node ? node : "(null)");
    snprintf(netsock_test_service, sizeof netsock_test_service, "%s", service ? service : "(null)");
#endif
    if (literal_only()) hints.ai_flags |= AI_NUMERICHOST;
    uint64_t w = prof_wait_begin();   // the host's resolver: a name is a question to a DNS server
    int r = getaddrinfo(node, service, &hints, res);
    prof_wait_end(w);
    return r;
}
enum { GAI_SIZE = 0x30, GAI_MAX = 16 };
static const char kGaiMagic[8] = "SFMPgai";
// GetAddrInfo(node, service, const addrinfo *hints, addrinfo **res)
static void getaddrinfo_common(SarCpu *c, const char *label) {
    const char *node = arg_p(c, 0), *service = arg_p(c, 1);
    const uint8_t *gh = arg_p(c, 2);
    uint64_t *res_out = arg_p(c, 3);
    char host[256], port[16];
    int32_t flags = 0, family = 0, socktype = 0, protocol = 0;
    if (gh) { memcpy(&flags, gh, 4); memcpy(&family, gh + 4, 4); memcpy(&socktype, gh + 8, 4); memcpy(&protocol, gh + 12, 4); }
    int e = route_name(label, node, &node, &service, host, sizeof host, port, sizeof port);
    if (e || family == G_AF_INET6) { ret_x(c, (uint64_t)(e ? e : G_EAI_NONAME)); return; }
    struct addrinfo *list = NULL;
    e = resolve_host(node, service, flags, socktype, protocol, &list);
    if (e || !list) {
        sfmp_trace("net: %s \"%.100s\" failed (%d)", label, node ? node : "(null)", e);
        ret_x(c, (uint64_t)eai_game(e));
        return;
    }
    int n = 0;
    size_t canon = list->ai_canonname ? strlen(list->ai_canonname) + 1 : 0;
    for (struct addrinfo *a = list; a && n < GAI_MAX; a = a->ai_next) n += a->ai_family == AF_INET && a->ai_addr;
    if (!n || !res_out) { freeaddrinfo(list); ret_x(c, (uint64_t)G_EAI_NONAME); return; }
    // one block: a mark, the nodes, their addresses, the canonical name
    size_t size = 16 + (size_t)n * (GAI_SIZE + 16) + canon;
    resolve();
    // the runtime's guest memory (freed by the mod's freeaddrinfo only, never by the game's free); an older runtime:
    // the game's own malloc
    uint64_t kind = 3, block = sfmp_api_has_guest() ? g_api->guest_alloc(size) : 0;
    if (!block && g_malloc_fn && g_free_fn) { block = g_api->call(c, g_malloc_fn, 1, (uint64_t)size); kind = 1; }
    if (!block) { block = (uint64_t)(uintptr_t)malloc(size); kind = 2; }   // no heap of the game's: the mod's
    if (!block) { freeaddrinfo(list); ret_x(c, (uint64_t)G_EAI_MEMORY); return; }
    uint8_t *b = sar_guest_ptr(block), *nodes = b + 16, *addrs = nodes + (size_t)n * GAI_SIZE, *name = addrs + (size_t)n * 16;
    memset(b, 0, size);
    memcpy(b, kGaiMagic, 8);
    memcpy(b + 8, &kind, 8);
    if (canon) memcpy(name, list->ai_canonname, canon);
    int i = 0;
    for (struct addrinfo *a = list; a && i < n; a = a->ai_next) {
        if (a->ai_family != AF_INET || !a->ai_addr) continue;
        uint8_t *g = nodes + (size_t)i * GAI_SIZE, *sa = addrs + (size_t)i * 16;
        int32_t v[4] = {flags, G_AF_INET, a->ai_socktype == SOCK_DGRAM ? 2 : 1, a->ai_protocol == IPPROTO_UDP ? 17 : 6};
        uint32_t alen = 16;
        uint64_t p;
        if (!a->ai_socktype) v[2] = socktype;
        if (!a->ai_protocol) v[3] = protocol;
        memcpy(g, v, 16);
        memcpy(g + 0x10, &alen, 4);
        p = canon && !i ? (uint64_t)(uintptr_t)name : 0;
        memcpy(g + 0x18, &p, 8);
        p = (uint64_t)(uintptr_t)sa;
        memcpy(g + 0x20, &p, 8);
        p = i + 1 < n ? (uint64_t)(uintptr_t)(g + GAI_SIZE) : 0;
        memcpy(g + 0x28, &p, 8);
        alen = 16;
        sa_game((const struct sockaddr_in *)a->ai_addr, sa, &alen);
        i++;
    }
    {
        char text[32];
        sa_text(text, sizeof text, (const struct sockaddr_in *)(void *)list->ai_addr);
        sfmp_trace("net: %s \"%.100s\" service \"%.15s\" -> %d address%s, first %s", label, node ? node : "(null)",
                   service ? service : "", n, n == 1 ? "" : "es", list->ai_family == AF_INET ? text : "?");
    }
    freeaddrinfo(list);
    *res_out = (uint64_t)(uintptr_t)nodes;
    ret_x(c, 0);
}
static void ov_getaddrinfo(SarCpu *c) { getaddrinfo_common(c, "getaddrinfo"); }
// FreeAddrInfo(addrinfo *): the block GetAddrInfo made
static void ov_freeaddrinfo(SarCpu *c) {
    uint8_t *nodes = arg_p(c, 0);
    if (!nodes) return;
    uint8_t *b = nodes - 16;
    uint64_t kind;
    if (memcmp(b, kGaiMagic, 8)) { sfmp_trace("net: freeaddrinfo of a list the mod did not make: left alone"); return; }
    memcpy(&kind, b + 8, 8);
    memset(b, 0, 8);
    if (kind == 1 && g_free_fn) g_api->call(c, g_free_fn, 1, (uint64_t)(uintptr_t)b);
    else if (kind == 2) free(b);
    else if (kind == 3 && sfmp_api_has_guest()) g_api->guest_free((uint64_t)(uintptr_t)b);
}
// GetHostEntByName / GetHostByName(name): a hostent (name 0, aliases 8, addrtype 0x10, length 0x14, addr_list 0x18)
// kept per thread, as the C library's
static void ov_gethostbyname(SarCpu *c) {
    static _Thread_local struct { uint64_t name, aliases; int32_t type, length; uint64_t list; uint64_t no_alias; uint64_t addrs[5]; uint8_t ip[4][4]; char text[256]; } h;
    const char *node = arg_p(c, 0);
    char host[256], port[16];
    struct addrinfo *list = NULL;
    if (!node || route_name("gethostbyname", node, &node, NULL, host, sizeof host, port, sizeof port) ||
        resolve_host(node, NULL, 0, 0, 0, &list) || !list) {
        ret_x(c, 0);
        return;
    }
    memset(&h, 0, sizeof h);
    snprintf(h.text, sizeof h.text, "%s", node);
    h.name = (uint64_t)(uintptr_t)h.text;
    h.aliases = (uint64_t)(uintptr_t)&h.no_alias;
    h.type = G_AF_INET;
    h.length = 4;
    h.list = (uint64_t)(uintptr_t)h.addrs;
    int n = 0;
    for (struct addrinfo *a = list; a && n < 4; a = a->ai_next) {
        if (a->ai_family != AF_INET || !a->ai_addr) continue;
        memcpy(h.ip[n], &((const struct sockaddr_in *)(void *)a->ai_addr)->sin_addr, 4);
        h.addrs[n] = (uint64_t)(uintptr_t)h.ip[n];
        n++;
    }
    freeaddrinfo(list);
    ret_x(c, n ? (uint64_t)(uintptr_t)&h : 0);
}
// GetNameInfo(sockaddr, len, host, hostlen, service, servicelen, flags): numbers only (no reverse lookup)
static void ov_getnameinfo(SarCpu *c) {
    struct sockaddr_in a;
    char *host = arg_p(c, 2), *serv = arg_p(c, 4);
    if (!sa_host(arg_p(c, 0), arg_x(c, 1), &a)) { ret_x(c, (uint64_t)G_EAI_FAMILY); return; }
    const uint8_t *ip = (const uint8_t *)&a.sin_addr;
    if (host && arg_x(c, 3)) snprintf(host, (size_t)arg_x(c, 3), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    if (serv && arg_x(c, 5)) snprintf(serv, (size_t)arg_x(c, 5), "%u", (unsigned)ntohs(a.sin_port));
    ret_x(c, 0);
}

// ---- the rest -------------------------------------------------------------------------------------------------------
static void ov_last_error(SarCpu *c) {   // GetLastError / GetLastErrno: the C library's errno when it can be read
    resolve();
    uint64_t loc = g_errno_loc_fn ? g_api->call(c, g_errno_loc_fn, 0) : 0;
    ret_x(c, (uint64_t)(uint32_t)(loc ? *(int *)sar_guest_ptr(loc) : t_errno));
}
// Sysctl(int *mib, mib count, void *old, size_t *old size, void *new, new size). The one question the game asks is the
// C library's getifaddrs, as the P2P layer (WebRTC's network manager) makes it: {CTL_NET 4, PF_ROUTE 17, 0, family,
// NET_RT_IFLISTL 5, 0}, the interfaces as routing messages. Without an answer that layer has no network: it gathers no
// ICE candidate, opens no UDP socket and sends no signalling ("Failed to perform NAT traversal" 20 s later).
// The answer is one running interface with the host's address:
//   if_msghdrl  (RTM_IFINFO 0x0e):  length 0, version 5 at 2, type 3, addrs 4 (RTA_IFP), flags 8, index 12, the
//                                   addresses' offset 16, if_data's offset 18; then a sockaddr_dl with the name
//   ifa_msghdrl (RTM_NEWADDR 0x0c): the same head, addrs RTA_NETMASK | RTA_IFA | RTA_BRD, then those three sockaddr_in
// if_data is given as its first 8 bytes (its own length is the byte at 7): the game only copies it.
enum { IFL_SIZE = 56 + 80 };
static uint32_t host_ipv4(void);
static size_t iflist(uint8_t *b) {
    uint32_t ip = host_ipv4(), mask = ip == htonl(0x7f000001) ? htonl(0xff000000) : htonl(0xffffff00), brd = ip | ~mask;
    const uint16_t flags = 0x8843;   // IFF_UP | IFF_BROADCAST | IFF_RUNNING | IFF_SIMPLEX | IFF_MULTICAST
    const uint8_t data[8] = {6 /* IFT_ETHER */, 0, 6, 14, 2 /* LINK_STATE_UP */, 0, 0, 8};
    static const char name[] = "wl0";
    memset(b, 0, IFL_SIZE);
    uint8_t *m = b;   // the interface
    m[0] = 56; m[2] = 5; m[3] = 0x0e; m[4] = 0x10;
    memcpy(m + 8, &flags, 2);
    m[12] = 1; m[16] = 32; m[18] = 24;
    memcpy(m + 24, data, 8);
    m[32] = 24; m[33] = 18 /* AF_LINK */; m[34] = 1; m[36] = 6; m[37] = sizeof name - 1; m[38] = 6;
    memcpy(m + 40, name, sizeof name - 1);
    m[40 + sizeof name - 1] = 2;   // a locally administered MAC address: 02:00:<the IPv4 address>
    memcpy(m + 40 + sizeof name + 1, &ip, 4);
    m += 56;          // its IPv4 address
    m[0] = 80; m[2] = 5; m[3] = 0x0c; m[4] = 0xa4;
    memcpy(m + 8, &flags, 2);
    m[12] = 1; m[16] = 32; m[18] = 24;
    memcpy(m + 24, data, 8);
    const uint32_t three[3] = {mask, ip, brd};
    for (int i = 0; i < 3; i++) {
        uint8_t *sa = m + 32 + 16 * i;
        sa[0] = 16; sa[1] = G_AF_INET;
        memcpy(sa + 4, &three[i], 4);
    }
    return IFL_SIZE;
}
static void ov_sysctl(SarCpu *c) {
    const int32_t *mib = arg_p(c, 0);
    uint64_t n = arg_x(c, 1), *oldlen = arg_p(c, 3);
    uint8_t *old = arg_p(c, 2);
    int32_t m[6] = {0};
    if (mib) memcpy(m, mib, (n > 6 ? 6 : (size_t)n) * sizeof m[0]);
    if (n != 6 || m[0] != 4 || m[1] != 17 || m[4] != 5 || (m[3] && m[3] != G_AF_INET) || !oldlen) {
        sfmp_trace("net: sysctl {%d, %d, %d, %d, %d, %d} (%llu names) is not answered [caller %#llx]", m[0], m[1], m[2], m[3],
                   m[4], m[5], (unsigned long long)n, (unsigned long long)c->x[30]);
        fail(c, G_EOPNOTSUPP);
        return;
    }
    uint8_t list[IFL_SIZE];
    size_t size = iflist(list);
    if (old && *oldlen < size) {
        sfmp_trace("net: sysctl interface list: room %llu of %u", (unsigned long long)*oldlen, (unsigned)size);
        fail(c, G_ENOMEM);
        return;
    }
    if (old) {
        memcpy(old, list, size);
        sfmp_trace("net: sysctl interface list: wl0 %u.%u.%u.%u (getifaddrs) [caller %#llx]", list[56 + 52], list[56 + 53],
                   list[56 + 54], list[56 + 55], (unsigned long long)c->x[30]);
    }
    *oldlen = size;
    ret_x(c, 0);
}
// the C library's read / write / close / fcntl, and its descriptor translation: the mod's sockets, or the SDK's files
static void ov_libc_close(SarCpu *c) { if (fd_mine((int)arg_x(c, 0))) close_fd(c, (int)arg_x(c, 0)); else ret_x(c, g_api->call_original(c)); }
static void ov_libc_read(SarCpu *c) { if (fd_mine((int)arg_x(c, 0))) ov_read(c); else ret_x(c, g_api->call_original(c)); }
static void ov_libc_write(SarCpu *c) { if (fd_mine((int)arg_x(c, 0))) ov_write(c); else ret_x(c, g_api->call_original(c)); }
static void ov_libc_fcntl(SarCpu *c) { if (fd_mine((int)arg_x(c, 0))) ov_fcntl(c); else ret_x(c, g_api->call_original(c)); }
static void ov_translate_fd(SarCpu *c) { if (!fd_mine((int)arg_x(c, 0))) ret_x(c, g_api->call_original(c)); }

// ---- nifm: connected, at the host's address ---------------------------------------------------------------------------
static uint32_t host_ipv4(void) {   // network order; a UDP socket "connected" to a public address sends nothing
    static atomic_uint cached;
    uint32_t ip = atomic_load(&cached);
    if (ip) return ip;
    ip = htonl(0x7f000001);
    HSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != H_NONE) {
        struct sockaddr_in a;
        HLen alen = sizeof a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(53);
        a.sin_addr.s_addr = htonl(0x08080808);
        if (connect(s, (const struct sockaddr *)&a, sizeof a) == 0 && getsockname(s, (struct sockaddr *)&a, &alen) == 0 &&
            a.sin_addr.s_addr)
            ip = a.sin_addr.s_addr;
        h_close(s);
    }
    atomic_store(&cached, ip);
    return ip;
}
static void ov_true(SarCpu *c) { ret_x(c, 1); }
static void ov_zero(SarCpu *c) { ret_x(c, 0); }
static void ov_nothing(SarCpu *c) { (void)c; }
static void ov_nifm_ip(SarCpu *c) {   // GetCurrentPrimaryIpAddress(in_addr *)
    uint32_t ip = host_ipv4();
    if (g_cfg.verbose) {
        static atomic_uint shown;
        if (atomic_fetch_add(&shown, 1) < 8)
            sfmp_trace("net: GetCurrentPrimaryIpAddress [caller %#llx]", (unsigned long long)c->x[30]);
    }
    if (arg_x(c, 0)) memcpy(arg_p(c, 0), &ip, 4);
    ret_x(c, 0);
}
static void ov_nifm_ipconfig(SarCpu *c) {   // GetCurrentIpConfigInfo(address, mask, gateway, dns 1, dns 2)
    uint32_t ip = host_ipv4(), mask = htonl(0xffffff00), gw = (ip & mask) | htonl(1), none = 0;
    if (arg_x(c, 0)) memcpy(arg_p(c, 0), &ip, 4);
    if (arg_x(c, 1)) memcpy(arg_p(c, 1), &mask, 4);
    if (arg_x(c, 2)) memcpy(arg_p(c, 2), &gw, 4);
    if (arg_x(c, 3)) memcpy(arg_p(c, 3), &gw, 4);
    if (arg_x(c, 4)) memcpy(arg_p(c, 4), &none, 4);
    ret_x(c, 0);
}

// ---- install --------------------------------------------------------------------------------------------------------
#define S "_ZN2nn6socket"
static const struct { const char *name; SarGuestFn fn; } kNet[] = {
    {"socket", ov_socket}, {"nnsocketSocket", ov_socket}, {S "6SocketEiii", ov_socket},
    {S "6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", ov_socket},
    {S "12SocketExemptEiii", ov_socket}, {S "12SocketExemptENS0_6FamilyENS0_4TypeENS0_8ProtocolE", ov_socket},
    {"close", ov_libc_close}, {"nnsocketClose", ov_close}, {S "5CloseEi", ov_close},
    {"bind", ov_bind}, {"nnsocketBind", ov_bind}, {S "4BindEiPK8sockaddrj", ov_bind}, {S "4BindEiPKNS0_8SockAddrEj", ov_bind},
    {"connect", ov_connect}, {"nnsocketConnect", ov_connect}, {S "7ConnectEiPK8sockaddrj", ov_connect},
    {S "7ConnectEiPKNS0_8SockAddrEj", ov_connect},
    {"listen", ov_listen}, {"nnsocketListen", ov_listen}, {S "6ListenEii", ov_listen},
    {"accept", ov_accept}, {"nnsocketAccept", ov_accept}, {S "6AcceptEiP8sockaddrPj", ov_accept},
    {S "6AcceptEiPNS0_8SockAddrEPj", ov_accept},
    {"getsockname", ov_getsockname}, {"nnsocketGetSockName", ov_getsockname}, {S "11GetSockNameEiP8sockaddrPj", ov_getsockname},
    {S "11GetSockNameEiPNS0_8SockAddrEPj", ov_getsockname},
    {"getpeername", ov_getpeername}, {"nnsocketGetPeerName", ov_getpeername}, {S "11GetPeerNameEiP8sockaddrPj", ov_getpeername},
    {S "11GetPeerNameEiPNS0_8SockAddrEPj", ov_getpeername},
    {"shutdown", ov_shutdown}, {"nnsocketShutdown", ov_shutdown}, {S "8ShutdownEii", ov_shutdown},
    {S "8ShutdownEiNS0_14ShutdownMethodE", ov_shutdown},
    {"recv", ov_recv}, {"nnsocketRecv", ov_recv}, {S "4RecvEiPvmi", ov_recv}, {S "4RecvEiPvmNS0_7MsgFlagE", ov_recv},
    {"send", ov_send}, {"nnsocketSend", ov_send}, {S "4SendEiPKvmi", ov_send}, {S "4SendEiPKvmNS0_7MsgFlagE", ov_send},
    {"recvfrom", ov_recvfrom}, {"nnsocketRecvFrom", ov_recvfrom}, {S "8RecvFromEiPvmiP8sockaddrPj", ov_recvfrom},
    {S "8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", ov_recvfrom},
    {"sendto", ov_sendto}, {"nnsocketSendTo", ov_sendto}, {S "6SendToEiPKvmiPK8sockaddrj", ov_sendto},
    {S "6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj", ov_sendto},
    {"sendmsg", ov_sendmsg}, {"nnsocketSendMsg", ov_sendmsg}, {S "7SendMsgEiPK6msghdri", ov_sendmsg},
    {S "7SendMsgEiPKNS0_6MsgHdrENS0_7MsgFlagE", ov_sendmsg},
    {"recvmsg", ov_recvmsg}, {"nnsocketRecvMsg", ov_recvmsg}, {S "7RecvMsgEiP6msghdri", ov_recvmsg},
    {S "7RecvMsgEiPNS0_6MsgHdrENS0_7MsgFlagE", ov_recvmsg},
    {"read", ov_libc_read}, {"nnsocketRead", ov_read}, {S "4ReadEiPvm", ov_read},
    {"write", ov_libc_write}, {"nnsocketWrite", ov_write}, {S "5WriteEiPKvm", ov_write},
    {"poll", ov_poll}, {"nnsocketPoll", ov_poll}, {S "4PollEP6pollfdmi", ov_poll}, {S "4PollEPNS0_6PollFdEmi", ov_poll},
    {"select", ov_select}, {"nnsocketSelect", ov_select}, {S "6SelectEiP6fd_setS2_S2_P7timeval", ov_select},
    {S "6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE", ov_select},
    {"fcntl", ov_libc_fcntl}, {"nnsocketFcntl", ov_fcntl}, {S "5FcntlEiiz", ov_fcntl}, {S "5FcntlEiNS0_12FcntlCommandEz", ov_fcntl},
    {"setsockopt", ov_setsockopt}, {"nnsocketSetSockOpt", ov_setsockopt}, {S "10SetSockOptEiiiPKvj", ov_setsockopt},
    {S "10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", ov_setsockopt},
    {"getsockopt", ov_getsockopt}, {"nnsocketGetSockOpt", ov_getsockopt}, {S "10GetSockOptEiiiPvPj", ov_getsockopt},
    {S "10GetSockOptEiNS0_5LevelENS0_6OptionEPvPj", ov_getsockopt},
    {"getaddrinfo", ov_getaddrinfo}, {"nnsocketGetAddrInfo", ov_getaddrinfo},
    {S "11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", ov_getaddrinfo}, {S "11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", ov_getaddrinfo},
    {"freeaddrinfo", ov_freeaddrinfo}, {"nnsocketFreeAddrInfo", ov_freeaddrinfo},
    {S "12FreeAddrInfoEP8addrinfo", ov_freeaddrinfo}, {S "12FreeAddrInfoEPNS0_8AddrInfoE", ov_freeaddrinfo},
    {"gethostbyname", ov_gethostbyname}, {"nnsocketGetHostByName", ov_gethostbyname}, {S "13GetHostByNameEPKc", ov_gethostbyname},
    {S "16GetHostEntByNameEPKc", ov_gethostbyname},
    {"getnameinfo", ov_getnameinfo}, {"nnsocketGetNameInfo", ov_getnameinfo}, {S "11GetNameInfoEPK8sockaddrjPcjS4_ji", ov_getnameinfo},
    {S "11GetNameInfoEPKNS0_8SockAddrEjPcmS4_mNS0_12NameInfoFlagE", ov_getnameinfo},
    {"nnsocketEventFd", ov_eventfd}, {S "7EventFdEmNS0_12EventFdFlagsE", ov_eventfd},
    {"nnsocketEventFdRead", ov_eventfd_read}, {S "11EventFdReadEiPm", ov_eventfd_read},
    {"nnsocketEventFdWrite", ov_eventfd_write}, {S "12EventFdWriteEim", ov_eventfd_write},
    {"nnsocketGetLastErrno", ov_last_error}, {S "12GetLastErrnoEv", ov_last_error}, {S "12GetLastErrorEv", ov_last_error},
    {"nnsocketSysctl", ov_sysctl}, {S "6SysctlEPimPvPmS2_m", ov_sysctl},
    {"_nnmusl_socket_TranslateNnmuslFileDescriptorOrPassThrough", ov_translate_fd},
    // nifm
    {"_ZN2nn4nifm18IsNetworkAvailableEv", ov_true},
    {"_ZN2nn4nifm24IsNetworkRequestOnHoldEv", ov_zero},
    {"_ZN2nn4nifm20SubmitNetworkRequestEv", ov_nothing},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", ov_nothing},
    {"_ZN2nn4nifm20CancelNetworkRequestEv", ov_nothing},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", ov_zero},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", ov_nifm_ip},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", ov_nifm_ip},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", ov_nifm_ipconfig},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", ov_nifm_ipconfig},
};
#undef S
enum { N_NET = sizeof kNet / sizeof kNet[0] };
static int g_installed;

int netsock_claims(const char *name) {
    if (!g_installed) return 0;
    for (int i = 0; i < N_NET; i++)
        if (!strcmp(kNet[i].name, name)) return 1;
    return 0;
}
int netsock_count(void) { return N_NET; }
const char *netsock_name(int i) { return i >= 0 && i < N_NET ? kNet[i].name : NULL; }

int netsock_install(void) {
#ifdef _WIN32
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d) != 0) {
        sfmp_log("net: Winsock did not start: no network");
        return -1;
    }
#endif
    lock();
    for (int i = 0; i < FD_SLOTS; i++) {   // a second install (the tests): nothing left open
        if (g_fds[i].kind != K_FREE) h_close(g_fds[i].s);
        g_fds[i].kind = K_FREE;
    }
    unlock();
    atomic_store(&g_resolved, 0);
    int n = 0;
    for (int i = 0; i < N_NET; i++) {
        if (g_api->override_symbol(kNet[i].name, prof_wrap(kNet[i].name, NULL, kNet[i].fn))) n++;
        else sfmp_trace("net: %s not overridden (the runtime refused it)", kNet[i].name);
    }
    g_installed = 1;
    uint32_t ip = host_ipv4();
    const uint8_t *b = (const uint8_t *)&ip;
    sfmp_log("net: %d of %d socket and nifm functions answered by the mod, host address %u.%u.%u.%u", n, N_NET, b[0], b[1],
             b[2], b[3]);
    return n;
}
#ifdef SFMP_TESTING
void netsock_test_reset(void) { g_installed = 0; }
#endif
