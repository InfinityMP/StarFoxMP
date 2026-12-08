// Online mode: the game's own NPLN client, sent to a StarFoxMP lobby instead of the console maker's servers.
//
// Star Fox runs the same NPLN stack as MKW (gRPC over TLS with its own OpenSSL, libjuice ICE for P2P; see
// docs/RE-STARFOX-2.0.0.md), so this is MKWMP's npln.c recipe, much smaller: SpaceAnimalsRecomp recompiles the SDK and
// runs its sockets on the host (net_enable), so StarFoxMP does no socket I/O of its own. It only
//   - turns the runtime's network on (SAR_NET_OUTBOUND | SAR_NET_NIFM_UP),
//   - answers the network service account: available, an id derived from the player's name, and the lobby ticket as
//     the id token (the NPLN sign-in's credential, which the lobby verifies as MKWMP's does),
//   - answers the network clock task and the environment ("lp1"),
//   - hands the game's OpenSSL the lobby's CA as the only trusted root (nn::ssl::BuiltInManager),
//   - sends every NPLN name the game looks up to the lobby, and refuses the console maker's and the studio's other
//     names (hostmap.c),
//   - keeps the error applet (which the runtime lacks) from being shown, and logs what it would have said.
#include "sfmp.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the lobby's CA ------------------------------------------------------------------------------------------------
static unsigned char *g_ca;
static size_t g_ca_len;

// PEM -> DER (the first certificate), or the file as it is when it is already DER.
static int load_ca(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    static unsigned char buf[16384];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    const char *begin = n ? strstr((const char *)buf, "-----BEGIN CERTIFICATE-----") : NULL;
    if (n < sizeof buf) buf[n] = 0;
    if (!begin) {   // DER
        g_ca = malloc(n);
        if (!g_ca) return 0;
        memcpy(g_ca, buf, n);
        g_ca_len = n;
        return n > 0;
    }
    begin += 27;
    const char *end = strstr(begin, "-----END CERTIFICATE-----");
    if (!end) return 0;
    g_ca = malloc((size_t)(end - begin));
    if (!g_ca) return 0;
    uint32_t acc = 0;
    int bits = 0;
    size_t out = 0;
    for (const char *p = begin; p < end; p++) {
        int v;
        if (*p >= 'A' && *p <= 'Z') v = *p - 'A';
        else if (*p >= 'a' && *p <= 'z') v = *p - 'a' + 26;
        else if (*p >= '0' && *p <= '9') v = *p - '0' + 52;
        else if (*p == '+') v = 62;
        else if (*p == '/') v = 63;
        else continue;   // '=', newlines
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; g_ca[out++] = (unsigned char)(acc >> bits); }
    }
    g_ca_len = out;
    return out > 0;
}

