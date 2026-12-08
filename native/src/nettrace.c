// The debug hook: every network-relevant SDK call the game makes, logged and passed on unchanged.
//
// Each name below is an import of Star Fox 2.0.0's main (research/symbols/main.imports.tsv, tools/re/modinfo.py), so
// its calls come through the PLT and reach an override without any build-time hook (sar_plugin.h, "how a hook
// reaches the game"). An entry decodes the arguments it knows before the call and the outputs after it; the result
// (x0) and the caller (x30) are always shown. This is how the game's online start-up is mapped live: which names it
// resolves (the NPLN tenant), where it connects, which CA ids it asks for, which errors it would show.
//
// In online mode, online.c owns some of these names (its overrides answer instead of the SDK), and netsock.c owns the
// socket and nifm ones whenever the mod's network is on; they are skipped here and logged by their owner.
#include "sfmp.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    D_RAW,          // x0-x3 as numbers
    D_NODE,         // x0 node, x1 service (getaddrinfo)
    D_SOCKET,       // x0 family, x1 type, x2 protocol
    D_FD_SA1,       // x0 fd, x1 sockaddr (connect, bind)
    D_SENDTO,       // x0 fd, x2 length, x4 sockaddr (sendto)
    D_RECVFROM,     // x0 fd, x2 capacity, x4 sockaddr out
    D_RESULT,       // x0 an nn::Result (module, description)
    D_ERRCODE,      // x0 an nn::err::ErrorCode by value (category, number)
    D_CERTS,        // GetBuiltInCertificates(out, buf, size, ids, count)
    D_CERTSIZE,     // GetBuiltInCertificateBufSize(out size, ids, count)
    D_ENVID,        // nsd::GetEnvironmentIdentifier(out char[8])
    D_NICK,         // account::GetNickname(out char[33], uid)
    D_U64OUT0,      // x0 is a uint64_t * filled by the call
    D_BOOLOUT0,     // x0 is a bool * filled by the call
    D_TOKEN,        // LoadNetworkServiceAccountIdTokenCache(out len, buf, cap, user): length only, never the token
    D_CSTR0,        // x0 a C string
} Decode;

typedef struct {
    const char *name;
    Decode decode;
    int noisy;      // called per packet or per frame: rate-limited even with verbose
} Entry;

