// The plugin against a fake SpaceAnimalsRecomp: its init, the trace hook and the online overrides, run on the host.
// Guest addresses are host addresses (sar_plugin.h), so host buffers stand in for guest memory, and a "guest
// function" is a host SarGuestFn whose address the fake runtime calls.
//
//   python native/build_plugin.py --test
#include "../src/sfmp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); } } while (0)

SAR_PLUGIN_EXPORT int sar_plugin_init(const SarPluginApi *api, uint32_t api_version, const char **message);
int nettrace_entry_count(void);
const char *nettrace_entry_name(int i);

// ---- the fake runtime ----------------------------------------------------------------------------------------------
enum { MAX_OV = 256 };
static struct { char name[256]; SarGuestFn fn; } g_ov[MAX_OV];
static int g_nov;
static uint32_t g_net;
static int g_net_refuse;
static char g_settings[16][2][512];
static int g_nsettings;
static SarGuestFn g_original;   // what call_original runs in this test
static void (*g_loaded_cb[8])(void *);
static void *g_loaded_user[8];
static int g_nloaded;
static char g_notice[256];

static void fk_log(const char *fmt, ...) { (void)fmt; }
static int fk_override_symbol(const char *name, SarGuestFn fn) {
    if (g_nov >= MAX_OV) return 0;
    snprintf(g_ov[g_nov].name, sizeof g_ov[g_nov].name, "%s", name);
    g_ov[g_nov++].fn = fn;
    return 1;
}
static SarGuestFn find(const char *name) {
    for (int i = g_nov - 1; i >= 0; i--)
        if (!strcmp(g_ov[i].name, name)) return g_ov[i].fn;
    return NULL;
}
static void fk_on_game_loaded(void (*cb)(void *), void *user) {
    if (g_nloaded < 8) { g_loaded_cb[g_nloaded] = cb; g_loaded_user[g_nloaded++] = user; }
}
static void game_loaded(void) { for (int i = 0; i < g_nloaded; i++) g_loaded_cb[i](g_loaded_user[i]); }
static uint64_t fk_call_original(SarCpu *c) {
    if (g_original) g_original(c);
    return c->x[0];
}
static uint64_t fk_call(SarCpu *c, uint64_t fn, int n, ...) {
    SarCpu sub = *c;
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) sub.x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    ((SarGuestFn)(uintptr_t)fn)(&sub);
    return sub.x[0];
}
static uint32_t fk_net_enable(uint32_t flags, int on) {
    if (g_net_refuse) return 0;
    g_net = on ? g_net | flags : g_net & ~flags;
    return g_net;
}
static int fk_setting_get(const char *key, char *out, size_t cap) {
    for (int i = 0; i < g_nsettings; i++)
        if (!strcmp(g_settings[i][0], key)) { snprintf(out, cap, "%s", g_settings[i][1]); return 1; }
    return 0;
}
static void set(const char *k, const char *v);
static void set(const char *k, const char *v) {
    snprintf(g_settings[g_nsettings][0], 512, "%s", k);
    snprintf(g_settings[g_nsettings++][1], 512, "%s", v);
}
static void fk_notice(const char *s, int secs) { (void)secs; snprintf(g_notice, sizeof g_notice, "%s", s); }
static void (*g_exit_cb)(void *);
static void *g_exit_user;
static int fk_on_exit(void (*cb)(void *), void *user) { g_exit_cb = cb; g_exit_user = user; return 1; }
static int fk_setting_set(const char *key, const char *value) {
    for (int i = 0; i < g_nsettings; i++)
        if (!strcmp(g_settings[i][0], key)) { snprintf(g_settings[i][1], 512, "%s", value); return 1; }
    set(key, value);
    return 1;
}
static uint64_t fk_module_base(const char *m) { return !strcmp(m, "main") ? 0x7104000000ull : 0x7140000000ull; }

// guest nn::os events, as host functions the plugin reaches through call()
static int g_created, g_signalled;
static void g_create_fn(SarCpu *c) { g_created++; c->x[0] = 0; }
static void g_signal_fn(SarCpu *c) { g_signalled++; (void)c; }
static uint64_t fk_guest_symbol(const char *name) {
    if (strstr(name, "CreateSystemEvent")) return (uint64_t)(uintptr_t)g_create_fn;
    if (strstr(name, "SignalSystemEvent")) return (uint64_t)(uintptr_t)g_signal_fn;
    return 0;
}