// ---- the account -------------------------------------------------------------------------------------------------
// FNV-1a 64 of "starfoxmp-user/<lowercase name>": stable per name, never 0. The lobby derives the same id from the
// ticket's name, so friends see one id.
static uint64_t account_id(void) {
    uint64_t h = 0xcbf29ce484222325ull;
    const char *prefix = "starfoxmp-user/";
    for (const char *p = prefix; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
    for (const char *p = g_cfg.name[0] ? g_cfg.name : "player"; *p; p++)
        h = (h ^ (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 0x100000001b3ull;
    return h ? h : 1;
}
// Without a ticket (development against a local lobby with require_ticket off): MKWMP's two local tokens, which its
// lobby signs in as local users 1 and 2 (rust/lobby/src/users.rs SECOND_LOCAL_TOKEN), one per instance.
static const char kDevToken1[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJta3dtcC1sb2NhbCIsImlzcyI6Im1rd21wIn0.";
static const char kDevToken2[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJta3dtcC1sb2NhbC0yIiwiaXNzIjoibWt3bXAifQ.";
static void dev_token(char *out, size_t cap) { snprintf(out, cap, "%s", g_cfg.slot == 2 ? kDevToken2 : kDevToken1); }

static void ov_ok(SarCpu *c) { ret_x(c, 0); }
static void ov_nsa_get_id(SarCpu *c) {
    uint64_t *o = arg_p(c, 0);
    if (o) *o = account_id();
    ret_x(c, 0);
}
// The player's own nn::friends::Profile (GetProfileList's output at sign-in): the friend service does not fill it, so
// the game's Profile::IsValid / GetAccountId on it answer the account. The game takes its own user (type 8, the
// account id) from it, which the ONLINE LOBBY menu's net.is_lobby_owner needs; other profiles go to the original.
static atomic_ullong g_own_profile;
static void ov_get_profile_list(SarCpu *c) {
    uint64_t profiles = arg_x(c, 1);
    if (profiles) atomic_store(&g_own_profile, profiles);
    ret_x(c, 0);
}
static void ov_profile_is_valid(SarCpu *c) {
    uint64_t self = arg_x(c, 0);
    if (self && self == atomic_load(&g_own_profile)) { ret_x(c, 1); return; }
    ret_x(c, g_api->call_original(c));
}
static void ov_profile_account_id(SarCpu *c) {
    uint64_t self = arg_x(c, 0);
    if (self && self == atomic_load(&g_own_profile)) { ret_x(c, account_id()); return; }
    ret_x(c, g_api->call_original(c));
}
static void ov_nsa_load_token(SarCpu *c) {
    uint64_t *out_len = arg_p(c, 0);
    char *buf = arg_p(c, 1);
    uint64_t cap = arg_x(c, 2);
    char dev[128];
    seat_ticket_wait(30000);   // a gamertag's seat: its ticket (at once without a seat server)
    const char *token = g_cfg.ticket;
    if (!token[0]) { dev_token(dev, sizeof dev); token = dev; }
    size_t len = strlen(token);
    if (buf && cap >= len) {
        memcpy(buf, token, len);
        if (out_len) *out_len = len;
    } else if (out_len) {
        *out_len = 0;
    }
    sfmp_log("online: account token %s (%u bytes)", g_cfg.ticket[0] ? "is the lobby ticket" : "is a dev token",
             (unsigned)len);
    ret_x(c, 0);
}
// nn::account::AsyncContext and nn::time's clock task: a SystemEvent created already signalled, as MKWMP does.
static uint64_t g_create_event, g_signal_event, g_destroy_event;
static uint64_t signalled_event(SarCpu *c, uint64_t event) {
    if (!event || !g_create_event || !g_signal_event) return (uint64_t)-1;
    uint64_t r = g_api->call(c, g_create_event, 3, event, (uint64_t)0, (uint64_t)1);
    if (!r) g_api->call(c, g_signal_event, 1, event);
    return r;
}
static void ov_nsa_async_event(SarCpu *c) { ret_x(c, signalled_event(c, arg_x(c, 1))); }
// nn::friends: sign-in asks the profile of the player's own account (GetProfileList) and waits on the context's
// event; the runtime's friend:u stub hands out no event, so the wait would never end. The profile is left as it is
// (its readers check Profile::IsValid); the context answers as the account one does.
static void ov_play_history_key(SarCpu *c) {
    void *key = arg_p(c, 0);
    if (key) memset(key, 0, 0x40);   // nn::friends::PlayHistoryRegistrationKey; the game keeps 0x50 bytes for it
    ret_x(c, 0);
}
// Notification events the game polls every frame once signed in (vonline_update): the runtime's friend:u stub
// hands out handle 0 and the SDK's TryWaitSystemEvent retries an invalid handle forever (the sim thread spun until
// the watchdog aborted). The mod hands out its own events, created once and never signalled: nothing to pop.
enum { EV_FRIENDS_QUEUE, EV_FRIEND_INVITE, EV_PURCHASED, EV_STREAMPLAY, EV_COUNT };
static _Alignas(16) unsigned char g_quiet_events[EV_COUNT][64];
static atomic_int g_quiet_made[EV_COUNT];   // 0 not yet, 1 being made, 2 made
static uint64_t quiet_event(SarCpu *c, int which) {
    uint64_t ev = (uint64_t)(uintptr_t)g_quiet_events[which];
    int expect = 0;
    if (atomic_compare_exchange_strong(&g_quiet_made[which], &expect, 1)) {
        if (g_create_event) g_api->call(c, g_create_event, 3, ev, (uint64_t)0, (uint64_t)1);
        atomic_store(&g_quiet_made[which], 2);
    }
    while (atomic_load(&g_quiet_made[which]) != 2) {}
    return ev;
}
static void ov_friends_queue_event(SarCpu *c) { ret_x(c, quiet_event(c, EV_FRIENDS_QUEUE)); }
// Invitations (invite.c carries them through the seat server). The game polls the event each frame from its own
// thread, so it is raised here while one waits, and cleared (manual clear) once the queue is empty.
static _Alignas(16) unsigned char g_own_uid[16];
static atomic_int g_has_uid;
static uint64_t g_clear_event;
static void ov_friend_invite_event(SarCpu *c) {
    uint64_t ev = quiet_event(c, EV_FRIEND_INVITE);
    if (invite_pending() && g_signal_event) g_api->call(c, g_signal_event, 1, ev);
    ret_x(c, ev);
}
// TryPopFriendInvitationNotificationInfo(Uid *out, size_t *out_size, void *buf, size_t cap) -> bool
static void ov_friend_invite_pop(SarCpu *c) {
    unsigned char *uid = arg_p(c, 0), *buf = arg_p(c, 2);
    uint64_t *out_size = arg_p(c, 1);
    uint64_t cap = arg_x(c, 3);
    unsigned char data[INVITE_DATA_MAX];
    size_t len = buf && cap ? invite_pop(data, sizeof data) : 0;
    if (!len) {
        if (g_clear_event) g_api->call(c, g_clear_event, 1, quiet_event(c, EV_FRIEND_INVITE));
        ret_x(c, 0);
        return;
    }
    if (len > cap) len = (size_t)cap;
    memcpy(buf, data, len);
    if (out_size) *out_size = len;
    if (uid && atomic_load(&g_has_uid)) memcpy(uid, g_own_uid, 16);
    sfmp_log("invite: handed to the game (%zu bytes)", len);
    if (!invite_pending() && g_clear_event) g_api->call(c, g_clear_event, 1, quiet_event(c, EV_FRIEND_INVITE));
    ret_x(c, 1);
}
// StartFriendInvitation(uid, count, desc, appdata, size): the system's friend picker; the mod invites every friend.
static void ov_start_friend_invite(SarCpu *c) {
    invite_send(arg_p(c, 3), (size_t)arg_x(c, 4));
    ret_x(c, 0);
}
// StartSendingFriendInvitation(uid, ids, n, desc, appdata, size): given friends; the mod invites every friend.
static void ov_send_friend_invite(SarCpu *c) {
    invite_send(arg_p(c, 4), (size_t)arg_x(c, 5));
    ret_x(c, 0);
}
static void ov_purchased_event(SarCpu *c) { ret_x(c, quiet_event(c, EV_PURCHASED)); }
static void ov_streamplay_event(SarCpu *c) { ret_x(c, quiet_event(c, EV_STREAMPLAY)); }
// NotificationQueue::Pop: nothing queued (0x279, what the SDK answers for a queue it has not set up)
static void ov_friends_queue_pop(SarCpu *c) { ret_x(c, 0x279); }
static void ov_false(SarCpu *c) { ret_x(c, 0); }     // TryPop.../Pop...Info: bool, nothing there
static void ov_void(SarCpu *c) { (void)c; }
// nn::aoc::GetAddOnContentListChangedEvent(nn::os::SystemEvent *): the same, into the caller's object
static void ov_aoc_event(SarCpu *c) {
    uint64_t ev = arg_x(c, 0);
    if (ev && g_create_event) g_api->call(c, g_create_event, 3, ev, (uint64_t)0, (uint64_t)1);
}

static void ov_clock_init(SarCpu *c) { ret_x(c, signalled_event(c, arg_x(c, 0))); }   // the event is at offset 0
static void ov_clock_event(SarCpu *c) { (void)c; }                                      // x0 already points to it
static void ov_clock_destroy(SarCpu *c) {
    uint64_t task = arg_x(c, 0);
    if (task && g_destroy_event) g_api->call(c, g_destroy_event, 1, task);
}
static void ov_nsd_env_id(SarCpu *c) {
    char *out = arg_p(c, 0);
    if (out) { memset(out, 0, 8); memcpy(out, "lp1", 3); }
    ret_x(c, 0);
}
static void ov_nickname(SarCpu *c) {
    if (!g_cfg.name[0]) { ret_x(c, g_api->call_original(c)); return; }   // the runtime's profile name
    char *out = arg_p(c, 0);
    if (out) { memset(out, 0, 33); snprintf(out, 33, "%s", g_cfg.name); }
    ret_x(c, 0);
}

// ---- TLS trust ---------------------------------------------------------------------------------------------------
typedef struct {
    uint32_t id, status, size, pad;
    uint64_t data;   // a guest pointer to the DER bytes
} CertInfo;   // nn::ssl::BuiltInCertificateInfo, as MKWMP's GCertificateInfo
_Static_assert(sizeof(CertInfo) == 24, "console BuiltInCertificateInfo ABI");
static void ov_ssl_init(SarCpu *c) { ret_x(c, 0); }
static void ov_ssl_cert_bufsize(SarCpu *c) {
    uint32_t *out = arg_p(c, 0);
    if (out) *out = (uint32_t)(sizeof(CertInfo) + g_ca_len);
    ret_x(c, 0);
}
static void ov_ssl_certificates(SarCpu *c) {
    uint64_t *out = arg_p(c, 0);
    CertInfo *info = arg_p(c, 1);
    const uint32_t *ids = arg_p(c, 3);
    if (!g_ca || !out || !info || arg_x(c, 2) < sizeof *info + g_ca_len) { ret_x(c, (uint64_t)-1); return; }
    memset(info, 0, sizeof *info);
    info->id = ids ? ids[0] : 0;
    info->size = (uint32_t)g_ca_len;
    info->data = (uint64_t)(uintptr_t)(info + 1);
    memcpy(info + 1, g_ca, g_ca_len);
    *out = (uint64_t)(uintptr_t)info;
    ret_x(c, 0);
}

// ---- names -------------------------------------------------------------------------------------------------------
// getaddrinfo(node, service, hints, res): the lobby's name for NPLN names, a failure for the console maker's other
// names, the rest as asked. The SDK then resolves and connects through the runtime's real sockets. The port is the
// game's own (443) for NPLN: the lobby listens on g_cfg.port, so the service is rewritten too.
static char g_port_str[8];
static atomic_int g_lobby_fixed;   // the game looked an NPLN name up: the lobby stays what it got

int online_set_lobby(const char *host, uint16_t port) {
    if (!host || !*host || strlen(host) >= sizeof g_cfg.server || atomic_load(&g_lobby_fixed)) return 0;
    snprintf(g_cfg.server, sizeof g_cfg.server, "%s", host);
    if (port) {
        g_cfg.port = port;
        snprintf(g_port_str, sizeof g_port_str, "%u", (unsigned)port);
    }
    return 1;
}

// The runtime's resolver gives IPv4 answers in host byte order (127.0.0.1:8905 came back as 1.0.0.127:51490). For the
// lobby the mod knows the right answer, so it writes it, in network order, into every IPv4 result. The guest's
// addrinfo (FreeBSD layout, 64-bit): flags 0, family 4, socktype 8, protocol 0xc, addrlen 0x10, canonname 0x18,
// addr 0x20, next 0x28; its sockaddr_in: len 0, family 1, port 2 (big-endian), address 4 (big-endian).
// The runtime's socket gaps the mod fills (SpaceAnimalsRecomp before net-fixes): SFMP_NET_FIXES=0 turns them off to
// test a runtime that has them fixed.
static int g_net_fixes = 1;
static void fix_lobby_addrs(uint64_t ai) {
    if (!g_net_fixes) return;
    unsigned a, b, c3, d;
    if (sscanf(g_cfg.server, "%u.%u.%u.%u", &a, &b, &c3, &d) != 4 || (a | b | c3 | d) > 255) return;   // a name: left as is
    for (int n = 0; ai && n < 16; n++) {
        const unsigned char *p = (const unsigned char *)(uintptr_t)ai;
        int32_t family;
        uint64_t sa, next;
        memcpy(&family, p + 4, 4);
        memcpy(&sa, p + 0x20, 8);
        memcpy(&next, p + 0x28, 8);
        if (family == 2 && sa) {
            unsigned char *s = (unsigned char *)(uintptr_t)sa;
            s[2] = (unsigned char)(g_cfg.port >> 8); s[3] = (unsigned char)g_cfg.port;
            s[4] = (unsigned char)a; s[5] = (unsigned char)b; s[6] = (unsigned char)c3; s[7] = (unsigned char)d;
        }
        ai = next;
    }
}

static void getaddrinfo_common(SarCpu *c, const char *label) {
    const char *node = arg_p(c, 0);
    HostKind kind = hostmap_classify(node);
    char shown[128];
    snprintf(shown, sizeof shown, "%s", node ? node : "(null)");
    if (kind == HOST_VENDOR) {
        sfmp_log("online: %s \"%s\" refused (not a StarFoxMP server)", label, shown);
        ret_x(c, (uint64_t)8);   // EAI_NONAME, the BSD value the SDK uses
        return;
    }
    if (kind == HOST_NPLN) {
        atomic_store(&g_lobby_fixed, 1);
        // The strings must be in guest memory: the SDK hands them to the runtime's resolver service, which copies
        // from the guest's address space only (strings in this library arrive empty: "getaddrinfo(, ) failed").
        // They go on the guest thread's own stack, in a block below sp that the call keeps for the duration.
        uint64_t old_sp = c->sp;
        uint64_t block = (old_sp - 512) & ~(uint64_t)15;
        char *node_g = (char *)(uintptr_t)block, *serv_g = node_g + 256;
        snprintf(node_g, 256, "%s", g_cfg.server);
        snprintf(serv_g, 16, "%s", g_port_str);
        c->sp = block;
        c->x[0] = block;
        c->x[1] = block + 256;
        sfmp_trace("online: %s \"%s\" -> %s:%s", label, shown, g_cfg.server, g_port_str);
        uint64_t res_out = arg_x(c, 3);   // struct addrinfo **res (read first: the call gives x0 back)
        uint64_t r = g_api->call_original(c);
        c->sp = old_sp;
        if (r == 0 && res_out) fix_lobby_addrs(*(uint64_t *)(uintptr_t)res_out);
        ret_x(c, r);
        return;
    }
    ret_x(c, g_api->call_original(c));
}
// Sockets: the game's gRPC opens IPv6 sockets (AF_INET6 = 28 on the console) and connects to IPv4 addresses mapped into
// IPv6. The runtime's real network is IPv4 only (an IPv6 socket stays inside the game), so the lobby never sees the
// connection. gRPC probes IPv6 first and falls back to IPv4 when that socket cannot be made: refuse IPv6 sockets.
enum { NN_AF_INET6 = 28 };
static void ov_socket(SarCpu *c) {
    if ((int)arg_x(c, 0) == NN_AF_INET6) {
        static int said;
        if (!said++) sfmp_log("online: IPv6 sockets refused (the runtime's network is IPv4): gRPC uses IPv4");
        ret_x(c, (uint64_t)(int64_t)-1);
        return;
    }
    ret_x(c, g_api->call_original(c));
}
// Socket options: gRPC sets TCP_NODELAY and reads it back to check (grpc_set_socket_low_latency). The runtime makes
// the host socket only at connect, so the read-back does not return what was set, and gRPC drops the socket before it
// connects. The mod remembers int options per socket and answers the read-back with them.
enum { OPT_SLOTS = 64 };
static struct { int fd, level, opt, val, used; } g_opts[OPT_SLOTS];
static atomic_flag g_opts_lock = ATOMIC_FLAG_INIT;
static void opts_lock(void) { while (atomic_flag_test_and_set(&g_opts_lock)) {} }
static void opts_unlock(void) { atomic_flag_clear(&g_opts_lock); }

// nnsocketSetSockOpt(fd, level, option, const void *value, socklen_t len)
static void ov_setsockopt(SarCpu *c) {
    // the arguments are read first: the call gives x0 back as its result
    int fd = (int)arg_x(c, 0), level = (int)arg_x(c, 1), opt = (int)arg_x(c, 2), free_slot = -1;
    const int *v = (const int *)arg_p(c, 3);
    uint64_t vlen = arg_x(c, 4);
    uint64_t r = g_api->call_original(c);
    if ((int64_t)r == 0 && v && vlen >= sizeof(int)) {
        opts_lock();
        int i;
        for (i = 0; i < OPT_SLOTS; i++) {
            if (g_opts[i].used && g_opts[i].fd == fd && g_opts[i].level == level && g_opts[i].opt == opt) break;
            if (!g_opts[i].used && free_slot < 0) free_slot = i;
        }
        if (i == OPT_SLOTS) i = free_slot >= 0 ? free_slot : (fd & (OPT_SLOTS - 1));
        g_opts[i].fd = fd; g_opts[i].level = level; g_opts[i].opt = opt; g_opts[i].val = *v; g_opts[i].used = 1;
        opts_unlock();
    }
    ret_x(c, r);
}
// nnsocketGetSockOpt(fd, level, option, void *value, socklen_t *len)
static void ov_getsockopt(SarCpu *c) {
    int fd = (int)arg_x(c, 0), level = (int)arg_x(c, 1), opt = (int)arg_x(c, 2);
    int *v = (int *)arg_p(c, 3);
    uint32_t *len = (uint32_t *)arg_p(c, 4);
    uint64_t r = g_api->call_original(c);
    if (v && len && *len >= sizeof(int)) {
        opts_lock();
        for (int i = 0; i < OPT_SLOTS; i++)
            if (g_opts[i].used && g_opts[i].fd == fd && g_opts[i].level == level && g_opts[i].opt == opt) {
                *v = g_opts[i].val;
                *len = sizeof(int);
                r = 0;
                break;
            }
        opts_unlock();
    }
    ret_x(c, r);
}
// a closed socket's options go with it (its number is given out again)
static void ov_close(SarCpu *c) {
    int fd = (int)arg_x(c, 0);
    opts_lock();
    for (int i = 0; i < OPT_SLOTS; i++) if (g_opts[i].used && g_opts[i].fd == fd) g_opts[i].used = 0;
    opts_unlock();
    ret_x(c, g_api->call_original(c));
}
// sendmsg / recvmsg: gRPC writes with sendmsg and reads with recvmsg; the runtime does not carry them (bsd command 30
// went unanswered, then gRPC shut the socket). The mod does them with the SDK's send and recv, which it does carry.
// The guest's msghdr (FreeBSD, 64-bit): name 0, namelen 8, iov 0x10, iovlen 0x18 (int), control 0x20,
// controllen 0x28, flags 0x2c; an iovec is {base, len}.
static uint64_t g_send_fn, g_recv_fn, g_errno_fn, g_errno_loc_fn;
// A failed send or recv: the socket errno goes to the C library's errno too, as the SDK's own SendMsg/RecvMsg do
// (gRPC reads errno through __errno_location; a stale one there made it close the socket at EAGAIN).
static int pass_errno(SarCpu *c) {
    int err = g_errno_fn ? (int)g_api->call(c, g_errno_fn, 0) : 0;
    uint64_t loc = g_errno_loc_fn ? g_api->call(c, g_errno_loc_fn, 0) : 0;
    if (loc && err) {
        int libc = err;   // the socket layer numbers errors as BSD does; the C library as Linux does (EAGAIN 35 -> 11)
        switch (err) {
        case 35: libc = 11; break;    // EAGAIN / EWOULDBLOCK
        case 36: libc = 115; break;   // EINPROGRESS
        case 37: libc = 114; break;   // EALREADY
        case 54: libc = 104; break;   // ECONNRESET
        case 57: libc = 107; break;   // ENOTCONN
        case 60: libc = 110; break;   // ETIMEDOUT
        case 61: libc = 111; break;   // ECONNREFUSED
        case 32: libc = 32; break;    // EPIPE
        }
        static int said;
        if (!said++) sfmp_log("online: errno %d (socket) -> %d (C library), was %d", err, libc, *(int *)(uintptr_t)loc);
        *(int *)(uintptr_t)loc = libc;
    }
    return err;
}
static int msg_iov(uint64_t msg, uint64_t *iov) {
    const unsigned char *m = (const unsigned char *)(uintptr_t)msg;
    int32_t n;
    memcpy(iov, m + 0x10, 8);
    memcpy(&n, m + 0x18, 4);
    return *iov ? n : 0;
}
// nnsocketSendMsg(fd, const msghdr *msg, flags): each piece in turn; a short or failed write ends it
static void ov_sendmsg(SarCpu *c) {
    uint64_t fd = arg_x(c, 0), msg = arg_x(c, 1), flags = arg_x(c, 2), iov;
    if (!g_send_fn || !msg) { ret_x(c, g_api->call_original(c)); return; }
    int n = msg_iov(msg, &iov);
    int64_t total = 0;
    for (int i = 0; i < n; i++) {
        uint64_t base, len;
        memcpy(&base, (const void *)(uintptr_t)(iov + 16 * (uint64_t)i), 8);
        memcpy(&len, (const void *)(uintptr_t)(iov + 16 * (uint64_t)i + 8), 8);
        if (!len) continue;
        int64_t r = (int64_t)g_api->call(c, g_send_fn, 4, fd, base, len, flags);
        const unsigned char *b = (const unsigned char *)(uintptr_t)base;
        sfmp_trace("online: sendmsg fd %d piece %d/%d: %llu bytes [%02x %02x %02x %02x %02x %02x] -> %lld", (int)fd, i, n,
                   (unsigned long long)len, b[0], len > 1 ? b[1] : 0, len > 2 ? b[2] : 0, len > 3 ? b[3] : 0,
                   len > 4 ? b[4] : 0, len > 5 ? b[5] : 0, (long long)r);
        if (r < 0) { if (!total) { total = r; pass_errno(c); } break; }
        total += r;
        if ((uint64_t)r < len) break;
    }
    ret_x(c, (uint64_t)total);
}
// nnsocketRecvMsg(fd, msghdr *msg, flags): into the first piece with room (a short read, as a stream socket may give)
static void ov_recvmsg(SarCpu *c) {
    uint64_t fd = arg_x(c, 0), msg = arg_x(c, 1), flags = arg_x(c, 2), iov;
    if (!g_recv_fn || !msg) { ret_x(c, g_api->call_original(c)); return; }
    int n = msg_iov(msg, &iov);
    for (int i = 0; i < n; i++) {
        uint64_t base, len;
        memcpy(&base, (const void *)(uintptr_t)(iov + 16 * (uint64_t)i), 8);
        memcpy(&len, (const void *)(uintptr_t)(iov + 16 * (uint64_t)i + 8), 8);
        if (!len) continue;
        // gRPC's sockets are non-blocking (fcntl O_NONBLOCK), but the runtime makes the host socket at connect and
        // loses that: a read with nothing waiting blocked until the server gave up. MSG_DONTWAIT (0x80) keeps it
        // non-blocking: nothing waiting gives EAGAIN, and gRPC polls.
        int64_t r = (int64_t)g_api->call(c, g_recv_fn, 4, fd, base, len, flags | 0x80);
        int err = r < 0 ? pass_errno(c) : 0;
        sfmp_trace("online: recvmsg fd %d piece %d/%d: room %llu flags %#llx -> %lld (errno %d)", (int)fd, i, n,
                   (unsigned long long)len, (unsigned long long)flags, (long long)r, err);
        if (r >= 0) {   // no source address, no control data
            unsigned char *m = (unsigned char *)(uintptr_t)msg;
            memset(m + 8, 0, 4);
            memset(m + 0x28, 0, 4);
            memset(m + 0x2c, 0, 4);
        }
        ret_x(c, (uint64_t)r);
        return;
    }
    ret_x(c, 0);
}
// nnsocketPoll(pollfd *fds, nfds, timeout): traced for the lobby's sockets (a pollfd is {int fd; short events, revents})
static void ov_poll(SarCpu *c) {
    uint64_t fds = arg_x(c, 0), nfds = arg_x(c, 1), lr = c->x[30];
    int64_t timeout = (int64_t)(int32_t)arg_x(c, 2);
    int64_t r = (int64_t)(int32_t)g_api->call_original(c);
    if (g_cfg.verbose && fds && nfds && nfds <= 16 && lr != 0x710fe2ef40) {   // not the game's 60 Hz socket-pair poll
        char line[512];
        int o = snprintf(line, sizeof line, "online: poll(%llu, %lld ms) -> %lld:", (unsigned long long)nfds,
                         (long long)timeout, (long long)r);
        for (uint64_t i = 0; i < nfds && o < (int)sizeof line - 40; i++) {
            const unsigned char *p = (const unsigned char *)(uintptr_t)(fds + 8 * i);
            int32_t fd; int16_t ev, rev;
            memcpy(&fd, p, 4); memcpy(&ev, p + 4, 2); memcpy(&rev, p + 6, 2);
            o += snprintf(line + o, sizeof line - o, " fd %d %#x/%#x", fd, (unsigned)(uint16_t)ev, (unsigned)(uint16_t)rev);
        }
        static atomic_int shown;
        if (atomic_fetch_add(&shown, 1) < 400) sfmp_log("%s [caller %#llx]", line, (unsigned long long)lr);
    }
    ret_x(c, (uint64_t)r);
}
// Clocks, traced (verbose): gRPC times with clock_gettime, the game may make deadlines from the network clock
static void ov_clock_gettime(SarCpu *c) {
    int id = (int)arg_x(c, 0);
    uint64_t ts = arg_x(c, 1);
    uint64_t r = g_api->call_original(c);
    static atomic_int shown[8];
    if (g_cfg.verbose && ts && id >= 0 && id < 8 && atomic_fetch_add(&shown[id], 1) < 6) {
        int64_t s, ns;
        memcpy(&s, (const void *)(uintptr_t)ts, 8); memcpy(&ns, (const void *)(uintptr_t)(ts + 8), 8);
        sfmp_log("online: clock_gettime(%d) -> %lld: %lld.%09lld", id, (long long)(int64_t)r, (long long)s, (long long)ns);
    }
    ret_x(c, r);
}
static void ov_net_clock_get(SarCpu *c) {
    uint64_t out = arg_x(c, 0);
    uint64_t r = g_api->call_original(c);
    static atomic_int shown;
    if (g_cfg.verbose && out && atomic_fetch_add(&shown, 1) < 6) {
        int64_t t; memcpy(&t, (const void *)(uintptr_t)out, 8);
        sfmp_log("online: StandardNetworkSystemClock::GetCurrentTime -> %#llx: %lld", (unsigned long long)r, (long long)t);
    }
    ret_x(c, r);
}
static void ov_net_clock_now(SarCpu *c) {
    uint64_t r = g_api->call_original(c);
    static atomic_int shown;
    if (g_cfg.verbose && atomic_fetch_add(&shown, 1) < 6) sfmp_log("online: StandardNetworkSystemClock::now -> %lld", (long long)(int64_t)r);
    ret_x(c, r);
}
// The game's own logger (game 2.0.0: 0x710f7bf280; x0 level, x1 channel, x2 file, x3 line, the format at [sp+0x10]):
// its level-2 lines never reach the runtime's lm log. In debug mode the mod writes the online ones to its log
// (the format as written: the arguments are not expanded).
#define GAME_LOG_ADDR 0x710f7bf280ull
static int printable_str(const char *s, size_t max) {
    if (!s) return 0;
    for (size_t i = 0; i < max && s[i]; i++)
        if ((unsigned char)s[i] < 0x20 && s[i] != '\n' && s[i] != '\t') return 0;
    return 1;
}
// The arguments follow the format on the stack ([sp+0x18], 8 bytes each). Floats travel in vector registers: "?".
static void format_game_log(char *out, size_t n, const char *fmt, uint64_t args) {
    size_t o = 0;
    int ai = 0;
    for (const char *p = fmt; *p && o + 1 < n;) {
        if (*p != '%') { out[o++] = *p++; continue; }
        if (p[1] == '%') { out[o++] = '%'; p += 2; continue; }
        char spec[24];
        size_t s = 0;
        spec[s++] = *p++;
        while (*p && strchr("-+ #0123456789.", *p) && s < 12) spec[s++] = *p++;
        int wide = 0;
        while (*p && strchr("hlzjtL", *p)) { if (*p != 'h') wide = 1; p++; }   // without l/z/j/t: 32 bits
        char conv = *p ? *p++ : 'd';
        uint64_t v = 0;
        if (!strchr("fFeEgGaA", conv)) {
            if (ai < 16) memcpy(&v, (const void *)(uintptr_t)(args + 8ull * ai), 8);
            ai++;
            if (!wide && conv != 'p' && conv != 's') v = (conv == 'd' || conv == 'i') ? (uint64_t)(int64_t)(int32_t)v : (uint32_t)v;
        }
        char tmp[420];
        spec[s] = 0;
        switch (conv) {
        case 'd': case 'i': strcat(spec, "lld"); snprintf(tmp, sizeof tmp, spec, (long long)v); break;
        case 'u': case 'x': case 'X': case 'o': {
            size_t k = strlen(spec);
            spec[k] = 'l'; spec[k + 1] = 'l'; spec[k + 2] = conv; spec[k + 3] = 0;
            snprintf(tmp, sizeof tmp, spec, (unsigned long long)v);
            break;
        }
        case 'c': snprintf(tmp, sizeof tmp, "%c", (int)(v & 0x7f) >= 0x20 ? (int)(v & 0x7f) : '?'); break;
        case 'p': snprintf(tmp, sizeof tmp, "%#llx", (unsigned long long)v); break;
        case 's': {
            const char *str = (v >= 0x7000000000ull && v < 0x8000000000ull) ? (const char *)(uintptr_t)v : NULL;
            snprintf(tmp, sizeof tmp, "%.400s", str && printable_str(str, 400) ? str : "?");
            break;
        }
        default: snprintf(tmp, sizeof tmp, "?"); break;
        }
        for (const char *t = tmp; *t && o + 1 < n; t++) out[o++] = *t;
    }
    out[o] = 0;
}
static void ov_game_log(SarCpu *c) {
    uint64_t level = arg_x(c, 0);
    const char *chan = arg_p(c, 1), *file = arg_p(c, 2), *line = arg_p(c, 3);
    uint64_t fmt_p = 0;
    if (c->sp) memcpy(&fmt_p, (const void *)(uintptr_t)(c->sp + 0x10), 8);
    const char *fmt = fmt_p ? (const char *)(uintptr_t)fmt_p : NULL;
    static atomic_int raw;
    if (atomic_fetch_add(&raw, 1) < 3)
        sfmp_log("game log raw: x0=%#llx x1=\"%.40s\" x2=\"%.60s\" x3=\"%.12s\" x4=%#llx x5=%#llx [sp+10]=\"%.120s\"",
                 (unsigned long long)level, printable_str(chan, 40) ? chan : "?", printable_str(file, 60) ? file : "?",
                 printable_str(line, 12) ? line : "?", (unsigned long long)c->x[4], (unsigned long long)c->x[5],
                 printable_str(fmt, 120) ? fmt : "?");
    if (printable_str(chan, 64)) {
        static const char *const kChans[] = {"online", "netgameflow", "taskqueue", "npln", "lobby", "net", "frontend", "ui", "menu", "party"};
        for (size_t i = 0; i < sizeof kChans / sizeof kChans[0]; i++)
            if (strstr(chan, kChans[i])) {
                char text[900];
                if (printable_str(fmt, 400)) format_game_log(text, sizeof text, fmt, c->sp + 0x18);
                else snprintf(text, sizeof text, "?");
                const char *base = printable_str(file, 200) ? file : "?";
                for (const char *q = base; *q; q++) if (*q == '\\' || *q == '/') base = q + 1;
                sfmp_log("game[%llu] %.40s %.60s:%.12s: %s", (unsigned long long)level, chan, base,
                         printable_str(line, 12) ? line : "?", text);
                break;
            }
    }
    ret_x(c, g_api->call_original(c));
}
// ---- debug: the game's online state, logged when it changes (game 2.0.0 offsets, from the RE notes)
// The platform object comes from NotificationQueue::Initialize (its uid argument is platform + 0x18350).
static atomic_ullong g_platform;
static void ov_friends_queue_init(SarCpu *c) {
    uint64_t uid = arg_x(c, 1);
    if (uid) {
        atomic_store(&g_platform, uid - 0x18350);
        memcpy(g_own_uid, (const void *)(uintptr_t)uid, 16);
        atomic_store(&g_has_uid, 1);
    }
    ret_x(c, 0);
}
static int guest_ok(uint64_t p) { return p >= 0x7000000000ull && p < 0x8000000000ull && !(p & 3); }
static uint64_t rd64(uint64_t a) { uint64_t v = 0; if (guest_ok(a)) memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static uint32_t rd32(uint64_t a) { uint32_t v = 0; if (guest_ok(a)) memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static uint8_t rd8(uint64_t a) { return guest_ok(a & ~3ull) ? *(const uint8_t *)(uintptr_t)a : 0; }
static uint64_t find_flow(void) {   // mask 0x7113077640, games at 0x7113077648 + i*8, sim = game+0x1af0, flow = sim+0x1606f0
    uint64_t mask = rd64(0x7113077640ull);
    for (int i = 0; i < 64; i++) {
        if (!(mask >> i & 1)) continue;
        uint64_t sim = rd64(rd64(0x7113077648ull + 8ull * i) + 0x1af0);
        for (int up = 0; up < 2 && sim; up++) {
            if (rd64(sim + 0x1604b0)) return rd64(sim + 0x1606f0);
            sim = rd64(sim + 0xa1d058);
        }
    }
    return 0;
}
static void state_frame(SarCpu *c, uint64_t frame, void *user) {
    (void)c; (void)user;
    if (frame % 60) return;
    uint64_t p = atomic_load(&g_platform);
    if (!p) return;
    char line[1000];
    int o = snprintf(line, sizeof line,
                     "state: platform signed_in %u signing_out %u price %u shop %u ab12c %u tasks %d lobby0 %#llx",
                     rd32(p + 0x28), rd32(p + 0x2c), rd32(p + 0x30), rd8(p + 0xab488), rd8(p + 0xab12c),
                     (int)rd32(p + 0x181c8), (unsigned long long)rd64(p + 0x19628));
    {   // the menu's net.is_lobby_owner: my seq in the lobby (lobby0+0xa8) == the leader's (platform+0x1971c, from col/host)
        uint64_t lobby0 = rd64(p + 0x19628);
        o += snprintf(line + o, sizeof line - o, "; owner: leader %d (%d, %u) mine %d self %u/%#llx members %u",
                      (int)rd32(p + 0x1971c), (int)rd32(p + 0x19720), rd8(p + 0x19724),
                      guest_ok(lobby0) ? (int)rd32(lobby0 + 0xa8) : -99, rd32(p + 0x18318),
                      (unsigned long long)rd64(p + 0x18320), rd32(p + 0x198c8));
        uint32_t n = rd32(p + 0x198c8);
        for (uint32_t i = 0; i < n && i < 8 && o < (int)sizeof line - 60; i++)
            o += snprintf(line + o, sizeof line - o, " [%#llx seq %d]", (unsigned long long)rd64(p + 0x198d0 + 0x60ull * i + 0x30),
                          (int)rd32(p + 0x198d0 + 0x60ull * i + 0x5c));
    }
    uint64_t on = rd64(p + 0x10);
    if (guest_ok(on)) {
        o += snprintf(line + o, sizeof line - o, "; online pending %u primary %u", rd8(on + 0x60), rd32(on + 0x154));
        for (int i = 0; i < 6 && o < (int)sizeof line - 60; i++) {
            uint64_t pl = rd64(on + 0xa0 + 8ull * i);
            if (!pl) continue;
            uint32_t type = rd32(pl);
            uint64_t table = rd64(0x71130d30e0ull + 8ull * type);
            o += snprintf(line + o, sizeof line - o, " p%d=%s type %u ready-fn %#llx", i, pl == p ? "self" : "other",
                          type, (unsigned long long)rd64(table + 0x40));
        }
    }
    uint64_t flow = find_flow();
    if (guest_ok(flow))
        o += snprintf(line + o, sizeof line - o, "; flow %u %u retry %llu online-ok %d", rd8(flow + 0x70), rd8(flow + 0x71),
                      (unsigned long long)rd64(flow + 0x38), rd64(flow + 0x10) == on);
    else {
        uint64_t mask = rd64(0x7113077640ull);
        o += snprintf(line + o, sizeof line - o, "; flow none (mask %#llx", (unsigned long long)mask);
        for (int i = 0; i < 64 && o < (int)sizeof line - 120; i++) {
            if (!(mask >> i & 1)) continue;
            uint64_t game = rd64(0x7113077648ull + 8ull * i), sim = rd64(game + 0x1af0);
            o += snprintf(line + o, sizeof line - o, " g%d %#llx sim %#llx online %#llx flow %#llx parent %#llx", i,
                          (unsigned long long)game, (unsigned long long)sim, (unsigned long long)rd64(sim + 0x1604b0),
                          (unsigned long long)rd64(sim + 0x1606f0), (unsigned long long)rd64(sim + 0xa1d058));
        }
        o += snprintf(line + o, sizeof line - o, ")");
    }
    static char last[1000];
    if (strcmp(line, last)) { snprintf(last, sizeof last, "%s", line); sfmp_log("%s", line); }
}

// The game's cvar read (game 2.0.0: FUN_710f6ac800(store, name, hash, type, 0, out*), a build-time hook): the party
// lobby is made by the "work-in-progress vnetgameflow", which the game builds only when the bool cvar
// net.use_netgameflow is true at its online init. It defaults to false; Nintendo's servers presumably turn it on
// through the sign-in's "cvars" app config, which comes too late for that init. The mod answers it true.
#define CVAR_GET_ADDR 0x710f6ac800ull
static void ov_cvar_get(SarCpu *c) {
    const char *name = arg_p(c, 1);
    uint64_t out = arg_x(c, 5);
    uint64_t r = g_api->call_original(c);
    if (name && out && printable_str(name, 40) && !strcmp(name, "net.use_netgameflow")) {
        static int said;
        if (!said++) sfmp_log("online: net.use_netgameflow answered true (the game's online lobby flow)");
        *(uint8_t *)(uintptr_t)out = 1;
    }
    ret_x(c, r);
}

void online_hook_game_log(void) {
    if (!g_api->override_address) return;
    int ok = g_api->override_address(GAME_LOG_ADDR, ov_game_log);
    sfmp_log("online: the game's log %s (debug mode)", ok ? "hooked" : "not hooked");
}
static void ov_getaddrinfo_c(SarCpu *c) { getaddrinfo_common(c, "nnsocketGetAddrInfo"); }
static void ov_getaddrinfo_cpp(SarCpu *c) { getaddrinfo_common(c, "nn::socket::GetAddrInfo"); }

// ---- errors ------------------------------------------------------------------------------------------------------
static void ov_show_error_result(SarCpu *c) {
    uint32_t r = (uint32_t)arg_x(c, 0);
    sfmp_log("online: the game shows error %#x (%04u-%04u), caller %#llx", r, 2000u + (r & 0x1ffu),
             (r >> 9) & 0x1fffu, (unsigned long long)c->x[30]);
    g_api->notice("StarFoxMP: online error (see mods/starfoxmp/starfoxmp.log)", 6);
}
static void ov_show_error_code(SarCpu *c) {
    uint64_t v = arg_x(c, 0);
    sfmp_log("online: the game shows error code %04u-%04u, caller %#llx", (unsigned)(v & 0xffffffffu),
             (unsigned)(v >> 32), (unsigned long long)c->x[30]);
    g_api->notice("StarFoxMP: online error (see mods/starfoxmp/starfoxmp.log)", 6);
}

typedef struct { const char *name; SarGuestFn fn; } Reg;
static const Reg kRegs[] = {
    {"_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", ov_ok},
    {"_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", ov_nsa_get_id},
    {"_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", ov_nsa_load_token},
    {"_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", ov_ok},
    {"_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", ov_nsa_async_event},
    {"_ZN2nn7account12AsyncContext9GetResultEv", ov_ok},
    {"_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", ov_ok},
    {"_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", ov_nickname},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", ov_clock_init},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", ov_ok},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv", ov_clock_event},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", ov_ok},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev", ov_clock_destroy},
    {"_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE", ov_nsd_env_id},
    {"_ZN2nn3ssl10InitializeEv", ov_ssl_init},
    {"_ZN2nn3ssl8FinalizeEv", ov_ssl_init},
    {"_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", ov_ssl_cert_bufsize},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", ov_ssl_certificates},
    {"_ZN2nn7friends17NotificationQueue10InitializeERKNS_7account3UidE", ov_friends_queue_init},
    {"_ZN2nn7friends17NotificationQueue14GetSystemEventEv", ov_friends_queue_event},
    {"_ZN2nn7friends17NotificationQueue3PopEPNS0_16NotificationInfoE", ov_friends_queue_pop},
    {"_ZN2nn7friends17NotificationQueue8FinalizeEv", ov_void},
    {"_ZN2nn7friends36GetFriendInvitationNotificationEventEv", ov_friend_invite_event},
    {"_ZN2nn7friends38TryPopFriendInvitationNotificationInfoEPNS_7account3UidEPmPvm", ov_friend_invite_pop},
    // GameShare guests' motion states: the SDK reads the streamplay HID shared memory, which the runtime never maps
    // (an access violation at 0x7e008 in GetGuestJcmsStates). There are no guests: no states.
    {"_ZN2nn10streamplay18GetGuestJcmsStatesEPNS0_14GuestJcmsStateEiRKNS0_15GuestJcmsHandleE", ov_false},
    {"_ZN2nn10streamplay27GetGuestSixAxisSensorStatesEPNS0_23GuestSixAxisSensorStateEiRKNS0_24GuestSixAxisSensorHandleE", ov_false},
    {"_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", ov_start_friend_invite},
    {"_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", ov_send_friend_invite},
    {"_ZN2nn2ec17GetPurchasedEventEv", ov_purchased_event},
    {"_ZN2nn2ec20PopPurchasedItemInfoEPNS0_17PurchasedItemInfoE", ov_false},
    {"_ZN2nn10streamplay30GetConnectionStateChangedEventEv", ov_streamplay_event},
    {"_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE", ov_aoc_event},
    {"nnsocketSocket", ov_socket},
    {"_ZN2nn6socket6SocketEiii", ov_socket},
    {"nnsocketSetSockOpt", ov_setsockopt},
    {"nnsocketGetSockOpt", ov_getsockopt},
    {"nnsocketClose", ov_close},
    {"nnsocketSendMsg", ov_sendmsg},
    {"nnsocketRecvMsg", ov_recvmsg},
    {"nnsocketPoll", ov_poll},
    {"poll", ov_poll},
    {"clock_gettime", ov_clock_gettime},
    {"_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", ov_net_clock_get},
    {"_ZN2nn4time26StandardNetworkSystemClock3nowEv", ov_net_clock_now},
    {"nnsocketGetAddrInfo", ov_getaddrinfo_c},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", ov_getaddrinfo_cpp},
    {"_ZN2nn3err9ShowErrorENS_6ResultE", ov_show_error_result},
    {"_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", ov_show_error_code},
    {"_ZN2nn4pctl25TryBeginFreeCommunicationEb", ov_ok},
    {"_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileEPKNS_7account23NetworkServiceAccountIdEi", ov_get_profile_list},
    {"_ZNK2nn7friends7Profile7IsValidEv", ov_profile_is_valid},
    {"_ZNK2nn7friends7Profile12GetAccountIdEv", ov_profile_account_id},
    {"_ZN2nn7friends12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", ov_nsa_async_event},
    {"_ZNK2nn7friends12AsyncContext9GetResultEv", ov_ok},
    {"_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb",
     ov_play_history_key},
};
enum { N_REGS = sizeof kRegs / sizeof kRegs[0] };

// Every override above passes through one of these, so the log shows which the game reached and when (the first
// 8 calls of each, then every 256th; all of them with verbose): online mode answers these itself, so nettrace cannot.
static atomic_uint g_calls[N_REGS];
static void seen(int i, SarCpu *c) {
    unsigned n = atomic_fetch_add(&g_calls[i], 1) + 1;
    if (g_cfg.verbose || n <= 8 || !(n & 255))
        sfmp_trace("online: %s (x0=%#llx x1=%#llx) [caller %#llx, #%u]", kRegs[i].name, (unsigned long long)c->x[0],
                   (unsigned long long)c->x[1], (unsigned long long)c->x[30], n);
}
#define W(i) static void w##i(SarCpu *c) { seen(i, c); kRegs[i].fn(c); }
W(0) W(1) W(2) W(3) W(4) W(5) W(6) W(7) W(8) W(9) W(10) W(11) W(12) W(13) W(14) W(15) W(16) W(17) W(18) W(19)
W(20) W(21) W(22) W(23) W(24) W(25) W(26) W(27) W(28) W(29) W(30) W(31) W(32) W(33) W(34) W(35) W(36) W(37) W(38) W(39) W(40) W(41) W(42) W(43) W(44) W(45) W(46) W(47) W(48) W(49) W(50) W(51) W(52) W(53) W(54) W(55) W(56) W(57) W(58) W(59) W(60) W(61) W(62) W(63)
#undef W
static const SarGuestFn kWrapped[64] = {w0, w1, w2, w3, w4, w5, w6, w7, w8, w9, w10, w11, w12, w13, w14, w15, w16, w17, w18, w19, w20, w21, w22, w23, w24, w25, w26, w27, w28, w29, w30, w31, w32, w33, w34, w35, w36, w37, w38, w39, w40, w41, w42, w43, w44, w45, w46, w47, w48, w49, w50, w51, w52, w53, w54, w55, w56, w57, w58, w59, w60, w61, w62, w63};
_Static_assert(N_REGS <= 64, "more overrides than wrappers");

int online_claims(const char *name) {
    for (int i = 0; i < N_REGS; i++)
        if (!strcmp(kRegs[i].name, name)) return 1;
    return 0;
}

static void resolve_events(void *user) {
    (void)user;
    g_create_event = sfmp_sym("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
    g_signal_event = sfmp_sym("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE");
    g_destroy_event = sfmp_sym("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE");
    g_clear_event = sfmp_sym("_ZN2nn2os16ClearSystemEventEPNS0_15SystemEventTypeE");
    g_send_fn = sfmp_sym("nnsocketSend");
    g_recv_fn = sfmp_sym("nnsocketRecv");
    g_errno_fn = sfmp_sym("nnsocketGetLastErrno");
    g_errno_loc_fn = sfmp_sym("__errno_location");
    if (!g_create_event || !g_signal_event)
        sfmp_log("online: nn::os system events not found in the sdk: the account and clock tasks will fail");
}

int online_install(void) {
    if (!load_ca(g_cfg.ca_file)) {
        sfmp_log("online: no lobby CA at %s: staying offline (the game would trust nothing)", g_cfg.ca_file);
        return -1;
    }
    snprintf(g_port_str, sizeof g_port_str, "%u", (unsigned)g_cfg.port);
    atomic_store(&g_lobby_fixed, 0);
    uint32_t want = SAR_NET_OUTBOUND | SAR_NET_NIFM_UP;
    uint32_t on = g_api->net_enable(want, 1);
    if ((on & want) != want) {
        sfmp_log("online: the runtime refused its network (flags %#x; recomp.ini network = off?): staying offline", on);
        return -1;
    }
    const char *nf = getenv("SFMP_NET_FIXES");
    g_net_fixes = !(nf && nf[0] == '0');
    if (!g_net_fixes) sfmp_log("online: the runtime socket fixes are off (SFMP_NET_FIXES=0)");
    int n = 0;
    for (int i = 0; i < N_REGS; i++) {
        SarGuestFn fn = kRegs[i].fn;
        if (!g_net_fixes && (fn == ov_socket || fn == ov_setsockopt || fn == ov_getsockopt || fn == ov_close ||
                             fn == ov_sendmsg || fn == ov_recvmsg)) continue;
        if (g_api->override_symbol(kRegs[i].name, kWrapped[i])) n++;
        else sfmp_log("online: override of %s refused", kRegs[i].name);
    }
    g_api->on_game_loaded(resolve_events, NULL);
    if (g_api->override_address) {
        int ok = g_api->override_address(CVAR_GET_ADDR, ov_cvar_get);
        int hooked = g_api->is_hooked ? g_api->is_hooked(CVAR_GET_ADDR) : -1;
        sfmp_log("online: the game's cvar read %s%s", ok ? "overridden" : "not overridden",
                 hooked == 0 ? " (but not a build-time hook in this build: rebuild with the mod's hooks.txt)" : "");
    }
    if (g_cfg.verbose) {
        online_hook_game_log();
        if (g_api->on_guest_frame) g_api->on_guest_frame(state_frame, NULL);
    }
    sfmp_log("online: %d of %d overrides, lobby %s:%u, CA %u bytes, account %#llx", n, N_REGS, g_cfg.server,
             (unsigned)g_cfg.port, (unsigned)g_ca_len, (unsigned long long)account_id());
    return n;
}