static const Entry kEntries[] = {
    // nifm: the game's network request (Online Play)
    {"_ZN2nn4nifm10InitializeEv", D_RAW, 0},
    {"_ZN2nn4nifm18IsNetworkAvailableEv", D_RAW, 1},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", D_RAW, 0},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", D_RAW, 0},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", D_RAW, 0},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", D_RAW, 0},
    {"_ZN2nn4nifm18GetCurrentIpConfigEPNS0_10Ipv4ConfigEPiPNS0_10Ipv6ConfigES3_ii", D_RAW, 0},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", D_RAW, 0},
    // account: the network service account and its id token (the NPLN sign-in's credential)
    {"_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", D_RAW, 0},
    {"_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", D_U64OUT0, 0},
    {"_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", D_TOKEN, 0},
    {"_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", D_RAW, 0},
    {"_ZN2nn7account12AsyncContext9GetResultEv", D_RAW, 0},
    {"_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", D_RAW, 0},
    {"_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", D_NICK, 0},
    // ssl: the game does TLS with its own OpenSSL and asks the SDK only for the trusted CA certificates
    {"_ZN2nn3ssl10InitializeEv", D_RAW, 0},
    {"_ZN2nn3ssl8FinalizeEv", D_RAW, 0},
    {"_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", D_CERTSIZE, 0},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", D_CERTS, 0},
    // nsd, time: the environment ("lp1") in every NPLN name, and the network clock the tokens are checked against
    {"_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE", D_ENVID, 0},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", D_RAW, 0},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", D_RAW, 0},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", D_RAW, 0},
    // errors the game would show (the error applet): the fastest way to see where online start-up stops
    {"_ZN2nn3err9ShowErrorENS_6ResultE", D_RESULT, 0},
    {"_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", D_ERRCODE, 0},
    {"_ZN2nn3err11NplnContext4MakeEPKvm", D_RAW, 0},
    // parental controls: online communication allowed
    {"_ZN2nn4pctl25TryBeginFreeCommunicationEb", D_RAW, 0},
    {"_ZN2nn4pctl20EndFreeCommunicationEv", D_RAW, 0},
    // sockets, C API (grpc-core, libjuice) and C++ API (the engine)
    {"nnsocketGetAddrInfo", D_NODE, 0},
    {"nnsocketSocket", D_SOCKET, 0},
    {"nnsocketConnect", D_FD_SA1, 0},
    {"nnsocketFcntl", D_RAW, 0},
    {"nnsocketBind", D_FD_SA1, 0},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", D_NODE, 0},
    {"_ZN2nn6socket16GetHostEntByNameEPKc", D_CSTR0, 0},
    {"_ZN2nn6socket6SocketEiii", D_SOCKET, 0},
    {"_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", D_SOCKET, 0},
    {"_ZN2nn6socket7ConnectEiPK8sockaddrj", D_FD_SA1, 0},
    {"_ZN2nn6socket7ConnectEiPKNS0_8SockAddrEj", D_FD_SA1, 0},
    {"_ZN2nn6socket4BindEiPK8sockaddrj", D_FD_SA1, 0},
    {"_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", D_FD_SA1, 0},
    {"_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", D_SENDTO, 1},
    {"_ZN2nn6socket6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj", D_SENDTO, 1},
    {"_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj", D_RECVFROM, 1},
    {"_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", D_RECVFROM, 1},
    // friends, presence, invitations (the ONLINE > FRIENDS side)
    {"_ZN2nn7friends13GetFriendListEPiPNS0_6FriendERKNS_7account3UidEiiRKNS0_12FriendFilterE", D_RAW, 0},
    {"_ZN2nn7friends17NotificationQueue10InitializeERKNS_7account3UidE", D_RAW, 0},
    {"_ZN2nn7friends12UserPresence6CommitEv", D_RAW, 1},
    {"_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdEii", D_RAW, 0},
    {"_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", D_RAW, 0},
    {"_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", D_RAW, 0},
    // GameShare and GameChat entry points (not online play, but worth seeing if the menus reach them)
    {"_ZN2nn10streamplay31OpenSessionWithMatchmakeSupportEPNS0_11SessionInfoERKNS0_15MatchmakeConfigE", D_RAW, 0},
    {"_ZN2nn4chat10InitializeEv", D_RAW, 0},
};
enum { N_ENTRIES = sizeof kEntries / sizeof kEntries[0] };

static atomic_uint g_count[N_ENTRIES];
static int g_installed[N_ENTRIES];

// A string from guest memory, made safe to print.
static void cstr(char *out, size_t cap, const char *s) {
    if (!s) { snprintf(out, cap, "(null)"); return; }
    size_t i = 0;
    for (; s[i] && i + 1 < cap && i < 200; i++) out[i] = (s[i] >= 0x20 && s[i] < 0x7f) ? s[i] : '?';
    out[i] = 0;
}

// A console sockaddr (BSD layout: len, family, port big-endian, IPv4).
static void sockaddr_str(char *out, size_t cap, const uint8_t *sa) {
    if (!sa) { snprintf(out, cap, "(null)"); return; }
    if (sa[1] != 2) { snprintf(out, cap, "family %u", sa[1]); return; }
    snprintf(out, cap, "%u.%u.%u.%u:%u", sa[4], sa[5], sa[6], sa[7], (unsigned)(sa[2] << 8 | sa[3]));
}

// nn::Result: module in bits 0-8, description in bits 9-21; shown as the console's 2MMM-DDDD error code
static void result_str(char *out, size_t cap, uint32_t r) {
    if (!r) { snprintf(out, cap, "ok"); return; }
    snprintf(out, cap, "%#x (%04u-%04u)", r, 2000u + (r & 0x1ffu), (r >> 9) & 0x1fffu);
}