static SarPluginApi g_api_fake;
static char g_mod_dir[512];
static const char *g_game_version = "2.0.0";

static void reset(void) {
    g_nov = 0; g_net = 0; g_net_refuse = 0; g_nsettings = 0; g_original = NULL; g_nloaded = 0;
    g_notice[0] = 0; g_created = g_signalled = 0;
    memset(&g_api_fake, 0, sizeof g_api_fake);
    g_api_fake.size = sizeof g_api_fake;
    g_api_fake.version = SAR_PLUGIN_API_VERSION;
    g_api_fake.port_version = "1.3.0";
    g_api_fake.game_version = g_game_version;
    g_api_fake.game_id = "test";
    g_api_fake.mod_dir = g_mod_dir;
    g_api_fake.mod_name = "starfoxmp";
    g_api_fake.log = fk_log;
    g_api_fake.override_symbol = fk_override_symbol;
    g_api_fake.on_game_loaded = fk_on_game_loaded;
    g_api_fake.call = fk_call;
    g_api_fake.call_original = fk_call_original;
    g_api_fake.net_enable = fk_net_enable;
    g_api_fake.setting_get = fk_setting_get;
    g_api_fake.notice = fk_notice;
    g_api_fake.on_exit = fk_on_exit;
    g_api_fake.setting_set = fk_setting_set;
    g_exit_cb = NULL;
    g_api_fake.module_base = fk_module_base;
    g_api_fake.guest_symbol = fk_guest_symbol;
    set("update", "off");          // no release check against GitHub from the tests
    set("discord_shown", "1");     // the one-time invitation stays out of the notice checks
}

// ---- "the SDK's" getaddrinfo: records what it was asked --------------------------------------------------------------
static char g_seen_node[256], g_seen_service[32];
static _Alignas(16) unsigned char g_stack[4096];   // the guest stack the getaddrinfo override borrows from
#define STACK_TOP ((uint64_t)(uintptr_t)(g_stack + sizeof g_stack))
static void sdk_zero(SarCpu *c) { c->x[0] = 0; }
static void sdk_getaddrinfo(SarCpu *c) {
    snprintf(g_seen_node, sizeof g_seen_node, "%s", c->x[0] ? (const char *)(uintptr_t)c->x[0] : "(null)");
    snprintf(g_seen_service, sizeof g_seen_service, "%s", c->x[1] ? (const char *)(uintptr_t)c->x[1] : "(null)");
    if (c->x[3]) {   // answers like the runtime: one IPv4 result, address and port in host order
        static unsigned char ai[0x30], sa[16];
        memset(ai, 0, sizeof ai); memset(sa, 0, sizeof sa);
        int32_t fam = 2; uint64_t sap = (uint64_t)(uintptr_t)sa;
        memcpy(ai + 4, &fam, 4); memcpy(ai + 0x20, &sap, 8);
        sa[0] = 16; sa[1] = 2; sa[2] = 0xC9; sa[3] = 0x22; sa[4] = 1; sa[7] = 127;
        *(uint64_t *)(uintptr_t)c->x[3] = (uint64_t)(uintptr_t)ai;
    }
    c->x[0] = 0;
}

static void test_hostmap(void) {
    CHECK(hostmap_classify("t-1a2b3c4d-lp1.lp1.t.npln.srv.nintendo.net") == HOST_NPLN);
    CHECK(hostmap_classify("gamesync.npln.nintendo.net") == HOST_NPLN);
    CHECK(hostmap_classify("GAMESYNC.NPLN.NINTENDO.NET") == HOST_NPLN);
    CHECK(hostmap_classify("ctest.cdn.nintendo.net") == HOST_VENDOR);
    CHECK(hostmap_classify("nintendo.net") == HOST_VENDOR);
    CHECK(hostmap_classify("abc.lambda-url.us-east-1.on.aws") == HOST_VENDOR);
    CHECK(hostmap_classify("notnintendo.net") == HOST_OTHER);   // a suffix match stops at a label
    CHECK(hostmap_classify("sfmp.example.org") == HOST_OTHER);
    CHECK(hostmap_classify("192.168.0.10") == HOST_LITERAL);
    CHECK(hostmap_classify("256.1.1.1") == HOST_OTHER);
    CHECK(hostmap_classify("1.2.3") == HOST_OTHER);
    CHECK(hostmap_classify(NULL) == HOST_OTHER);
}

static void test_trace_mode(void) {
    reset();
    set("mode", "trace");
    const char *msg = NULL;
    CHECK(sar_plugin_init(&g_api_fake, 1, &msg) == 0);
    CHECK(g_nov == nettrace_entry_count());
    CHECK(g_net == 0);   // trace without net=1 leaves the runtime offline
    // a traced call passes through unchanged
    SarGuestFn f = find("nnsocketGetAddrInfo");
    CHECK(f != NULL);
    if (f) {
        g_original = sdk_getaddrinfo;
        SarCpu c = {0};
        c.x[0] = (uint64_t)(uintptr_t)"t-1-lp1.lp1.t.npln.srv.nintendo.net";
        c.x[1] = (uint64_t)(uintptr_t)"443";
        f(&c);
        CHECK(!strcmp(g_seen_node, "t-1-lp1.lp1.t.npln.srv.nintendo.net"));
        CHECK(!strcmp(g_seen_service, "443"));
        CHECK(c.x[0] == 0);
    }
    // every traced name is unique
    for (int i = 0; i < nettrace_entry_count(); i++)
        for (int j = i + 1; j < nettrace_entry_count(); j++) CHECK(strcmp(nettrace_entry_name(i), nettrace_entry_name(j)));
}

static void test_trace_net(void) {
    reset();
    set("mode", "trace");
    set("net", "1");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_net == (SAR_NET_OUTBOUND | SAR_NET_NIFM_UP));
}

// A self-signed DER stand-in: the plugin does not parse it, only carries it.
static const unsigned char kDer[] = {0x30, 0x82, 0x01, 0x0a, 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03};

static void write_pem(const char *path) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    FILE *f = fopen(path, "wb");
    fprintf(f, "-----BEGIN CERTIFICATE-----\n");
    size_t n = sizeof kDer;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)kDer[i] << 16 | (i + 1 < n ? (uint32_t)kDer[i + 1] << 8 : 0) | (i + 2 < n ? kDer[i + 2] : 0);
        fputc(b64[v >> 18 & 63], f);
        fputc(b64[v >> 12 & 63], f);
        fputc(i + 1 < n ? b64[v >> 6 & 63] : '=', f);
        fputc(i + 2 < n ? b64[v & 63] : '=', f);
    }
    fprintf(f, "\n-----END CERTIFICATE-----\n");
    fclose(f);
}