static int should_log(int i) {
    unsigned n = atomic_fetch_add(&g_count[i], 1) + 1;
    if (g_cfg.verbose && !kEntries[i].noisy) return 1;
    return n <= (kEntries[i].noisy ? 8u : 32u) || (n & 255u) == 0;
}

static void gate_call(int i, SarCpu *c) {
    const Entry *e = &kEntries[i];
    uint64_t a[8];
    memcpy(a, c->x, sizeof a);
    uint64_t lr = c->x[30];
    int logit = should_log(i);
    char pre[320] = "", s1[220], s2[64];
    if (logit) {
        switch (e->decode) {
        case D_NODE:
            cstr(s1, sizeof s1, arg_p(c, 0));
            cstr(s2, sizeof s2, arg_p(c, 1));
            snprintf(pre, sizeof pre, "node=\"%s\" service=\"%s\" [%s]", s1, s2,
                     hostmap_kind_name(hostmap_classify(arg_p(c, 0))));
            break;
        case D_CSTR0:
            cstr(s1, sizeof s1, arg_p(c, 0));
            snprintf(pre, sizeof pre, "\"%s\"", s1);
            break;
        case D_SOCKET:
            snprintf(pre, sizeof pre, "family=%llu type=%llu proto=%llu", (unsigned long long)a[0],
                     (unsigned long long)a[1], (unsigned long long)a[2]);
            break;
        case D_FD_SA1:
            sockaddr_str(s1, sizeof s1, arg_p(c, 1));
            snprintf(pre, sizeof pre, "fd=%d addr=%s", (int)a[0], s1);
            break;
        case D_SENDTO:
            sockaddr_str(s1, sizeof s1, arg_p(c, 4));
            snprintf(pre, sizeof pre, "fd=%d len=%llu to=%s", (int)a[0], (unsigned long long)a[2], s1);
            break;
        case D_RESULT:
            result_str(s1, sizeof s1, (uint32_t)a[0]);
            snprintf(pre, sizeof pre, "result=%s", s1);
            break;
        case D_ERRCODE:
            snprintf(pre, sizeof pre, "code=%04u-%04u", (unsigned)(a[0] & 0xffffffffu), (unsigned)(a[0] >> 32));
            break;
        case D_CERTS: {
            const uint32_t *ids = arg_p(c, 3);
            snprintf(pre, sizeof pre, "buf=%llu ids=%u [%u%s]", (unsigned long long)a[2], (unsigned)a[4],
                     ids && a[4] ? ids[0] : 0, a[4] > 1 ? ",..." : "");
            break;
        }
        case D_CERTSIZE: {
            const uint32_t *ids = arg_p(c, 1);
            snprintf(pre, sizeof pre, "ids=%u [%u%s]", (unsigned)a[2], ids && a[2] ? ids[0] : 0, a[2] > 1 ? ",..." : "");
            break;
        }
        case D_TOKEN:
            snprintf(pre, sizeof pre, "cap=%llu", (unsigned long long)a[2]);
            break;
        default:
            snprintf(pre, sizeof pre, "x0=%#llx x1=%#llx x2=%#llx x3=%#llx", (unsigned long long)a[0],
                     (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3]);
            break;
        }
    }
    uint64_t r = g_api->call_original(c);
    c->x[0] = r;
    if (!logit) return;
    char post[256] = "";
    switch (e->decode) {
    case D_RECVFROM:
        sockaddr_str(s1, sizeof s1, a[4] ? sar_guest_ptr(a[4]) : NULL);
        snprintf(post, sizeof post, " fd=%d got=%lld from=%s", (int)a[0], (long long)r, (long long)r > 0 ? s1 : "-");
        break;
    case D_ENVID:
        cstr(s1, sizeof s1, a[0] ? sar_guest_ptr(a[0]) : NULL);
        snprintf(post, sizeof post, " env=\"%s\"", s1);
        break;
    case D_NICK:
        cstr(s1, sizeof s1, a[0] ? sar_guest_ptr(a[0]) : NULL);
        snprintf(post, sizeof post, " nickname=\"%s\"", s1);
        break;
    case D_U64OUT0:
        snprintf(post, sizeof post, " out=%#llx", a[0] ? (unsigned long long)*(uint64_t *)sar_guest_ptr(a[0]) : 0ull);
        break;
    case D_BOOLOUT0:
        snprintf(post, sizeof post, " out=%u", a[0] ? *(uint8_t *)sar_guest_ptr(a[0]) : 0u);
        break;
    case D_TOKEN:
        snprintf(post, sizeof post, " token_len=%llu", a[0] ? (unsigned long long)*(uint64_t *)sar_guest_ptr(a[0]) : 0ull);
        break;
    case D_CERTSIZE:
        snprintf(post, sizeof post, " size=%u", a[0] ? *(uint32_t *)sar_guest_ptr(a[0]) : 0u);
        break;
    default:
        break;
    }
    // Most SDK calls return an nn::Result in w0; the socket calls return a count or -1.
    sfmp_trace("%s(%s) -> %#llx%s  [caller %#llx, #%u]", e->name, pre, (unsigned long long)r, post,
               (unsigned long long)lr, atomic_load(&g_count[i]));
    if (e->decode == D_RESULT || e->decode == D_ERRCODE) sfmp_log("game error dialog: %s (caller %#llx)", pre,
                                                                  (unsigned long long)lr);
}

// One override function per entry: the runtime passes no user data, so the index is in the function.
#define GATE(i) static void gate_##i(SarCpu *c) { gate_call(i, c); }
#define GATE8(a, b, c_, d, e, f, g, h) GATE(a) GATE(b) GATE(c_) GATE(d) GATE(e) GATE(f) GATE(g) GATE(h)
GATE8(0, 1, 2, 3, 4, 5, 6, 7) GATE8(8, 9, 10, 11, 12, 13, 14, 15) GATE8(16, 17, 18, 19, 20, 21, 22, 23)
GATE8(24, 25, 26, 27, 28, 29, 30, 31) GATE8(32, 33, 34, 35, 36, 37, 38, 39) GATE8(40, 41, 42, 43, 44, 45, 46, 47)
GATE8(48, 49, 50, 51, 52, 53, 54, 55) GATE8(56, 57, 58, 59, 60, 61, 62, 63)
#define GREF8(a, b, c_, d, e, f, g, h) gate_##a, gate_##b, gate_##c_, gate_##d, gate_##e, gate_##f, gate_##g, gate_##h
static const SarGuestFn kGates[64] = {
    GREF8(0, 1, 2, 3, 4, 5, 6, 7), GREF8(8, 9, 10, 11, 12, 13, 14, 15), GREF8(16, 17, 18, 19, 20, 21, 22, 23),
    GREF8(24, 25, 26, 27, 28, 29, 30, 31), GREF8(32, 33, 34, 35, 36, 37, 38, 39), GREF8(40, 41, 42, 43, 44, 45, 46, 47),
    GREF8(48, 49, 50, 51, 52, 53, 54, 55), GREF8(56, 57, 58, 59, 60, 61, 62, 63),
};
_Static_assert(N_ENTRIES <= 64, "one gate per entry");

int online_claims(const char *name);

int nettrace_install(void) {
    int n = 0, skipped = 0;
    for (int i = 0; i < N_ENTRIES; i++) {
        if ((g_cfg.mode == SFMP_ONLINE && online_claims(kEntries[i].name)) || netsock_claims(kEntries[i].name) ||
            chat_claims(kEntries[i].name)) { skipped++; continue; }
        g_installed[i] = g_api->override_symbol(kEntries[i].name, kGates[i]);
        if (g_installed[i]) n++;
        else sfmp_trace("nettrace: %s not overridden (the runtime refused it)", kEntries[i].name);
    }
    sfmp_log("nettrace: %d of %d SDK calls traced%s", n, N_ENTRIES - skipped,
             skipped ? " (the rest answered by the mod)" : "");
    return n;
}

#ifdef SFMP_TESTING
int nettrace_entry_count(void) { return N_ENTRIES; }
const char *nettrace_entry_name(int i) { return kEntries[i].name; }
#endif