static void test_online_mode(void) {
    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    set("mode", "online");
    set("server", "127.0.0.1:8905");
    set("name", "Fox");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_net == (SAR_NET_OUTBOUND | SAR_NET_NIFM_UP));
    CHECK(g_nloaded == 2);

    // NPLN names go to the lobby, with the lobby's port
    SarGuestFn gai = find("nnsocketGetAddrInfo");
    CHECK(gai != NULL);
    g_original = sdk_getaddrinfo;
    SarCpu c = {0};
    c.x[0] = (uint64_t)(uintptr_t)"t-1a2b-lp1.lp1.t.npln.srv.nintendo.net";
    c.x[1] = (uint64_t)(uintptr_t)"443";
    c.sp = STACK_TOP;
    gai(&c);
    CHECK(!strcmp(g_seen_node, "127.0.0.1"));
    CHECK(!strcmp(g_seen_service, "8905"));
    // the console maker's other names are refused, never resolved
    g_seen_node[0] = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"receive-lp1.dg.srv.nintendo.net";
    c.sp = STACK_TOP;
    gai(&c);
    CHECK(g_seen_node[0] == 0);
    CHECK(c.x[0] == 8);
    // other names pass as they are
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"turn.example.org";
    c.sp = STACK_TOP;
    gai(&c);
    CHECK(!strcmp(g_seen_node, "turn.example.org"));
    // IPv6 sockets are refused (gRPC falls back to IPv4); IPv4 ones pass
    SarGuestFn sock = find("nnsocketSocket");
    CHECK(sock != NULL);
    if (sock) {
        memset(&c, 0, sizeof c);
        c.x[0] = 28; c.x[1] = 1;
        sock(&c);
        CHECK((int64_t)c.x[0] == -1);
        g_original = sdk_zero;
        memset(&c, 0, sizeof c);
        c.x[0] = 2; c.x[1] = 1;
        sock(&c);
        CHECK(c.x[0] == 0);
        g_original = sdk_getaddrinfo;
    }
    // a socket option set is read back as set, even when the runtime cannot answer it yet (gRPC's TCP_NODELAY check)
    SarGuestFn sso = find("nnsocketSetSockOpt"), gso = find("nnsocketGetSockOpt"), cls = find("nnsocketClose");
    CHECK(sso && gso && cls);
    if (sso && gso && cls) {
        g_original = sdk_zero;
        int one = 1, got = 0;
        uint32_t len = sizeof got;
        memset(&c, 0, sizeof c);
        c.x[0] = 11; c.x[1] = 6; c.x[2] = 1; c.x[3] = (uint64_t)(uintptr_t)&one; c.x[4] = sizeof one;
        sso(&c);
        CHECK(c.x[0] == 0);
        memset(&c, 0, sizeof c);
        c.x[0] = 11; c.x[1] = 6; c.x[2] = 1; c.x[3] = (uint64_t)(uintptr_t)&got; c.x[4] = (uint64_t)(uintptr_t)&len;
        gso(&c);
        CHECK(c.x[0] == 0 && got == 1 && len == sizeof got);
        memset(&c, 0, sizeof c);
        c.x[0] = 11;
        cls(&c);                                    // closed: its options are forgotten
        got = 0;
        memset(&c, 0, sizeof c);
        c.x[0] = 11; c.x[1] = 6; c.x[2] = 1; c.x[3] = (uint64_t)(uintptr_t)&got; c.x[4] = (uint64_t)(uintptr_t)&len;
        gso(&c);
        CHECK(got == 0);
        g_original = sdk_getaddrinfo;
    }
    // the typed C++ overload does the same
    SarGuestFn gai2 = find("_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_");
    CHECK(gai2 != NULL);
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"gamesync.npln.nintendo.net";
    c.sp = STACK_TOP;
    gai2(&c);
    CHECK(!strcmp(g_seen_node, "127.0.0.1"));
    // the replacement strings live in the guest's stack (below sp), and sp is given back
    CHECK(c.sp == STACK_TOP);
    // the lobby's IPv4 answer is written in network order (the runtime gives it byte-swapped)
    uint64_t res = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"t-42c42fb5-lp1.lp1.t.npln.srv.nintendo.net";
    c.x[1] = (uint64_t)(uintptr_t)"443";
    c.x[3] = (uint64_t)(uintptr_t)&res;
    c.sp = STACK_TOP;
    gai2(&c);
    CHECK(c.x[0] == 0 && res != 0);
    if (res) {
        uint64_t sap; memcpy(&sap, (unsigned char *)(uintptr_t)res + 0x20, 8);
        const unsigned char *sa = (const unsigned char *)(uintptr_t)sap;
        CHECK(sa[2] == (g_cfg.port >> 8) && sa[3] == (g_cfg.port & 0xff));
        CHECK(sa[4] == 127 && sa[5] == 0 && sa[6] == 0 && sa[7] == 1);
    }

    // TLS trust: the lobby CA, as DER, is the one built-in certificate
    SarGuestFn sz = find("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj");
    SarGuestFn certs = find("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj");
    CHECK(sz && certs);
    uint32_t need = 0, ids[1] = {0x1234};
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&need;
    sz(&c);
    CHECK(need == 24 + sizeof kDer);
    uint8_t buf[256];
    uint64_t out = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&out;
    c.x[1] = (uint64_t)(uintptr_t)buf;
    c.x[2] = sizeof buf;
    c.x[3] = (uint64_t)(uintptr_t)ids;
    c.x[4] = 1;
    certs(&c);
    CHECK(c.x[0] == 0);
    CHECK(out == (uint64_t)(uintptr_t)buf);
    CHECK(*(uint32_t *)buf == 0x1234);
    CHECK(*(uint32_t *)(buf + 8) == sizeof kDer);
    CHECK(*(uint64_t *)(buf + 16) == (uint64_t)(uintptr_t)(buf + 24));
    CHECK(!memcmp(buf + 24, kDer, sizeof kDer));
    // too small a buffer fails instead of overflowing
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&out;
    c.x[1] = (uint64_t)(uintptr_t)buf;
    c.x[2] = 24;
    certs(&c);
    CHECK(c.x[0] == (uint64_t)-1);

    // account: id stable per name (case-insensitive), dev token without a ticket
    SarGuestFn id = find("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE");
    uint64_t nsa = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&nsa;
    id(&c);
    CHECK(nsa != 0);
    SarGuestFn tok = find("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE");
    char tbuf[128] = {0};
    uint64_t tlen = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&tlen;
    c.x[1] = (uint64_t)(uintptr_t)tbuf;
    c.x[2] = sizeof tbuf;
    tok(&c);
    static const char kTok1[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJta3dtcC1sb2NhbCIsImlzcyI6Im1rd21wIn0.";
    CHECK(tlen == strlen(kTok1) && !memcmp(tbuf, kTok1, tlen));

    // environment
    SarGuestFn env = find("_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE");
    char e[8];
    memset(e, 'x', sizeof e);
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)e;
    env(&c);
    CHECK(!strcmp(e, "lp1"));

    // the clock task: a created, signalled event, once the game is loaded
    game_loaded();
    SarGuestFn clk = find("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE");
    uint8_t task[0x90] = {0};
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)task;
    clk(&c);
    CHECK(c.x[0] == 0 && g_created == 1 && g_signalled == 1);

    // names online.c owns are not traced twice
    int dup = 0;
    for (int i = 0; i < g_nov; i++)
        for (int j = i + 1; j < g_nov; j++) dup += !strcmp(g_ov[i].name, g_ov[j].name);
    CHECK(dup == 0);
}

// instance 2 (the runtime's RECOMP_INSTANCE) signs in as the lobby's second local user
static const char *fk_cfg_get_instance2(const char *name) { return !strcmp(name, "RECOMP_INSTANCE") ? "2" : NULL; }
static void test_online_slot2(void) {
    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    g_api_fake.cfg_get = fk_cfg_get_instance2;
    set("mode", "online");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_cfg.slot == 2);
    SarGuestFn tok = find("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE");
    char tbuf[128] = {0};
    uint64_t tlen = 0;
    SarCpu c = {0};
    c.x[0] = (uint64_t)(uintptr_t)&tlen;
    c.x[1] = (uint64_t)(uintptr_t)tbuf;
    c.x[2] = sizeof tbuf;
    tok(&c);
    static const char kTok2[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJta3dtcC1sb2NhbC0yIiwiaXNzIjoibWt3bXAifQ.";
    CHECK(tlen == strlen(kTok2) && !memcmp(tbuf, kTok2, tlen));
}

static void test_online_without_ca(void) {
    reset();
    set("mode", "online");
    set("ca", "Z:/nowhere/none.pem");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_net == 0);                                   // stays offline
    CHECK(find("nnsocketGetAddrInfo") != NULL);          // but traced
    CHECK(strstr(g_notice, "not set up") != NULL);
}

static void test_online_net_refused(void) {
    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    set("mode", "online");
    g_net_refuse = 1;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(find("_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE") == NULL ||
          strstr(g_notice, "not set up"));
}

static void test_other_game_version(void) {
    g_game_version = "1.0.0";
    reset();
    set("mode", "trace");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_nov == 0);
    g_game_version = "2.0.0";
}

// features.c: the one-time Discord invitation, server = auto and the lobby switch, the bug report at exit
static const char *fk_cfg_get_gamedir(const char *name) { return !strcmp(name, "RECOMP_GAME_DIR") ? g_mod_dir : NULL; }
static int setting_is(const char *k, const char *v) {
    char out[512];
    return fk_setting_get(k, out, sizeof out) && !strcmp(out, v);
}
#ifndef DISCORD_INVITE_SET
#define DISCORD_INVITE_SET 1   // features.c has StarFoxMP's invite
#endif
static void test_features(void) {
    reset();
    g_nsettings = 0;   // a first start: no discord_shown
    set("update", "off");
    set("mode", "trace");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    if (DISCORD_INVITE_SET) {
        CHECK(strstr(g_notice, "discord.gg/CE4yubxBR4") != NULL);
        CHECK(setting_is("discord_shown", "1"));
    }
    g_notice[0] = 0;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(strstr(g_notice, "Discord") == NULL);          // once only

    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    set("mode", "online");
    set("server", "auto");
    set("beholder", "http://127.0.0.1:9/");                // nothing listens: the list fails, the lobby stays
    set("debug", "1");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_cfg.server_auto == 1 && g_cfg.verbose == 1);
    CHECK(features_debug_mode() == 1);
    CHECK(!strcmp(g_cfg.server, "127.0.0.1"));
    CHECK(online_set_lobby("192.0.2.7", 0) == 1);          // the browser may move it before the first lookup
    SarGuestFn gai = find("nnsocketGetAddrInfo");
    g_original = sdk_getaddrinfo;
    SarCpu c = {0};
    c.x[0] = (uint64_t)(uintptr_t)"gamesync.npln.nintendo.net";
    c.x[1] = (uint64_t)(uintptr_t)"443";
    c.sp = STACK_TOP;
    gai(&c);
    CHECK(!strcmp(g_seen_node, "192.0.2.7") && !strcmp(g_seen_service, "8905"));
    CHECK(online_set_lobby("198.51.100.1", 0) == 0);       // and never after
    CHECK(!strcmp(g_cfg.server, "192.0.2.7"));
    CHECK(online_set_lobby("", 0) == 0);

    // bug_report = 1: the zip is saved at the close, and the setting cleared
    reset();
    set("mode", "trace");
    set("bug_report", "1");
    g_api_fake.cfg_get = fk_cfg_get_gamedir;
    char dir[600];
    snprintf(dir, sizeof dir, "SFMP_REPORT_DIR=%s", g_mod_dir);
#ifdef _WIN32
    _putenv(dir);
#else
    setenv("SFMP_REPORT_DIR", g_mod_dir, 1);
#endif
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_exit_cb != NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    CHECK(setting_is("bug_report", "0"));
    sfmp_log_open();
}

static void test_old_runtime(void) {
    reset();
    g_api_fake.net_enable = NULL;
    const char *msg = NULL;
    CHECK(sar_plugin_init(&g_api_fake, 1, &msg) != 0);
    CHECK(msg && strstr(msg, "plugin API"));
}

// A gamertag account needs a seat server: without one nothing is started, nothing waits, and the token stays a
// dev token (online.c); a bad gamertag starts nothing either.
int seat_start(void);
int seat_ticket_wait(int ms);
void seat_stop(void);
static int g_inv_n;
static char g_inv_from[32];
static unsigned char g_inv_data[8];
static size_t g_inv_len;
static void inv_each(const char *from, const unsigned char *data, size_t len) {
    g_inv_n++;
    snprintf(g_inv_from, sizeof g_inv_from, "%s", from);
    g_inv_len = len < sizeof g_inv_data ? len : sizeof g_inv_data;
    memcpy(g_inv_data, data, g_inv_len);
}
static void test_invite_parse(void) {
    g_inv_n = 0;
    CHECK(invite_parse("{\"invites\":[]}", inv_each) == 0);
    CHECK(invite_parse("{\"invites\":[{\"from\":\"FoxMcCloud\",\"data\":\"0a0bFF\",\"at\":5}]}", inv_each) == 1);
    CHECK(g_inv_n == 1 && !strcmp(g_inv_from, "FoxMcCloud"));
    CHECK(g_inv_len == 3 && g_inv_data[0] == 0x0a && g_inv_data[1] == 0x0b && g_inv_data[2] == 0xff);
    CHECK(invite_parse("{\"invites\":[{\"from\":\"A\",\"data\":\"zz\"},{\"from\":\"Bee\",\"data\":\"01\"}]}", inv_each) == 1);
    CHECK(!strcmp(g_inv_from, "Bee"));
    // the queue: send is the outgoing side; pop on an empty queue gives nothing
    unsigned char out[4];
    CHECK(!invite_pending() && invite_pop(out, sizeof out) == 0);
}

static void test_seat(void) {
    reset();
    CHECK(seat_start() == 0);
    CHECK(seat_ticket_wait(1000) == 0);
    seat_stop();
#ifdef _WIN32
    _putenv("SFMP_SEAT=http://127.0.0.1:1");
    _putenv("SFMP_PIN_NAME=x");             // too short: no gamertag
#else
    setenv("SFMP_SEAT", "http://127.0.0.1:1", 1);
    setenv("SFMP_PIN_NAME", "x", 1);
#endif
    CHECK(seat_start() == 0);
    CHECK(seat_ticket_wait(1000) == 0);
#ifdef _WIN32
    _putenv("SFMP_SEAT=");
    _putenv("SFMP_PIN_NAME=");
#else
    unsetenv("SFMP_SEAT");
    unsetenv("SFMP_PIN_NAME");
#endif
}

int main(int argc, char **argv) {
    snprintf(g_mod_dir, sizeof g_mod_dir, "%s", argc > 1 ? argv[1] : ".");
    test_hostmap();
    test_trace_mode();
    test_trace_net();
    test_online_mode();
    test_online_slot2();
    test_online_without_ca();
    test_online_net_refused();
    test_other_game_version();
    test_features();
    test_seat();
    test_invite_parse();
    test_old_runtime();
    sfmp_log_close();
    printf("test_plugin: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
