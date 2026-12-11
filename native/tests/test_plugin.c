// The plugin against a fake SpaceAnimalsRecomp: its init, the trace hook and the online overrides, run on the host.
// Guest addresses are host addresses (sar_plugin.h), so host buffers stand in for guest memory, and a "guest
// function" is a host SarGuestFn whose address the fake runtime calls.
//
//   python native/build_plugin.py --test
#include "../src/sfmp.h"
#include "../src/sar_ui.h"
#include "../src/ui_online.h"
#include "online/core.h"
#include "plat.h"
#include "plat_http.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); } } while (0)

SAR_PLUGIN_EXPORT int sar_plugin_init(const SarPluginApi *api, uint32_t api_version, const char **message);
int nettrace_entry_count(void);
const char *nettrace_entry_name(int i);
int netsock_count(void);
const char *netsock_name(int i);
void netsock_test_reset(void);
extern char netsock_test_node[256], netsock_test_service[32];
int sdkcrypto_count(void);
const char *sdkcrypto_name(int i);
SarGuestFn sdkcrypto_fn(int i);
int chat_count(void);
const char *chat_name(int i);

// ---- the fake runtime ----------------------------------------------------------------------------------------------
enum { MAX_OV = 256 };
static struct { char name[256]; SarGuestFn fn; } g_ov[MAX_OV];
static int g_nov;
static char g_settings[96][2][512];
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
// The mod's mode for a run (config.c): only SFMP_MODE asks for trace (the settings' `mode` only turns the mod off), so
// the scenarios that keep the game offline say so the dev loop's way.
static void mode_env(const char *v) { plat_setenv("SFMP_MODE", v); }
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
// the C library's errno and the game's heap, as host functions too
static int g_errno, g_mallocs, g_frees;
static void g_errno_fn(SarCpu *c) { c->x[0] = (uint64_t)(uintptr_t)&g_errno; }
static void g_malloc_fn(SarCpu *c) { g_mallocs++; c->x[0] = (uint64_t)(uintptr_t)malloc((size_t)c->x[0]); }
static void g_free_fn(SarCpu *c) { g_frees++; free((void *)(uintptr_t)c->x[0]); }
static uint64_t fk_guest_symbol(const char *name) {
    if (strstr(name, "CreateSystemEvent")) return (uint64_t)(uintptr_t)g_create_fn;
    if (strstr(name, "SignalSystemEvent")) return (uint64_t)(uintptr_t)g_signal_fn;
    if (!strcmp(name, "__errno_location")) return (uint64_t)(uintptr_t)g_errno_fn;
    if (!strcmp(name, "malloc")) return (uint64_t)(uintptr_t)g_malloc_fn;
    if (!strcmp(name, "free")) return (uint64_t)(uintptr_t)g_free_fn;
    return 0;
}

static SarPluginApi g_api_fake;
static char g_mod_dir[512];
static const char *g_hooks_path;
static const char *g_game_version = "2.0.0";

// the entries after `extension`: vector registers where the runtime keeps them, the fiber switch, guest memory
static int g_old_api, g_to_thread, g_guest_allocs, g_guest_frees;
static int fk_vreg_get(const SarCpu *c, int n, void *out) {
    if (n < 0 || n > 31) return 0;
    memcpy(out, (const uint8_t *)c + 352 + 16 * n, 16);
    return 1;
}
static int fk_vreg_set(SarCpu *c, int n, const void *in) {
    if (n < 0 || n > 31) return 0;
    memcpy((uint8_t *)c + 352 + 16 * n, in, 16);
    return 1;
}
static int fk_fiber_to_thread(SarCpu *c) { (void)c; g_to_thread++; return 1; }
static uint64_t fk_guest_alloc(size_t size) { g_guest_allocs++; return (uint64_t)(uintptr_t)calloc(1, size); }
static void fk_guest_free(uint64_t addr) { g_guest_frees++; free((void *)(uintptr_t)addr); }

static void reset(void) {
    g_nov = 0; g_nsettings = 0; g_original = NULL; g_nloaded = 0;
    netsock_test_reset();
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
    g_api_fake.setting_get = fk_setting_get;
    g_api_fake.notice = fk_notice;
    g_api_fake.on_exit = fk_on_exit;
    g_api_fake.setting_set = fk_setting_set;
    g_exit_cb = NULL;
    g_api_fake.module_base = fk_module_base;
    g_api_fake.guest_symbol = fk_guest_symbol;
    g_api_fake.vreg_get = fk_vreg_get;
    g_api_fake.vreg_set = fk_vreg_set;
    g_api_fake.fiber_to_thread = fk_fiber_to_thread;
    g_api_fake.guest_alloc = fk_guest_alloc;
    g_api_fake.guest_free = fk_guest_free;
    if (g_old_api) g_api_fake.size = offsetof(SarPluginApi, vreg_get);   // a runtime from before these entries
    set("update", "off");          // no release check against GitHub from the tests
    set("discord_shown", "1");     // the one-time invitation stays out of the notice checks
}

// ---- "the SDK's" getaddrinfo: records what it was asked --------------------------------------------------------------
static char g_seen_node[256], g_seen_service[32];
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
    mode_env("trace");
    const char *msg = NULL;
    CHECK(sar_plugin_init(&g_api_fake, 1, &msg) == 0);
    CHECK(g_nov == nettrace_entry_count() + sdkcrypto_count());   // the trace, and the SDK's crypto (always the mod's)
    CHECK(find("_ZN2nn4chat14GetChattingUidEv") == NULL && !chat_claims("_ZN2nn4chat10InitializeEv"));   // GameChat is answered in online mode only
    CHECK(find("_ZN2nn6socket5CloseEi") == NULL);   // trace without net=1: the sockets stay the runtime's (offline)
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

// Online whenever the game runs (config.c): whether it plays online is whether a server is chosen. The settings'
// `mode` only turns the mod off; `trace` there (the old "Online play" switch, off) is no reason to stay offline.
static void test_mode_setting(void) {
    reset();
    plat_setenv("SFMP_MODE", NULL);
    sfmp_config_load();
    CHECK(g_cfg.mode == SFMP_ONLINE);             // nothing set: online
    set("mode", "trace");
    sfmp_config_load();
    CHECK(g_cfg.mode == SFMP_ONLINE);
    reset();
    set("mode", "off");
    sfmp_config_load();
    CHECK(g_cfg.mode == SFMP_OFF);
    mode_env("trace");                            // the dev loop's trace, over any setting
    sfmp_config_load();
    CHECK(g_cfg.mode == SFMP_TRACE);
    plat_setenv("SFMP_MODE", NULL);
}

static void sdk_seven(SarCpu *c) { c->x[0] = 7; }
static void test_trace_net(void) {
    reset();
    mode_env("trace");
    set("net", "1");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    // the mod's network: every socket and nifm name it answers is overridden once, and nifm says "connected"
    int dup = 0;
    for (int i = 0; i < g_nov; i++)
        for (int j = i + 1; j < g_nov; j++) dup += !strcmp(g_ov[i].name, g_ov[j].name);
    CHECK(dup == 0);
    for (int i = 0; i < netsock_count(); i++) CHECK(find(netsock_name(i)) != NULL);
    SarGuestFn avail = find("_ZN2nn4nifm18IsNetworkAvailableEv"), ip = find("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE");
    CHECK(avail && ip);
    SarCpu c = {0};
    avail(&c);
    CHECK(c.x[0] == 1);
    uint8_t addr[4] = {0};
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)addr;
    ip(&c);
    CHECK(c.x[0] == 0 && addr[0] != 0);
    // the console maker's names are refused in trace mode too (no lobby to send them to)
    SarGuestFn gai = find("nnsocketGetAddrInfo");
    uint64_t res = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"t-1-lp1.lp1.t.npln.srv.nintendo.net";
    c.x[3] = (uint64_t)(uintptr_t)&res;
    netsock_test_node[0] = 0;
    gai(&c);
    CHECK(c.x[0] == 8 && res == 0 && netsock_test_node[0] == 0);
    // SwitchToFiber(0): the runtime's fiber_to_thread; any other fiber goes on to the SDK
    SarGuestFn sw = find("_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE");
    CHECK(sw != NULL);
    if (sw) {
        int before = g_to_thread;
        memset(&c, 0, sizeof c);
        sw(&c);
        CHECK(g_to_thread == before + (g_old_api ? 0 : 1));
        g_original = sdk_seven;
        memset(&c, 0, sizeof c);
        c.x[0] = 0x1000;
        sw(&c);
        CHECK(g_to_thread == before + (g_old_api ? 0 : 1) && c.x[0] == 7);
        g_original = NULL;
    }
    // a getaddrinfo answer: the runtime's guest memory, given back by freeaddrinfo (an older runtime: the game's heap)
    SarGuestFn fai = find("nnsocketFreeAddrInfo");
    int ga = g_guest_allocs, gf = g_guest_frees, ma = g_mallocs, mf = g_frees;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)"192.0.2.9";
    c.x[3] = (uint64_t)(uintptr_t)&res;
    gai(&c);
    CHECK(c.x[0] == 0 && res != 0);
    memset(&c, 0, sizeof c);
    c.x[0] = res;
    if (res && fai) fai(&c);
    CHECK(g_guest_allocs - ga == !g_old_api && g_guest_frees - gf == !g_old_api);
    CHECK(g_mallocs - ma == g_old_api && g_frees - mf == g_old_api);
}

// A self-signed DER stand-in: the plugin does not parse it, only carries it.
static const unsigned char kDer[] = {0x30, 0x82, 0x01, 0x0a, 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03};

static const unsigned char kServerDer[] = {0x30, 0x82, 0x01, 0x0b, 0xca, 0xfe, 1, 2, 3, 4, 5, 6};   // the fake seat server's (seat_with_ca.py)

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

// ---- netsock.c: names --------------------------------------------------------------------------------------------------
#define P(x) ((uint64_t)(uintptr_t)(x))
static void call3(SarGuestFn f, SarCpu *c, uint64_t a, uint64_t b, uint64_t d) {
    memset(c, 0, sizeof *c);
    c->x[0] = a; c->x[1] = b; c->x[2] = d;
    f(c);
}
static void test_online_names(void) {
    SarGuestFn gai = find("nnsocketGetAddrInfo"), gai2 = find("_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_");
    SarGuestFn gai3 = find("getaddrinfo"), fai = find("nnsocketFreeAddrInfo");
    CHECK(gai && gai2 && gai3 && fai);
    if (!gai || !gai2 || !gai3 || !fai) return;
    SarCpu c;
    // NPLN names go to the lobby, with the lobby's port; the answer is the game's addrinfo, in network order, in one
    // block of the game's heap
    SarGuestFn all[3] = {gai, gai2, gai3};
    for (int k = 0; k < 3; k++) {
        uint64_t res = 0;
        int mallocs = g_guest_allocs, frees = g_guest_frees, game_mallocs = g_mallocs;
        uint8_t hints[0x30] = {0};
        hints[8] = 1;   // SOCK_STREAM
        memset(&c, 0, sizeof c);
        c.x[0] = P("t-1a2b-lp1.lp1.t.npln.srv.nintendo.net"); c.x[1] = P("443"); c.x[2] = P(hints); c.x[3] = P(&res);
        all[k](&c);
        CHECK(c.x[0] == 0 && res != 0);
        CHECK(!strcmp(netsock_test_node, "127.0.0.1") && !strcmp(netsock_test_service, "8905"));
        CHECK(g_guest_allocs == mallocs + 1 && g_mallocs == game_mallocs);   // never the game's malloc
        if (res) {
            const uint8_t *ai = (const uint8_t *)(uintptr_t)res;
            int32_t family, socktype; uint32_t alen; uint64_t sap, next;
            memcpy(&family, ai + 4, 4); memcpy(&socktype, ai + 8, 4); memcpy(&alen, ai + 0x10, 4);
            memcpy(&sap, ai + 0x20, 8); memcpy(&next, ai + 0x28, 8);
            CHECK(family == 2 && socktype == 1 && alen == 16 && sap != 0 && next == 0);
            const uint8_t *sa = (const uint8_t *)(uintptr_t)sap;
            CHECK(sa[0] == 16 && sa[1] == 2);
            CHECK(sa[2] == (g_cfg.port >> 8) && sa[3] == (g_cfg.port & 0xff));
            CHECK(sa[4] == 127 && sa[5] == 0 && sa[6] == 0 && sa[7] == 1);
            call3(fai, &c, res, 0, 0);
            CHECK(g_guest_frees == frees + 1);
        }
    }
    // the console maker's other names are refused, never resolved
    uint64_t res = 0;
    netsock_test_node[0] = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = P("receive-lp1.dg.srv.nintendo.net"); c.x[3] = P(&res);
    gai(&c);
    CHECK(netsock_test_node[0] == 0 && c.x[0] == 8 && res == 0);
    // other names go to the host's resolver as they are (the tests resolve no name: EAI_NONAME)
    memset(&c, 0, sizeof c);
    c.x[0] = P("turn.example.org"); c.x[1] = P("3478"); c.x[3] = P(&res);
    gai(&c);
    CHECK(!strcmp(netsock_test_node, "turn.example.org") && !strcmp(netsock_test_service, "3478") && c.x[0] == 8);
    // a literal resolves to itself; an IPv6-only question has no answer
    memset(&c, 0, sizeof c);
    c.x[0] = P("192.0.2.9"); c.x[1] = P("80"); c.x[3] = P(&res);
    gai(&c);
    CHECK(c.x[0] == 0 && res != 0);
    if (res) {
        uint64_t sap; memcpy(&sap, (const uint8_t *)(uintptr_t)res + 0x20, 8);
        const uint8_t *sa = (const uint8_t *)(uintptr_t)sap;
        CHECK(sa[2] == 0 && sa[3] == 80 && sa[4] == 192 && sa[7] == 9);
        call3(fai, &c, res, 0, 0);
    }
    uint8_t hints6[0x30] = {0};
    hints6[4] = 28;
    memset(&c, 0, sizeof c);
    c.x[0] = P("192.0.2.9"); c.x[2] = P(hints6); c.x[3] = P(&res);
    gai(&c);
    CHECK(c.x[0] == 8);
    // gethostbyname: the lobby for an NPLN name, nothing for the console maker's others
    SarGuestFn ghn = find("_ZN2nn6socket16GetHostEntByNameEPKc");
    CHECK(ghn != NULL);
    if (ghn) {
        call3(ghn, &c, P("gamesync.npln.nintendo.net"), 0, 0);
        CHECK(c.x[0] != 0);
        if (c.x[0]) {
            const uint8_t *h = (const uint8_t *)(uintptr_t)c.x[0];
            int32_t type, len; uint64_t list, first;
            memcpy(&type, h + 0x10, 4); memcpy(&len, h + 0x14, 4); memcpy(&list, h + 0x18, 8);
            memcpy(&first, (const void *)(uintptr_t)list, 8);
            CHECK(type == 2 && len == 4 && first && !memcmp((const void *)(uintptr_t)first, "\x7f\0\0\1", 4));
        }
        call3(ghn, &c, P("ctest.cdn.nintendo.net"), 0, 0);
        CHECK(c.x[0] == 0);
    }
}

// ---- netsock.c: sockets, on the host's loopback ------------------------------------------------------------------------
typedef struct { int32_t fd; int16_t events, revents; } TPoll;
static int64_t ret(const SarCpu *c) { return (int64_t)(int32_t)c->x[0]; }
static void test_sockets(void) {
    SarGuestFn sock = find("nnsocketSocket"), bnd = find("nnsocketBind"), lst = find("nnsocketListen");
    SarGuestFn gsn = find("nnsocketGetSockName"), con = find("nnsocketConnect"), fcn = find("nnsocketFcntl");
    SarGuestFn pol = find("nnsocketPoll"), acc = find("nnsocketAccept"), smsg = find("nnsocketSendMsg");
    SarGuestFn rmsg = find("nnsocketRecvMsg"), rcv = find("_ZN2nn6socket4RecvEiPvmi"), snd = find("_ZN2nn6socket4SendEiPKvmi");
    SarGuestFn sso = find("nnsocketSetSockOpt"), gso = find("nnsocketGetSockOpt"), cls = find("nnsocketClose");
    SarGuestFn lerr = find("_ZN2nn6socket12GetLastErrorEv"), lclose = find("close"), sel = find("_ZN2nn6socket6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE");
    SarGuestFn efd = find("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE"), efr = find("_ZN2nn6socket11EventFdReadEiPm");
    SarGuestFn efw = find("_ZN2nn6socket12EventFdWriteEim"), sto = find("_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj");
    SarGuestFn rfr = find("_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj");
    CHECK(sock && bnd && lst && gsn && con && fcn && pol && acc && smsg && rmsg && rcv && snd && sso && gso && cls && lerr &&
          lclose && sel && efd && efr && efw && sto && rfr);
    if (!sock || !bnd || !lst || !gsn || !con || !fcn || !pol || !acc || !smsg || !rmsg || !rcv || !snd || !sso || !gso ||
        !cls || !lerr || !lclose || !sel || !efd || !efr || !efw || !sto || !rfr) return;
    SarCpu c;
    // IPv6 sockets are refused (gRPC falls back to IPv4), with the game's errno in the C library's
    g_errno = 0;
    call3(sock, &c, 28, 1, 6);
    CHECK(ret(&c) == -1 && g_errno == 97);
    memset(&c, 0, sizeof c);
    lerr(&c);
    CHECK(c.x[0] == 97);
    // a listener on the loopback, a non-blocking client
    call3(sock, &c, 2, 1, 6);
    int srv = (int)ret(&c);
    CHECK(srv >= 256);
    uint8_t addr[16] = {16, 2, 0, 0, 127, 0, 0, 1}, got[16] = {0};
    uint32_t len = sizeof got;
    call3(bnd, &c, (uint64_t)srv, P(addr), 16);
    CHECK(ret(&c) == 0);
    call3(lst, &c, (uint64_t)srv, 4, 0);
    CHECK(ret(&c) == 0);
    call3(gsn, &c, (uint64_t)srv, P(got), P(&len));
    CHECK(ret(&c) == 0 && len == 16 && got[0] == 16 && got[1] == 2 && got[4] == 127 && (got[2] | got[3]));
    call3(sock, &c, 2, 1, 6);
    int cli = (int)ret(&c);
    CHECK(cli >= 256 && cli != srv);
    call3(fcn, &c, (uint64_t)cli, 4, 0x800);
    CHECK(ret(&c) == 0);
    call3(fcn, &c, (uint64_t)cli, 3, 0);
    CHECK(ret(&c) == 0x800);
    g_errno = 0;
    call3(con, &c, (uint64_t)cli, P(got), 16);
    CHECK(ret(&c) == 0 || (ret(&c) == -1 && g_errno == 115));   // EINPROGRESS, as Linux says it
    TPoll p = {srv, 1, 0};
    call3(pol, &c, P(&p), 1, 3000);
    CHECK(ret(&c) == 1 && (p.revents & 1));
    uint8_t peer[16] = {0};
    len = sizeof peer;
    call3(acc, &c, (uint64_t)srv, P(peer), P(&len));
    int conn = (int)ret(&c);
    CHECK(conn >= 256 && len == 16 && peer[1] == 2 && peer[4] == 127);
    p = (TPoll){cli, 4, 0};
    call3(pol, &c, P(&p), 1, 3000);
    CHECK(ret(&c) == 1 && (p.revents & 4));
    p = (TPoll){conn, 0, 0};   // no event asked: nothing, and no error
    call3(pol, &c, P(&p), 1, 0);
    CHECK(ret(&c) == 0 && p.revents == 0);
    // a TCP socket bound to "any address" stays on the loopback (the game's own socket pairs)
    {
        uint8_t any[16] = {16, 2}, where[16] = {0};
        uint32_t wl = sizeof where;
        call3(sock, &c, 2, 1, 6);
        int t = (int)ret(&c);
        call3(bnd, &c, (uint64_t)t, P(any), 16);
        CHECK(ret(&c) == 0);
        call3(gsn, &c, (uint64_t)t, P(where), P(&wl));
        CHECK(ret(&c) == 0 && where[4] == 127 && where[7] == 1);
        call3(cls, &c, (uint64_t)t, 0, 0);
    }
    int so_error = -1;
    len = sizeof so_error;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)cli; c.x[1] = 0xffff; c.x[2] = 0x1007; c.x[3] = P(&so_error); c.x[4] = P(&len);
    gso(&c);
    CHECK(ret(&c) == 0 && so_error == 0);
    // nothing to read yet: EAGAIN on the non-blocking socket, and with MSG_DONTWAIT on the blocking one
    char buf[32];
    g_errno = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)cli; c.x[1] = P(buf); c.x[2] = sizeof buf;
    rcv(&c);
    CHECK(ret(&c) == -1 && g_errno == 11);
    g_errno = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)conn; c.x[1] = P(buf); c.x[2] = sizeof buf; c.x[3] = 0x80;
    rcv(&c);
    CHECK(ret(&c) == -1 && g_errno == 11);
    // sendmsg in two pieces, recvmsg into two pieces (gRPC's way)
    struct { uint64_t base, len; } iov[2] = {{P("hello "), 6}, {P("world"), 5}};
    uint8_t msg[0x30] = {0};
    uint64_t iovp = P(iov);
    int32_t two = 2;
    memcpy(msg + 0x10, &iovp, 8); memcpy(msg + 0x18, &two, 4);
    call3(smsg, &c, (uint64_t)cli, P(msg), 0);
    CHECK(ret(&c) == 11);
    p = (TPoll){conn, 1, 0};
    call3(pol, &c, P(&p), 1, 3000);
    CHECK(ret(&c) == 1 && p.revents == 1);
    char a1[4] = {0}, a2[16] = {0};
    struct { uint64_t base, len; } riov[2] = {{P(a1), sizeof a1}, {P(a2), sizeof a2}};
    uint8_t rm[0x30];
    memset(rm, 0xee, sizeof rm);
    iovp = P(riov);
    memset(rm, 0, 0x10);
    memcpy(rm + 0x10, &iovp, 8); memcpy(rm + 0x18, &two, 4);
    call3(rmsg, &c, (uint64_t)conn, P(rm), 0);
    CHECK(ret(&c) == 11 && !memcmp(a1, "hell", 4) && !memcmp(a2, "o world", 7));
    uint32_t ctl; memcpy(&ctl, rm + 0x28, 4);
    CHECK(ctl == 0);
    // select says the same as poll
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)conn; c.x[1] = P("ok"); c.x[2] = 2;
    snd(&c);
    CHECK(ret(&c) == 2);
    uint8_t rset[128] = {0}, wset[128] = {0};
    int64_t tv[2] = {3, 0};
    rset[cli >> 3] |= (uint8_t)(1 << (cli & 7));
    rset[srv >> 3] |= (uint8_t)(1 << (srv & 7));
    wset[cli >> 3] |= (uint8_t)(1 << (cli & 7));
    memset(&c, 0, sizeof c);
    c.x[0] = 1024; c.x[1] = P(rset); c.x[2] = P(wset); c.x[4] = P(tv);
    sel(&c);
    CHECK(ret(&c) == 2 && (rset[cli >> 3] >> (cli & 7) & 1) && !(rset[srv >> 3] >> (srv & 7) & 1) && (wset[cli >> 3] >> (cli & 7) & 1));
    // an option set is read back as set (gRPC checks TCP_NODELAY so)
    int one = 1, back = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)cli; c.x[1] = 6; c.x[2] = 1; c.x[3] = P(&one); c.x[4] = sizeof one;
    sso(&c);
    CHECK(ret(&c) == 0);
    len = sizeof back;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)cli; c.x[1] = 6; c.x[2] = 1; c.x[3] = P(&back); c.x[4] = P(&len);
    gso(&c);
    CHECK(ret(&c) == 0 && back == 1 && len == sizeof back);
    // UDP: a datagram to a bound socket, with where it came from
    call3(sock, &c, 2, 2, 17);
    int u1 = (int)ret(&c);
    call3(sock, &c, 2, 2, 17);
    int u2 = (int)ret(&c);
    call3(bnd, &c, (uint64_t)u1, P(addr), 16);
    call3(bnd, &c, (uint64_t)u2, P(addr), 16);
    uint8_t a_u1[16] = {0}, a_u2[16] = {0}, from[16] = {0};
    len = 16; call3(gsn, &c, (uint64_t)u1, P(a_u1), P(&len));
    len = 16; call3(gsn, &c, (uint64_t)u2, P(a_u2), P(&len));
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)u2; c.x[1] = P("ping"); c.x[2] = 4; c.x[4] = P(a_u1); c.x[5] = 16;
    sto(&c);
    CHECK(ret(&c) == 4);
    p = (TPoll){u1, 1, 0};
    call3(pol, &c, P(&p), 1, 3000);
    CHECK(ret(&c) == 1);
    len = sizeof from;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)u1; c.x[1] = P(buf); c.x[2] = sizeof buf; c.x[4] = P(from); c.x[5] = P(&len);
    rfr(&c);
    CHECK(ret(&c) == 4 && !memcmp(buf, "ping", 4) && len == 16 && !memcmp(from, a_u2, 8));
    // an eventfd polls with the sockets: readable while its count is not 0
    call3(efd, &c, 0, 0x800, 0);
    int ev = (int)ret(&c);
    CHECK(ev >= 256);
    uint64_t count = 0;
    g_errno = 0;
    call3(efr, &c, (uint64_t)ev, P(&count), 0);
    CHECK(ret(&c) == -1 && g_errno == 11);
    TPoll two_fds[2] = {{ev, 1, 0}, {u1, 1, 0}};
    call3(pol, &c, P(two_fds), 2, 0);
    CHECK(ret(&c) == 0);
    call3(efw, &c, (uint64_t)ev, 3, 0);
    call3(efw, &c, (uint64_t)ev, 4, 0);
    CHECK(ret(&c) == 0);
    call3(pol, &c, P(two_fds), 2, 3000);
    CHECK(ret(&c) == 1 && two_fds[0].revents == 1 && two_fds[1].revents == 0);
    call3(efr, &c, (uint64_t)ev, P(&count), 0);
    CHECK(ret(&c) == 0 && count == 7);
    call3(pol, &c, P(two_fds), 2, 0);
    CHECK(ret(&c) == 0);
    // a UDP socket bound to the host's own address (an ICE socket) reaches a server named by the loopback, and the
    // answer comes back from the loopback address it wrote to
    {
        SarGuestFn pip = find("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE");
        uint8_t host[4] = {127, 0, 0, 1};
        memset(&c, 0, sizeof c);
        c.x[0] = P(host);
        if (pip) pip(&c);
        if (pip && host[0] != 127) {
            uint8_t any[16] = {16, 2}, mine[16] = {16, 2, 0, 0, host[0], host[1], host[2], host[3]}, s_at[16] = {0}, f2[16] = {0};
            call3(sock, &c, 2, 2, 17);
            int us = (int)ret(&c);
            call3(sock, &c, 2, 2, 17);
            int uc = (int)ret(&c);
            call3(bnd, &c, (uint64_t)us, P(any), 16);
            CHECK(ret(&c) == 0);
            call3(bnd, &c, (uint64_t)uc, P(mine), 16);
            CHECK(ret(&c) == 0);
            len = 16; call3(gsn, &c, (uint64_t)us, P(s_at), P(&len));
            uint8_t lo[16] = {16, 2, s_at[2], s_at[3], 127, 0, 0, 1};
            memset(&c, 0, sizeof c);
            c.x[0] = (uint64_t)uc; c.x[1] = P("stun"); c.x[2] = 4; c.x[4] = P(lo); c.x[5] = 16;
            sto(&c);
            CHECK(ret(&c) == 4);
            p = (TPoll){us, 1, 0};
            call3(pol, &c, P(&p), 1, 3000);
            CHECK(ret(&c) == 1);
            len = sizeof f2;
            memset(&c, 0, sizeof c);
            c.x[0] = (uint64_t)us; c.x[1] = P(buf); c.x[2] = sizeof buf; c.x[4] = P(f2); c.x[5] = P(&len);
            rfr(&c);
            CHECK(ret(&c) == 4 && !memcmp(f2 + 4, host, 4));
            memset(&c, 0, sizeof c);
            c.x[0] = (uint64_t)us; c.x[1] = P("back"); c.x[2] = 4; c.x[4] = P(f2); c.x[5] = 16;
            sto(&c);
            CHECK(ret(&c) == 4);
            p = (TPoll){uc, 1, 0};
            call3(pol, &c, P(&p), 1, 3000);
            CHECK(ret(&c) == 1);
            len = sizeof f2;
            memset(&c, 0, sizeof c);
            c.x[0] = (uint64_t)uc; c.x[1] = P(buf); c.x[2] = sizeof buf; c.x[4] = P(f2); c.x[5] = P(&len);
            rfr(&c);
            CHECK(ret(&c) == 4 && !memcmp(buf, "back", 4) && !memcmp(f2, lo, 8));
            call3(cls, &c, (uint64_t)us, 0, 0);
            call3(cls, &c, (uint64_t)uc, 0, 0);
        }
    }
    // getifaddrs, as the P2P layer asks it (sysctl NET_RT_IFLISTL): one running interface with an IPv4 address
    {
        SarGuestFn sys = find("nnsocketSysctl");
        CHECK(sys != NULL);
        int32_t mib[6] = {4, 17, 0, 0, 5, 0};
        uint64_t need = 0;
        uint8_t list[256] = {0};
        memset(&c, 0, sizeof c);
        c.x[0] = P(mib); c.x[1] = 6; c.x[3] = P(&need);
        if (sys) sys(&c);
        CHECK(ret(&c) == 0 && need == 136);
        uint64_t room = 8;
        g_errno = 0;
        memset(&c, 0, sizeof c);
        c.x[0] = P(mib); c.x[1] = 6; c.x[2] = P(list); c.x[3] = P(&room);
        if (sys) sys(&c);
        CHECK(ret(&c) == -1 && g_errno == 12);   // ENOMEM: the C library asks again
        room = sizeof list;
        memset(&c, 0, sizeof c);
        c.x[0] = P(mib); c.x[1] = 6; c.x[2] = P(list); c.x[3] = P(&room);
        if (sys) sys(&c);
        CHECK(ret(&c) == 0 && room == 136);
        const uint8_t *m = list, *dl = m + m[16], *a = list + m[0];
        CHECK(m[0] == 56 && m[2] == 5 && m[3] == 0x0e && (m[4] & 0x10) && (m[8] & 0x40) && m[12] == 1 && m[m[18] + 7] == 8);
        CHECK(dl[0] == 24 && dl[1] == 18 && dl[5] == 3 && !memcmp(dl + 8, "wl0", 3));
        CHECK(a[0] == 80 && a[2] == 5 && a[3] == 0x0c && a[4] == 0xa4 && a[12] == 1 && a[a[18] + 7] == 8);
        const uint8_t *mask = a + a[16], *ip = mask + 16, *brd = ip + 16;
        CHECK(mask[0] == 16 && mask[1] == 2 && mask[4] == 255 && ip[0] == 16 && ip[1] == 2 && ip[4] != 0 && brd[1] == 2);
        CHECK(a + a[0] == list + room);
        mib[4] = 3;   // any other question: not supported
        g_errno = 0;
        memset(&c, 0, sizeof c);
        c.x[0] = P(mib); c.x[1] = 6; c.x[2] = P(list); c.x[3] = P(&room);
        if (sys) sys(&c);
        CHECK(ret(&c) == -1 && g_errno == 95);
    }
    // closing: the mod's descriptors here, anything else (a file of the C library's) goes on to the SDK
    int fds[6] = {srv, cli, conn, u1, u2, ev};
    for (int i = 0; i < 6; i++) {
        call3(i & 1 ? cls : lclose, &c, (uint64_t)fds[i], 0, 0);
        CHECK(ret(&c) == 0);
    }
    g_errno = 0;
    call3(cls, &c, (uint64_t)cli, 0, 0);
    CHECK(ret(&c) == -1 && g_errno == 9);
    p = (TPoll){cli, 1, 0};
    call3(pol, &c, P(&p), 1, 0);
    CHECK(ret(&c) == 1 && p.revents == 0x20);
    g_original = sdk_seven;
    call3(lclose, &c, 5, 0, 0);
    CHECK(c.x[0] == 7);
    g_original = NULL;
}

// GameChat (chat.c), in online mode: the session is the mod's, the player in no chat until a room is set
static void test_chat(void) {
    for (int i = 0; i < chat_count(); i++) CHECK(find(chat_name(i)) != NULL && chat_claims(chat_name(i)));
    CHECK(!chat_claims("_ZN2nn4chat25StartLocalCameraStreamingEv"));   // the camera stays the runtime's
    SarGuestFn init = find("_ZN2nn4chat10InitializeEv"), uid = find("_ZN2nn4chat14GetChattingUidEv");
    SarGuestFn room = find("_ZN2nn4chat11GetRoomInfoEPNS0_8RoomInfoE"), start = find("_ZN2nn4chat13ShowChatStartERKNS_7account3UidE");
    SarGuestFn levels = find("_ZN2nn4chat22GetRealtimeAudioLevelsEPNS0_10AudioLevelEiPKNS_7account23NetworkServiceAccountIdEi");
    SarGuestFn setk = find("_ZN2nn4chat13SetSharingKeyERKNS0_10SharingKeyE"), clrk = find("_ZN2nn4chat15ClearSharingKeyEv");
    CHECK(init && uid && room && start && levels && setk && clrk);
    if (!(init && uid && room && start && levels && setk && clrk)) return;
    SarCpu c;
    memset(&c, 0xee, sizeof c);
    init(&c);
    CHECK(c.x[0] == 0);
    // in no chat: a Uid of zeroes in both registers, and a room that fails and leaves zeroes, not the caller's stack
    memset(&c, 0xee, sizeof c);
    uid(&c);
    CHECK(c.x[0] == 0 && c.x[1] == 0);
    uint8_t info[CHAT_ROOM_SIZE + 8], zero[CHAT_ROOM_SIZE] = {0};
    memset(info, 0xaa, sizeof info);
    memset(&c, 0, sizeof c);
    c.x[0] = P(info);
    room(&c);
    CHECK((uint32_t)c.x[0] != 0 && !memcmp(info, zero, CHAT_ROOM_SIZE) && info[CHAT_ROOM_SIZE] == 0xaa);
    memset(&c, 0, sizeof c);
    room(&c);   // a null pointer is survived
    CHECK((uint32_t)c.x[0] != 0);
    // the system's chat screen: closed by the player (nn::chat::ResultCancelledByUi)
    memset(&c, 0, sizeof c);
    start(&c);
    CHECK((c.x[0] & 0x3fffff) == 0x32e2);
    // levels: silence, and only as many as asked
    uint32_t lv[13];
    memset(lv, 0xff, sizeof lv);
    memset(&c, 0, sizeof c);
    c.x[0] = P(lv); c.x[1] = 12; c.x[3] = 12;
    levels(&c);
    CHECK(lv[0] == 0 && lv[11] == 0 && lv[12] == 0xffffffffu);
    // the sharing key: kept as the game gave it, at most 39 characters
    char key[40] = "0a1b2c3d-session", got[64];
    memset(&c, 0, sizeof c);
    c.x[0] = P(key);
    setk(&c);
    CHECK(chat_sharing_key(got, sizeof got) == strlen(key) && !strcmp(got, key));
    memset(key, 'k', sizeof key);   // no terminator
    c.x[0] = P(key);
    setk(&c);
    CHECK(chat_sharing_key(got, sizeof got) == 39 && got[38] == 'k' && got[39] == 0);
    CHECK(chat_sharing_key(got, 4) == 3 && got[3] == 0);
    clrk(&c);
    CHECK(chat_sharing_key(got, sizeof got) == 0 && got[0] == 0);

    // the room's layout: the player at +0x28 / +0x30, the count at +0x38, members every 0x10 from +0x40, cameras first
    ChatMember m[16] = {{0x1111, 0}, {0x2222, 1}, {0, 1}, {0x9999, 1}, {0x2222, 1}, {0x3333, 1}};
    uint8_t r[CHAT_ROOM_SIZE];
    CHECK(chat_room_encode(r, 0x9999, 1, m, 6) == 3);
    uint64_t a;
    int32_t n;
    memcpy(&a, r + 0x28, 8); memcpy(&n, r + 0x38, 4);
    CHECK(a == 0x9999 && r[0x30] == 1 && n == 3);
    memcpy(&a, r + 0x40, 8); CHECK(a == 0x2222 && r[0x48] == 1);
    memcpy(&a, r + 0x50, 8); CHECK(a == 0x3333 && r[0x58] == 1);
    memcpy(&a, r + 0x60, 8); CHECK(a == 0x1111 && r[0x68] == 0);
    for (int i = 0; i < 16; i++) m[i] = (ChatMember){0x100u + (unsigned)i, 0};
    CHECK(chat_room_encode(r, 1, 0, m, 16) == CHAT_ROOM_MEMBERS);   // never past the structure
    memcpy(&a, r + 0x40 + 10 * 0x10, 8);
    CHECK(a == 0x10a && r[0x30] == 0);
    CHECK(chat_room_encode(r, 1, 0, NULL, 3) == 0);

    // in a chat: the Uid, and the room as set
    unsigned char me[16];
    for (int i = 0; i < 16; i++) me[i] = (unsigned char)(i + 1);
    m[0] = (ChatMember){0x5555, 1};
    chat_room_set(me, 0x4444, 0, m, 1);
    memset(&c, 0, sizeof c);
    uid(&c);
    CHECK(!memcmp(&c.x[0], me, 8) && !memcmp(&c.x[1], me + 8, 8));
    memset(info, 0xaa, sizeof info);
    memset(&c, 0, sizeof c);
    c.x[0] = P(info);
    room(&c);
    memcpy(&a, info + 0x28, 8); memcpy(&n, info + 0x38, 4);
    CHECK(c.x[0] == 0 && a == 0x4444 && n == 1 && info[0x48] == 1 && info[CHAT_ROOM_SIZE] == 0xaa);
    chat_room_set(NULL, 0, 0, NULL, 0);   // left: as at start
    memset(&c, 0xee, sizeof c);
    uid(&c);
    CHECK(c.x[0] == 0 && c.x[1] == 0);
}
static void test_online_mode(void) {
    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    mode_env("online");
    set("server", "127.0.0.1:8905");
    set("name", "Fox");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_nloaded == 3);   // online's events, the plugin's own (the fiber parts only on a runtime without fiber_to_thread)
    test_online_names();
    test_sockets();
    SarCpu c = {0};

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
    CHECK(nsa == 0x55c70584abe756d4ull);   // uuid5(URL, "starfoxmp-user/fox")'s first 8 bytes: the display name, without a gamertag
    // with a gamertag (a seat server and pin_name) the id is the gamertag's, as the lobby derives it from the seat
    // ticket's name (rust/rules/tests/flow.rs has the same number); case does not count
#ifdef _WIN32
    _putenv("SFMP_SEAT=http://127.0.0.1:1");
    _putenv("SFMP_PIN_NAME=FoxMcCloud");
#else
    setenv("SFMP_SEAT", "http://127.0.0.1:1", 1);
    setenv("SFMP_PIN_NAME", "FoxMcCloud", 1);
#endif
    c.x[0] = (uint64_t)(uintptr_t)&nsa;
    id(&c);
    CHECK(nsa == 0x3f1ae3c2e9b45da0ull);   // user id 3f1ae3c2-e9b4-5da0-af42-87455e0201c4
#ifdef _WIN32
    _putenv("SFMP_PIN_NAME=FOXMCCLOUD");
#else
    setenv("SFMP_PIN_NAME", "FOXMCCLOUD", 1);
#endif
    c.x[0] = (uint64_t)(uintptr_t)&nsa;
    id(&c);
    CHECK(nsa == 0x3f1ae3c2e9b45da0ull);   // user id 3f1ae3c2-e9b4-5da0-af42-87455e0201c4
#ifdef _WIN32
    _putenv("SFMP_PIN_NAME=x");            // no gamertag: the display name again
#else
    setenv("SFMP_PIN_NAME", "x", 1);
#endif
    c.x[0] = (uint64_t)(uintptr_t)&nsa;
    id(&c);
    CHECK(nsa == 0x55c70584abe756d4ull);
#ifdef _WIN32
    _putenv("SFMP_SEAT=");
    _putenv("SFMP_PIN_NAME=");
#else
    unsetenv("SFMP_SEAT");
    unsetenv("SFMP_PIN_NAME");
#endif
    SarGuestFn tok = find("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE");
    char tbuf[128] = {0};
    uint64_t tlen = 0;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&tlen;
    c.x[1] = (uint64_t)(uintptr_t)tbuf;
    c.x[2] = sizeof tbuf;
    tok(&c);
    static const char kTok1[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwiLCJpc3MiOiJzdGFyZm94bXAifQ.";
    CHECK(tlen == strlen(kTok1) && !memcmp(tbuf, kTok1, tlen));

    // ONLINE BATTLE: no account screen answer but for a player with a seat, or the dev loop's lobby and ticket
    SarGuestFn avail = find("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE");
    int dev_lobby = g_cfg.server_set, fixed = online_lobby_fixed();
    g_cfg.server_set = 0;
    g_notice[0] = 0;
    avail(&c);
    CHECK(c.x[0] == 0x27c && strstr(g_notice, "choose a server and a gamertag") && online_lobby_fixed() == fixed);
    snprintf(g_cfg.ticket, sizeof g_cfg.ticket, "sfmp1.x");
    avail(&c);
    CHECK(c.x[0] == 0);
    g_cfg.ticket[0] = 0;
    g_cfg.server_set = 1;
    avail(&c);
    CHECK(c.x[0] == 0);
    g_cfg.server_set = dev_lobby;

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

    test_chat();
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
    mode_env("online");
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
    static const char kTok2[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwtMiIsImlzcyI6InN0YXJmb3htcCJ9.";
    CHECK(tlen == strlen(kTok2) && !memcmp(tbuf, kTok2, tlen));
}

static void test_online_without_ca(void) {
    reset();
    mode_env("online");
    set("ca", "Z:/nowhere/none.pem");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_cfg.mode == SFMP_ONLINE && find("_ZN2nn6socket5CloseEi") != NULL);   // a fresh install: online, the CA comes with the seat
    CHECK(strstr(g_notice, "not set up") == NULL);
    // no server gave one: the game is told there is none, and trusts nothing
    SarGuestFn certs = find("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj");
    uint8_t buf[64];
    uint64_t out = 0;
    SarCpu c = {0};
    c.x[0] = (uint64_t)(uintptr_t)&out, c.x[1] = (uint64_t)(uintptr_t)buf, c.x[2] = sizeof buf;
    if (certs) certs(&c);
    CHECK(certs && c.x[0] == (uint64_t)-1 && out == 0);
    CHECK(online_set_ca("no certificate") == 0 && online_set_ca(NULL) == 0);
}

static void test_other_game_version(void) {
    g_game_version = "1.0.0";
    reset();
    mode_env("trace");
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
#define DISCORD_INVITE_SET 1   // features.c has SpaceAnimalsMP's invite
#endif
static void test_features(void) {
    reset();
    g_nsettings = 0;   // a first start: no discord_shown
    set("update", "off");
    mode_env("trace");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    // nothing about Discord at the start: the welcome waits for the first visit to the ONLINE tab
    CHECK(strstr(g_notice, "Discord") == NULL && !setting_is("discord_shown", "1"));
    g_notice[0] = 0;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(strstr(g_notice, "Discord") == NULL);          // once only

    reset();
    char ca[600];
    snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
    write_pem(ca);
    mode_env("online");
    set("server", "auto");
    set("beholder", "http://127.0.0.1:9/");                // nothing listens: the list fails, the lobby stays
    set("debug", "1");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_cfg.server_auto == 1 && g_cfg.verbose == 1);
    CHECK(features_debug_mode() == 1);
    CHECK(!strcmp(g_cfg.server, "127.0.0.1"));
    CHECK(online_set_lobby("192.0.2.7", 0) == 1);          // the browser may move it before the first lookup
    SarGuestFn gai = find("nnsocketGetAddrInfo"), fai = find("nnsocketFreeAddrInfo");
    uint64_t res = 0;
    SarCpu c = {0};
    c.x[0] = (uint64_t)(uintptr_t)"gamesync.npln.nintendo.net";
    c.x[1] = (uint64_t)(uintptr_t)"443";
    c.x[3] = (uint64_t)(uintptr_t)&res;
    gai(&c);
    CHECK(c.x[0] == 0 && res != 0);
    CHECK(!strcmp(netsock_test_node, "192.0.2.7") && !strcmp(netsock_test_service, "8905"));
    memset(&c, 0, sizeof c);
    c.x[0] = res;
    fai(&c);
    CHECK(online_set_lobby("198.51.100.1", 0) == 0);       // and never after
    CHECK(!strcmp(g_cfg.server, "192.0.2.7"));
    CHECK(online_set_lobby("", 0) == 0);

    // bug_report = 1: the zip is saved at the close, and the setting cleared
    reset();
    mode_env("trace");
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
    g_api_fake.call_original = NULL;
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
    // the server's order: keys alphabetical, "data" before "from"
    CHECK(invite_parse("{\"invites\":[{\"at\":7,\"data\":\"c0de\",\"from\":\"FoxMcCloud\"}]}", inv_each) == 1);
    CHECK(!strcmp(g_inv_from, "FoxMcCloud") && g_inv_len == 2 && g_inv_data[0] == 0xc0);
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

// ---- sdkcrypto.c: the SDK's nn::crypto functions against the standards' vectors -------------------------------------------
// The objects are laid out as the SDK's (sdkcrypto.c's header); the overrides are called as the game calls them.
static void hex(uint8_t *out, const char *h) {
    for (size_t i = 0; h[2 * i]; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}
static int is_hex(const uint8_t *b, const char *h) {
    uint8_t want[128];
    hex(want, h);
    return !memcmp(b, want, strlen(h) / 2);
}
#define CR "_ZN2nn6crypto6detail"
static SarGuestFn g_enc128;
static void block_enc128(SarCpu *c) {   // a mode object's block function: fn(dst, src, cipher)
    uint64_t dst = c->x[0], src = c->x[1], cipher = c->x[2];
    c->x[0] = cipher; c->x[1] = dst; c->x[2] = 16; c->x[3] = src; c->x[4] = 16;
    g_enc128(c);
}
static void run5(SarGuestFn f, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t g) {
    SarCpu c = {0};
    c.x[0] = a; c.x[1] = b; c.x[2] = d; c.x[3] = e; c.x[4] = g;
    f(&c);
}
static void test_crypto(void) {
    reset();
    mode_env("trace");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    for (int i = 0; i < sdkcrypto_count(); i++) CHECK(find(sdkcrypto_name(i)) == sdkcrypto_fn(i));
    CHECK(sdkcrypto_count() == 27);
    // each is called directly inside the sdk: it must be in the mod's hooks.txt (argv[2]), with the unnamed multiply
    if (g_hooks_path) {
        static char hooks[16384];
        FILE *hf = fopen(g_hooks_path, "rb");
        CHECK(hf != NULL);
        size_t hn = hf ? fread(hooks, 1, sizeof hooks - 1, hf) : 0;
        if (hf) fclose(hf);
        hooks[hn] = 0;
        for (int i = 0; i < sdkcrypto_count(); i++) {
            char line[200];
            snprintf(line, sizeof line, "\nsdk %s\n", sdkcrypto_name(i));
            CHECK(strstr(hooks, line) != NULL);
        }
        CHECK(strstr(hooks, "\nsdk 0x17c90\n") != NULL);
        CHECK(strstr(hooks, "\nmain 0xb7bf280\n") && strstr(hooks, "\nmain 0xb6ac800\n") && strstr(hooks, "\nmain 0xb992d10\n"));
        CHECK(strstr(hooks, "\nsdk _ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE\n") != NULL);
    }
    // AES, FIPS-197 appendix C: key expansion, a block each way (a decryptor is initialized apart, as the SDK does)
    static const struct { int bits; const char *sz, *ct; } kAes[3] = {
        {128, "16", "69c4e0d86a7b0430d8cdb78070b4c55a"}, {192, "24", "dda97ca4864cdfe06eaf70a0ec0d7191"},
        {256, "32", "8ea2b7ca516745bfeafc49904b496089"}};
    uint8_t key[32], pt[16], out[64], back[16];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    hex(pt, "00112233445566778899aabbccddeeff");
    for (int k = 0; k < 3; k++) {
        char name[128];
        _Alignas(16) uint8_t enc[0x100], dec[0x100];
        snprintf(name, sizeof name, CR "7AesImplILm%sEE10InitializeEPKvmb", kAes[k].sz);
        SarGuestFn init = find(name);
        snprintf(name, sizeof name, "_ZNK2nn6crypto6detail7AesImplILm%sEE12EncryptBlockEPvmPKvm", kAes[k].sz);
        SarGuestFn e = find(name);
        snprintf(name, sizeof name, "_ZNK2nn6crypto6detail7AesImplILm%sEE12DecryptBlockEPvmPKvm", kAes[k].sz);
        SarGuestFn d = find(name);
        CHECK(init && e && d);
        if (!init || !e || !d) continue;
        run5(init, P(enc), P(key), (uint64_t)kAes[k].bits / 8, 1, 0);
        run5(init, P(dec), P(key), (uint64_t)kAes[k].bits / 8, 0, 0);
        run5(e, P(enc), P(out), 16, P(pt), 16);
        CHECK(is_hex(out, kAes[k].ct));
        run5(d, P(dec), P(back), 16, P(out), 16);
        CHECK(!memcmp(back, pt, 16));
        if (k == 0) CHECK(is_hex(enc + 160, "13111d7fe3944a17f307a78b4d2b30c5"));   // round key 10 of C.1
    }
    // SHA-1 and SHA-256 (FIPS 180): "abc" in one piece, the 56-byte message in pieces of 7
    static const char kLong[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    SarGuestFn s1u = find(CR "8Sha1Impl6UpdateEPKvm"), s1h = find(CR "8Sha1Impl7GetHashEPvm");
    SarGuestFn s2u = find(CR "10Sha256Impl6UpdateEPKvm"), s2h = find(CR "10Sha256Impl7GetHashEPvm");
    CHECK(s1u && s1h && s2u && s2h);
    if (s1u && s1h && s2u && s2h) {
        static const uint32_t kH1[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
        static const uint32_t kH2[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        for (int pass = 0; pass < 2; pass++) {
            _Alignas(8) uint8_t sha1[0x70] = {0}, sha2[0x78] = {0};
            memcpy(sha1, kH1, sizeof kH1); sha1[0x68] = 1;
            memcpy(sha2, kH2, sizeof kH2); sha2[0x70] = 1;
            if (!pass) {
                run5(s1u, P(sha1), P("abc"), 3, 0, 0);
                run5(s2u, P(sha2), P("abc"), 3, 0, 0);
            } else {
                for (size_t at = 0; at < 56; at += 7) {
                    run5(s1u, P(sha1), P(kLong + at), 7, 0, 0);
                    run5(s2u, P(sha2), P(kLong + at), 7, 0, 0);
                }
            }
            run5(s1h, P(sha1), P(out), 20, 0, 0);
            CHECK(is_hex(out, pass ? "84983e441c3bd26ebaae4aa1f95129e5e54670f1" : "a9993e364706816aba3e25717850c26c9cd0d89d"));
            run5(s1h, P(sha1), P(out), 20, 0, 0);   // asked again: the same digest
            CHECK(is_hex(out, pass ? "84983e441c3bd26ebaae4aa1f95129e5e54670f1" : "a9993e364706816aba3e25717850c26c9cd0d89d"));
            run5(s2h, P(sha2), P(out), 32, 0, 0);
            CHECK(is_hex(out, pass ? "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
                                   : "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        }
        // 200 bytes: over three blocks, through ProcessBlocks' path of Update
        _Alignas(8) uint8_t sha2[0x78] = {0};
        uint8_t zeros[200] = {0};
        memcpy(sha2, kH2, sizeof kH2); sha2[0x70] = 1;
        run5(s2u, P(sha2), P(zeros), 1, 0, 0);
        run5(s2u, P(sha2), P(zeros + 1), 199, 0, 0);
        run5(s2h, P(sha2), P(out), 32, 0, 0);
        _Alignas(8) uint8_t once[0x78] = {0};
        memcpy(once, kH2, sizeof kH2); once[0x70] = 1;
        run5(s2u, P(once), P(zeros), 200, 0, 0);
        run5(s2h, P(once), P(back), 32, 0, 0);
        uint8_t first16[16];
        memcpy(first16, back, 16);
        CHECK(!memcmp(out, first16, 16));
    }
    // AES-128 modes, NIST SP 800-38A (F.2.1, F.2.2, F.5.1)
    SarGuestFn init = find(CR "7AesImplILm16EE10InitializeEPKvmb");
    SarGuestFn cbce = find(CR "11CbcModeImplINS0_12AesEncryptorILm16EEEE13EncryptBlocksEPhS6_PKhiPKS4_");
    SarGuestFn cbcd = find(CR "11CbcModeImplINS0_12AesDecryptorILm16EEEE13DecryptBlocksEPhS6_PKhiPKS4_");
    SarGuestFn ctr = find(CR "11CtrModeImplINS0_12AesEncryptorILm16EEEE13ProcessBlocksEPhPKhi");
    CHECK(init && cbce && cbcd && ctr);
    _Alignas(16) uint8_t enc[0x100], dec[0x100];
    uint8_t k38[16], iv[16], p2[32], c2[32];
    hex(k38, "2b7e151628aed2a6abf7158809cf4f3c");
    hex(p2, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    if (init && cbce && cbcd && ctr) {
        run5(init, P(enc), P(k38), 16, 1, 0);
        run5(init, P(dec), P(k38), 16, 0, 0);
        hex(iv, "000102030405060708090a0b0c0d0e0f");
        run5(cbce, P(c2), P(iv), P(p2), 2, P(enc));
        CHECK(is_hex(c2, "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"));
        CHECK(!memcmp(iv, c2 + 16, 16));   // the chaining value goes on
        hex(iv, "000102030405060708090a0b0c0d0e0f");
        run5(cbcd, P(c2), P(iv), P(c2), 2, P(dec));   // in place
        CHECK(!memcmp(c2, p2, 32));
        _Alignas(8) uint8_t ctr_obj[0x20] = {0};
        uint64_t encp = P(enc);
        memcpy(ctr_obj, &encp, 8);
        hex(ctr_obj + 8, "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
        run5(ctr, P(ctr_obj), P(c2), P(p2), 2, 0);
        CHECK(is_hex(c2, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"));
        CHECK(is_hex(ctr_obj + 8, "f0f1f2f3f4f5f6f7f8f9fafbfcfdff01"));
    }
    // GHASH, the GCM specification's test case 2: H = E(0, 0), one block of ciphertext, then the lengths
    SarGuestFn gup = find(CR "10UpdateImplIvNS1_9GhashImplEEEvPT0_PKvm"), gbl = find(CR "9GhashImpl20ProcessBlocksGenericEPKhi");
    SarGuestFn mul = sdkcrypto_fn(sdkcrypto_count());
    CHECK(gup && gbl && mul);
    if (gup && gbl && mul) {
        uint8_t h[16], ct[16], lens[16] = {0}, want[16], rev[16];
        hex(h, "66e94bd4ef8a2c3b884cfa59ca342b2e");
        hex(ct, "0388dace60b6a392f328c2b971b2fe78");
        hex(want, "f38cbb1ad69223dcc3457ae5b6b0f885");
        lens[15] = 0x80;
        for (int pass = 0; pass < 2; pass++) {
            _Alignas(16) uint8_t g[0x140] = {0};
            for (int i = 0; i < 16; i++) g[0x20 + i] = h[15 - i];   // the SDK keeps H and the hash byte-reversed
            if (!pass) {
                run5(gup, P(g), P(ct), 5, 0, 0);          // in pieces: a partial block, its rest, a whole block
                run5(gup, P(g), P(ct + 5), 11, 0, 0);
                run5(gup, P(g), P(lens), 16, 0, 0);
            } else {
                uint8_t both[32];
                memcpy(both, ct, 16); memcpy(both + 16, lens, 16);
                run5(gbl, P(g), P(both), 2, 0, 0);
            }
            for (int i = 0; i < 16; i++) rev[i] = g[15 - i];
            CHECK(!memcmp(rev, want, 16));
            uint64_t held; memcpy(&held, g + 0x130, 8);
            CHECK(held == 0);
        }
        // the sdk's multiply takes vector registers: v0 = v0 * v1, where the runtime's CPU state keeps them (byte 352)
        _Alignas(16) uint8_t cpu[352 + 512] = {0};
        for (int i = 0; i < 16; i++) cpu[352 + i] = h[15 - i];
        cpu[352 + 16 + 15] = 0x80;   // the field's 1
        mul((SarCpu *)(void *)cpu);
        for (int i = 0; i < 16; i++) rev[i] = cpu[352 + 15 - i];
        CHECK(!memcmp(rev, h, 16));
        // through vreg_get / vreg_set when the runtime has them: H * H either way
        uint8_t sq[2][16];
        for (int old = 0; old < 2; old++) {
            g_api_fake.size = old ? offsetof(SarPluginApi, vreg_get) : sizeof g_api_fake;
            memset(cpu, 0, sizeof cpu);
            for (int i = 0; i < 16; i++) cpu[352 + i] = cpu[352 + 16 + i] = h[15 - i];
            mul((SarCpu *)(void *)cpu);
            memcpy(sq[old], cpu + 352, 16);
        }
        g_api_fake.size = sizeof g_api_fake;
        CHECK(!memcmp(sq[0], sq[1], 16) && memcmp(sq[0], h, 16));
    }
    // XTS-AES-128, IEEE 1619 vector 1 (keys and data all zero): the last block is held back and comes out with the
    // next call, through the object's block function
    SarGuestFn xts = find(CR "11XtsModeImpl13ProcessBlocksINS0_12AesEncryptorILm16EEEEEmPhPKhi");
    g_enc128 = find("_ZNK2nn6crypto6detail7AesImplILm16EE12EncryptBlockEPvmPKvm");
    SarGuestFn mac = find(CR "10CbcMacImpl6UpdateINS0_12AesEncryptorILm16EEEEEvPKvm");
    CHECK(xts && g_enc128 && mac);
    if (xts && g_enc128 && mac && init && cbce) {
        uint8_t zero[48] = {0}, ct[48] = {0};
        _Alignas(8) uint8_t x[0x50] = {0};
        uint64_t encp = P(enc), fn = P(block_enc128);
        run5(init, P(enc), P(zero), 16, 1, 0);
        hex(x + 0x10, "66e94bd4ef8a2c3b884cfa59ca342b2e");   // the tweak: E(key 2, sector 0)
        memcpy(x + 0x38, &encp, 8); memcpy(x + 0x40, &fn, 8);
        SarCpu c = {0};
        c.x[0] = P(x); c.x[1] = P(ct); c.x[2] = P(zero); c.x[3] = 2;
        xts(&c);
        CHECK(c.x[0] == 16 && is_hex(ct, "917cf69ebd68b2ec9b9fe9a3eadda692") && x[0x48] == 2);
        memset(&c, 0, sizeof c);
        c.x[0] = P(x); c.x[1] = P(ct + 16); c.x[2] = P(zero); c.x[3] = 1;
        xts(&c);
        CHECK(c.x[0] == 16 && is_hex(ct + 16, "cd43d2f59598ed858c02c2652fbf922e"));
        // CBC-MAC: after two blocks and a tail, the MAC holds E(block 0) and the second block waits; the tail then
        // pushes it through the block function
        _Alignas(8) uint8_t m[0x38] = {0};
        uint8_t data[40], want[32], ivz[16] = {0};
        for (int i = 0; i < 40; i++) data[i] = (uint8_t)(i * 7 + 1);
        run5(init, P(enc), P(k38), 16, 1, 0);
        memcpy(m + 0x28, &encp, 8); memcpy(m + 0x30, &fn, 8);
        run5(mac, P(m), P(data), 32, 0, 0);
        run5(cbce, P(want), P(ivz), P(data), 2, P(enc));
        uint64_t held; memcpy(&held, m + 0x20, 8);
        CHECK(!memcmp(m, want, 16) && held == 16 && !memcmp(m + 0x10, data + 16, 16));
        run5(mac, P(m), P(data + 32), 8, 0, 0);
        memcpy(&held, m + 0x20, 8);
        CHECK(!memcmp(m, want + 16, 16) && held == 8 && !memcmp(m + 0x10, data + 32, 8));
    }
}

// ---- the fake "ui" extension (sar_ui.h): what the mod registers, and a builder that counts the descriptors, keeps
// the texts and plays the player (one press, one typed text or one choice per build) --------------------------------
static SarUiApi g_ui_fake;
static int g_ui_on;
static struct { char id[64]; SarUiBuildFn build; void *user; uint32_t flags; int32_t badge; uint32_t icon; } g_nav[16];
static struct { char id[64]; SarUiBuildFn build; void *user; uint32_t layout, present, icon; char start[32]; } g_pages[12];
static int g_nnav, g_npages, g_ntabs, g_nhome, g_nasked, g_invalidated;
static char g_page_id[64], g_tab_page[64], g_tab_title[64], g_tab_key[64], g_ask_id[64], g_opened_url[2048], g_clip[1100];
static struct { int seen; uint32_t button, flags; int32_t badge; char page[64]; } g_shortcut;   // the home SHORTCUT item
static char g_open_page[64];   // the page the mod opened last over the tab ("": it closed the one on top)
static int g_opens;
static char g_said[4096];      // the titles of the toasts sent
static char g_doc[4096];       // the document the mod gave the runtime
static void (*g_ask_cb)(void *, const char *, int32_t);
static void (*g_ui_close)(void *);
static struct { int sections, texts, busy, toggles, choices, text_rows, actions, buttons, cards, lists, items, progress, docs,
                    columns, headings, images, card_icons; } g_built;
static char g_text[16384];
static const char *g_press, *g_type_id, *g_type_text, *g_choose_id;
static int g_choose;
static int g_press_action;  // which action of a pressed list item (0: the first)
static int g_answer = -1;   // what the player answers a page's question: -1 dismissed, 1 the first answer
static char g_asked[64];    // the id of the question a build asked

// A page registered again with its id replaces the one there (the sidebar page's start entry follows the setup).
static int fu_page(void *ctx, const SarUiPage *p) {
    (void)ctx;
    if (p->size != sizeof *p || !p->title || !p->id) return 0;
    if (p->layout == SAR_UI_LAYOUT_SIDEBAR_CONTENT) snprintf(g_page_id, sizeof g_page_id, "%s", p->id);
    else if (p->layout != SAR_UI_LAYOUT_CONTENT || !p->build) return 0;
    int at = 0;
    while (at < g_npages && strcmp(g_pages[at].id, p->id)) at++;
    if (at == 12) return 0;
    if (at == g_npages) g_npages++;
    snprintf(g_pages[at].id, sizeof g_pages[0].id, "%s", p->id);
    snprintf(g_pages[at].start, sizeof g_pages[0].start, "%s", p->start_entry ? p->start_entry : "");
    g_pages[at].build = p->build, g_pages[at].user = p->user, g_pages[at].layout = p->layout, g_pages[at].present = p->present;
    __atomic_store_n(&g_pages[at].icon, p->icon.kind == SAR_UI_ICON_TEXTURE ? p->icon.texture : 0, __ATOMIC_SEQ_CST);
    return 1;
}
static int g_nav_keys;   // the entries whose label has a key of the mod's catalogs
// An entry registered again with its id takes the new flags and badge.
static int fu_nav_item(void *ctx, const SarUiNavItem *n) {
    (void)ctx;
    if (strcmp(n->page, g_page_id) || !n->build || !n->label) return 0;
    int at = 0;
    while (at < g_nnav && strcmp(g_nav[at].id, n->id)) at++;
    if (at == 16) return 0;
    if (at == g_nnav) {
        g_nnav++;
        g_nav_keys += n->label_key && !strncmp(n->label_key, "sfmp.", 5);
    }
    snprintf(g_nav[at].id, sizeof g_nav[0].id, "%s", n->id);
    g_nav[at].build = n->build, g_nav[at].user = n->user, g_nav[at].flags = n->flags, g_nav[at].badge = n->badge;
    __atomic_store_n(&g_nav[at].icon, n->icon.kind == SAR_UI_ICON_TEXTURE ? n->icon.texture : 0, __ATOMIC_SEQ_CST);
    return 1;
}
static int fu_tab(void *ctx, const SarUiTab *t) {
    (void)ctx;
    g_ntabs++;
    snprintf(g_tab_page, sizeof g_tab_page, "%s", t->page ? t->page : "");
    snprintf(g_tab_title, sizeof g_tab_title, "%s", t->title ? t->title : "");
    snprintf(g_tab_key, sizeof g_tab_key, "%s", t->title_key ? t->title_key : "");
    return 1;
}
static int fu_home_item(void *ctx, const SarUiHomeItem *h) {
    (void)ctx;
    if (h->kind == SAR_UI_HOME_SHORTCUT) {
        g_nhome += !g_shortcut.seen;
        g_shortcut.seen = 1, g_shortcut.button = h->button, g_shortcut.flags = h->flags, g_shortcut.badge = h->badge;
        snprintf(g_shortcut.page, sizeof g_shortcut.page, "%s", h->page ? h->page : "");
        return h->title != NULL;
    }
    g_nhome++;
    return 1;
}
static void fu_invalidate(void *ctx) { (void)ctx; g_invalidated++; }
static void fu_on_close(void *ctx, void (*cb)(void *), void *user) { (void)ctx; (void)user; g_ui_close = cb; }
static int fu_open_url(void *ctx, const char *url) { (void)ctx; snprintf(g_opened_url, sizeof g_opened_url, "%s", url); return 1; }
static int fu_clipboard_set(void *ctx, const char *text) { (void)ctx; snprintf(g_clip, sizeof g_clip, "%s", text); return 1; }
// A runtime with popups (SarUiApi.popup): the page shown as one ("": the mod closed its popup), and how often each.
static int g_popup_ok, g_npopups, g_popup_closes;
static char g_popup_page[64];
static int fu_popup(void *ctx, const char *page) {
    (void)ctx;
    if (!page) { g_popup_closes++; g_popup_page[0] = 0; return 1; }
    if (!g_popup_ok) return 0;   // refused, as from the runtime's classic menu
    g_npopups++;
    snprintf(g_popup_page, sizeof g_popup_page, "%s", page);
    return 1;
}
// Textures: the handle is 1 + the index of its size here (they come from the worker and from a build).
static PlatLock g_tex_lock = PLAT_LOCK_INIT;
static struct { int w, h; } g_tex[16];
static int g_ntex;
static uint32_t fu_texture_create(void *ctx, int w, int h, const uint8_t *rgba, int row_bytes, int flags) {
    (void)ctx; (void)flags;
    if (w < 1 || h < 1 || !rgba || row_bytes != w * 4) return 0;
    plat_lock(&g_tex_lock);
    uint32_t tex = 0;
    if (g_ntex < 16) g_tex[g_ntex].w = w, g_tex[g_ntex].h = h, tex = (uint32_t)++g_ntex;
    plat_unlock(&g_tex_lock);
    return tex;
}
static int tex_side(uint32_t tex, int height) {
    plat_lock(&g_tex_lock);
    int v = tex >= 1 && tex <= (uint32_t)g_ntex ? (height ? g_tex[tex - 1].h : g_tex[tex - 1].w) : 0;
    plat_unlock(&g_tex_lock);
    return v;
}
static int fu_open(void *ctx, const char *page) {
    (void)ctx;
    g_opens++;
    snprintf(g_open_page, sizeof g_open_page, "%s", page ? page : "");
    return 1;
}
// A runtime whose toasts are answered during play (SarUiToast.hold_button, dismiss_button), or one from before them:
// the one with open_entry (sar_ui.h's marker of that runtime).
static int g_holds;
static char g_open_entry[64];
static int fu_open_entry(void *ctx, const char *page, const char *entry) {
    (void)ctx;
    snprintf(g_open_entry, sizeof g_open_entry, "%s/%s", page ? page : "", entry ? entry : "");
    return 1;
}
static uint32_t g_toast_hold, g_toast_dismiss;
static void (*g_toast_hold_cb)(void *), (*g_toast_gone_cb)(void *);
static void *g_toast_user;
// 1 when the toast was the mod's question whether the runtime reads those fields (a hold_button that is none): *ret
// is the runtime's answer, a refusal from one that reads them.
static int toast_asked(const SarUiToast *t, int *ret) {
    if (t->hold_button <= SAR_UI_BUTTON_B) return 0;
    *ret = !g_holds;
    return 1;
}
static void toast_keep(const SarUiToast *t) {
    if (!g_holds || !t->hold_button) return;
    g_toast_hold = t->hold_button, g_toast_dismiss = t->dismiss_button;
    g_toast_hold_cb = t->activate, g_toast_gone_cb = t->dismissed, g_toast_user = t->user;
}
static PlatLock g_said_lock = PLAT_LOCK_INIT;   // toasts come from the mod's threads
static int fu_toast(void *ctx, const SarUiToast *t) {
    (void)ctx;
    int asked;
    if (toast_asked(t, &asked)) return asked;
    toast_keep(t);
    plat_lock(&g_said_lock);
    size_t n = strlen(g_said);
    snprintf(g_said + n, sizeof g_said - n, "%s|%s\n", t->title ? t->title : "", t->page ? t->page : "");
    plat_unlock(&g_said_lock);
    return 1;
}
static int said(const char *what) {
    plat_lock(&g_said_lock);
    int has = strstr(g_said, what) != NULL;
    plat_unlock(&g_said_lock);
    return has;
}
static int fu_document_set(void *ctx, const char *id, const char *utf8, size_t len) {
    (void)ctx; (void)id;
    snprintf(g_doc, sizeof g_doc, "%.*s", (int)len, utf8);
    return 1;
}
static int fu_ask(void *ctx, const SarUiAsk *a) {
    (void)ctx;
    g_nasked++;
    snprintf(g_ask_id, sizeof g_ask_id, "%s", a->id);
    g_ask_cb = a->answer;
    return a->n_answers >= 1 && a->n_answers <= 4 && a->title && a->text;
}
// A runtime with the mod's catalogs (sar_ui.h "Languages"): a few keys in "another language"; the others are not there.
static const char *fu_text(void *ctx, const char *key, const char *fallback) {
    static const char *const kCatalog[][2] = {
        {"sfmp.setup.provider_about", "QUEM OPERA OS SERVIDORES"},
        {"sfmp.community.notice", "Discord ({url}) SpaceAnimalsMP"},
        {"sfmp.srv.no_directory", "SEM LISTA: {provider}"},
        {"npln.update.feed_http", "Lista: HTTP %d."},
        {"npln.update.install_failed", "Falhou: %s"},   // a conversion the English text has not
    };
    (void)ctx;
    for (size_t i = 0; key && i < sizeof kCatalog / sizeof kCatalog[0]; i++)
        if (!strcmp(key, kCatalog[i][0])) return kCatalog[i][1];
    return fallback;
}
static size_t fu_format(void *ctx, const char *key, const char *fallback, const char *const *names, const char *const *values, int n,
                        char *out, size_t cap) {
    const char *text = fu_text(ctx, key, fallback);
    size_t k = 0;
    while (text && *text && k + 1 < cap) {
        const char *with = NULL;
        for (int i = 0; *text == '{' && i < n && !with; i++) {
            size_t len = strlen(names[i]);
            if (!strncmp(text + 1, names[i], len) && text[1 + len] == '}') with = values[i], text += len + 2;
        }
        if (!with) { out[k++] = *text++; continue; }
        while (*with && k + 1 < cap) out[k++] = *with++;
    }
    out[k] = 0;
    return k;
}
static const char *fb_tr(const SarUiBuilder *b, const char *key, const char *fallback) { (void)b; return fu_text(NULL, key, fallback); }
static const char *fb_trf(const SarUiBuilder *b, const char *key, const char *fallback, const char *const *names,
                          const char *const *values, int n) {
    static char out[4][1024];
    static int at;
    (void)b;
    at = (at + 1) % 4;
    fu_format(NULL, key, fallback, names, values, n, out[at], sizeof out[at]);
    return out[at];
}
static int g_catalogs;   // the builds are a runtime's with catalogs

static const void *fk_extension(const char *name, uint32_t version) {
    return g_ui_on && !strcmp(name, SAR_UI_EXT_NAME) && version == SAR_UI_VERSION ? &g_ui_fake : NULL;
}

static void keep(const char *s) {
    size_t n = strlen(g_text);
    if (s) snprintf(g_text + n, sizeof g_text - n, "%s\n", s);
}
static int pressed(const char *id) { return g_press && !strcmp(g_press, id); }
static void fb_section(const SarUiBuilder *b, const char *t) { (void)b; g_built.sections++; keep(t); }
static void fb_text(const SarUiBuilder *b, uint32_t tone, const char *t) { (void)b; (void)tone; g_built.texts++; keep(t); }
static void fb_busy(const SarUiBuilder *b, const char *t) { (void)b; g_built.busy++; keep(t); }
static void fb_disabled(const SarUiBuilder *b, int on) { (void)b; (void)on; }
static int fb_row_toggle(const SarUiBuilder *b, const char *id, const char *label, const char *desc, int *on) {
    (void)b; (void)label; (void)desc;
    g_built.toggles++;
    if (!pressed(id)) return 0;
    *on = !*on;
    return 1;
}
static int fb_row_choice(const SarUiBuilder *b, const char *id, const char *label, const char *desc, const char *const *names,
                         int n, int *current) {
    (void)b; (void)label; (void)desc; (void)names;
    g_built.choices++;
    if (!g_choose_id || strcmp(g_choose_id, id) || g_choose >= n) return 0;
    *current = g_choose;
    return 1;
}
static int fb_row_text(const SarUiBuilder *b, const char *id, const char *label, const char *hint, char *buf, int cap,
                       uint32_t flags) {
    (void)b; (void)label; (void)hint; (void)flags;
    g_built.text_rows++;
    if (!g_type_id || strcmp(g_type_id, id)) return 0;
    snprintf(buf, (size_t)cap, "%s", g_type_text);
    return 1;
}
static int fb_row_text2(const SarUiBuilder *b, const char *id, const char *label, const char *hint, char *buf, int cap,
                        const SarUiTextRule *rule) {
    return fb_row_text(b, id, label, hint, buf, cap, rule ? rule->flags : 0);
}
static int fb_row_action(const SarUiBuilder *b, const char *id, const char *label, const char *value, const char *desc) {
    (void)b; (void)value; (void)desc;
    g_built.actions++;
    keep(label);
    return pressed(id);
}
static int fb_button(const SarUiBuilder *b, const char *id, const char *label, uint32_t style) {
    (void)b; (void)style;
    g_built.buttons++;
    keep(label);
    return pressed(id);
}
static int fb_card(const SarUiBuilder *b, const char *id, const char *title, const char *text, const SarUiIcon *icon, uint32_t tone) {
    (void)b; (void)tone;
    g_built.cards++;
    g_built.card_icons += icon && icon->kind == SAR_UI_ICON_TEXTURE && icon->texture;
    keep(title); keep(text);
    return pressed(id);
}
static void fb_list_begin(const SarUiBuilder *b, const char *id, const char *empty) { (void)b; (void)id; g_built.lists++; keep(empty); }
// A pressed item answers with one of its actions (2: the first), as the runtime does.
static int fb_list_item(const SarUiBuilder *b, const char *id, const char *title, const char *detail, const SarUiIcon *icon,
                        int32_t badge, const char *const *actions, int n) {
    (void)b; (void)icon; (void)badge;
    g_built.items++;
    keep(title); keep(detail);
    for (int i = 0; i < n; i++) keep(actions[i]);
    return pressed(id) && g_press_action < n ? 2 + g_press_action : 0;
}
static int fb_list_item2(const SarUiBuilder *b, const SarUiListItem *it) {
    keep(it->subtitle);
    return fb_list_item(b, it->id, it->title, it->detail, NULL, 0, it->actions, it->n_actions);
}
static void fb_list_end(const SarUiBuilder *b) { (void)b; }
static int fb_ask(const SarUiBuilder *b, const char *id, const char *title, const char *text, const char *const *answers, int n,
                  uint32_t style) {
    (void)b; (void)answers; (void)n; (void)style;
    snprintf(g_asked, sizeof g_asked, "%s", id);
    keep(title); keep(text);
    return g_answer;
}
static void fb_progress(const SarUiBuilder *b, const char *label, float fraction, const char *text, uint32_t tone) {
    (void)b; (void)tone;
    g_built.progress += fraction > 0 && fraction <= 1;
    keep(label); keep(text);
}
static void fb_document(const SarUiBuilder *b, const char *doc_id) { (void)b; (void)doc_id; g_built.docs++; keep(g_doc); }
static void fb_spacer(const SarUiBuilder *b, float height) { (void)b; (void)height; }
static uint32_t g_image;   // the texture of the build's last image
static void fb_image(const SarUiBuilder *b, uint32_t texture, float w, float h) { (void)b; (void)w; (void)h; g_built.images++; g_image = texture; }
static void fb_heading(const SarUiBuilder *b, const char *t) { (void)b; g_built.headings++; keep(t); }
// Columns: what each was given, and what the background of one drew into a box 660 x 420.
static int g_columns;   // the builder is a runtime's with columns
static SarUiColumn g_column[4];
static struct { int cmds; uint32_t texture[2]; float uv[4], card[4]; } g_drawn;
static void ft_triangles(const SarUiCanvas *c, const SarDrawList *lists, int n) {
    (void)c;
    if (n != 1 || lists->n_cmd > 2 || lists->n_vtx != lists->n_cmd * 4 || lists->n_idx != lists->n_cmd * 6) return;
    g_drawn.cmds = (int)lists->n_cmd;
    for (uint32_t i = 0; i < lists->n_cmd; i++) g_drawn.texture[i] = lists->cmd[i].texture;
    const SarDrawVert *v = lists->vtx;
    g_drawn.uv[0] = v[0].u, g_drawn.uv[1] = v[0].v, g_drawn.uv[2] = v[2].u, g_drawn.uv[3] = v[2].v;
    if (lists->n_cmd == 2) g_drawn.card[0] = v[4].x, g_drawn.card[1] = v[4].y, g_drawn.card[2] = v[6].x, g_drawn.card[3] = v[6].y;
}
static void fb_column(const SarUiBuilder *b, const SarUiColumn *c) {
    (void)b;
    if (g_built.columns < 4) g_column[g_built.columns] = *c;
    g_built.columns++;
    if (c->background) {
        SarUiCanvas cv = {.size = sizeof cv, .width = 660, .height = 420, .scale = 1, .dt = 0.016f, .triangles = ft_triangles};
        c->background(&cv, c->user);
    }
}
static void fb_columns_end(const SarUiBuilder *b) { (void)b; }

static void builder(SarUiBuilder *b, int opened) {
    memset(b, 0, sizeof *b);
    b->size = sizeof *b; b->host = SAR_UI_HOST_GAME; b->scale = 1; b->opened = opened; b->language = "en";
    b->section = fb_section; b->text = fb_text; b->busy = fb_busy; b->disabled = fb_disabled;
    b->row_toggle = fb_row_toggle; b->row_choice = fb_row_choice; b->row_text = fb_row_text; b->row_text2 = fb_row_text2;
    b->row_action = fb_row_action; b->button = fb_button; b->card = fb_card;
    b->list_begin = fb_list_begin; b->list_item = fb_list_item; b->list_item2 = fb_list_item2; b->list_end = fb_list_end;
    b->ask = fb_ask; b->progress = fb_progress; b->document = fb_document;
    b->spacer = fb_spacer; b->image = fb_image;
    if (g_columns) b->column = fb_column, b->columns_end = fb_columns_end, b->heading = fb_heading;
    g_image = 0;
    memset(&g_drawn, 0, sizeof g_drawn);
    if (g_catalogs) b->tr = fb_tr, b->trf = fb_trf;
    memset(&g_built, 0, sizeof g_built);
    g_text[0] = g_asked[0] = 0;
}
static void built(void) {
    g_press = g_type_id = g_type_text = g_choose_id = NULL;
    g_answer = -1;
    g_press_action = 0;
}

// One build of the sidebar's entry `id`, as the runtime does each frame; what the player did is used up by it.
static void ui_build(const char *id, int opened) {
    SarUiBuilder b;
    builder(&b, opened);
    int found = 0;
    for (int i = 0; i < g_nnav; i++)
        if (!strcmp(g_nav[i].id, id)) { found = 1; g_nav[i].build(&b, g_nav[i].user); }
    CHECK(found);
    built();
}
// One build of a page the mod opens over the tab (or its drawer).
static void page_build(const char *id, int opened) {
    SarUiBuilder b;
    builder(&b, opened);
    int found = 0;
    for (int i = 0; i < g_npages; i++)
        if (!strcmp(g_pages[i].id, id) && g_pages[i].build) { found = 1; g_pages[i].build(&b, g_pages[i].user); }
    CHECK(found);
    built();
}
// 1: the sidebar shows the entry; 0: it is hidden; -1: there is none.
static int nav_shown(const char *id) {
    for (int i = 0; i < g_nnav; i++)
        if (!strcmp(g_nav[i].id, id)) return !(g_nav[i].flags & SAR_UI_HIDDEN);
    return -1;
}
static int nav_badge(const char *id) {
    for (int i = 0; i < g_nnav; i++)
        if (!strcmp(g_nav[i].id, id)) return g_nav[i].badge;
    return -1;
}
static const char *page_start(void) {
    for (int i = 0; i < g_npages; i++)
        if (!strcmp(g_pages[i].id, g_page_id)) return g_pages[i].start;
    return "";
}

static void ui_reset(void) {
    reset();
    g_api_fake.extension = fk_extension;
    g_api_fake.cfg_get = fk_cfg_get_gamedir;
    memset(&g_ui_fake, 0, sizeof g_ui_fake);
    g_ui_fake.size = sizeof g_ui_fake;
    g_ui_fake.version = SAR_UI_VERSION;
    g_ui_fake.host = SAR_UI_HOST_GAME;
    g_ui_fake.page = fu_page; g_ui_fake.nav_item = fu_nav_item; g_ui_fake.tab = fu_tab; g_ui_fake.home_item = fu_home_item;
    g_ui_fake.invalidate = fu_invalidate; g_ui_fake.on_close = fu_on_close;
    g_ui_fake.open_url = fu_open_url; g_ui_fake.clipboard_set = fu_clipboard_set; g_ui_fake.ask = fu_ask;
    g_ui_fake.open = fu_open; g_ui_fake.toast = fu_toast; g_ui_fake.document_set = fu_document_set;
    g_ui_on = 1;
    g_nnav = g_npages = g_ntabs = g_nhome = g_nasked = g_invalidated = g_nav_keys = g_catalogs = g_opens = 0;
    g_page_id[0] = g_tab_page[0] = g_ask_id[0] = g_opened_url[0] = g_clip[0] = g_open_page[0] = g_doc[0] = 0;
    plat_lock(&g_said_lock);
    g_said[0] = 0;
    plat_unlock(&g_said_lock);
    memset(&g_shortcut, 0, sizeof g_shortcut);
    g_ask_cb = NULL; g_ui_close = NULL;
    g_popup_ok = g_npopups = g_popup_closes = g_columns = 0; g_popup_page[0] = 0;
    plat_lock(&g_tex_lock);
    g_ntex = 0;
    plat_unlock(&g_tex_lock);
    g_holds = 0; g_ui_fake.open_entry = NULL; g_open_entry[0] = 0; g_toast_hold = g_toast_dismiss = 0; g_toast_hold_cb = g_toast_gone_cb = NULL; g_toast_user = NULL;
    mode_env("trace");
}

// Builds the entry until the text has `want` (the worker answers meanwhile); 0 after 20 s.
static int ui_until(const char *entry, const char *want) {
    for (int i = 0; i < 400; i++) {
        ui_build(entry, 0);
        if (strstr(g_text, want)) return 1;
        usleep(50000);
    }
    fprintf(stderr, "no \"%s\" in\n%s\n", want, g_text);
    return 0;
}
static int page_until(const char *page, const char *want) {
    for (int i = 0; i < 400; i++) {
        page_build(page, 0);
        if (strstr(g_text, want)) return 1;
        usleep(50000);
    }
    fprintf(stderr, "no \"%s\" in\n%s\n", want, g_text);
    return 0;
}
// The setup's state is known (the worker read the settings) and the sidebar followed it.
static int step_until(int step) {
    for (int i = 0; i < 400; i++) {
        if (ui_online_step() == step && nav_shown("setup") == (step != UI_STEP_DONE)) return 1;
        usleep(50000);
    }
    fprintf(stderr, "the setup is at step %d, not %d\n", ui_online_step(), step);
    return 0;
}

// ui.c: the pages are registered where the runtime has the "ui" extension, each entry builds, and what the player
// does on it reaches the settings and the modules; without the extension the mod loads as before.
const char *npln_tr(const char *key, const char *en);
static void test_ui(void) {
#ifdef _WIN32
    _putenv("SFMP_UPDATE_API=http://127.0.0.1:9");   // no release list from GitHub, whatever a test presses
#else
    setenv("SFMP_UPDATE_API", "http://127.0.0.1:9", 1);
#endif
    // a first start: the sidebar page with its nine entries, the pages opened over it and the friends drawer, the tab
    // ONLINE, the dock item and the shortcut (Y) to the drawer; and the Discord question
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    mode_env("trace");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(g_npages == 6 && !strcmp(g_page_id, "options") && g_nnav == 9);
    CHECK(g_ntabs == 1 && !strcmp(g_tab_page, "options") && !strcmp(g_tab_title, "ONLINE") && !strcmp(g_tab_key, "sfmp.tab.online"));
    CHECK(g_nhome == 2 && g_ui_close != NULL);
    CHECK(g_shortcut.seen && g_shortcut.button == SAR_UI_BUTTON_Y && !strcmp(g_shortcut.page, "sfmp.friends"));
    {
        int drawer = 0;
        for (int i = 0; i < g_npages; i++) drawer += !strcmp(g_pages[i].id, "sfmp.friends") && g_pages[i].present == SAR_UI_PRESENT_DRAWER;
        CHECK(drawer == 1);
    }
    CHECK(step_until(UI_STEP_PROVIDER));   // before the setup is built: that takes the only provider
    // the welcome is not asked at the start, nor shown as a notice; the setup never asks it, Connection does, once
    CHECK(g_nasked == 0 && !setting_is("discord_shown", "1") && strstr(g_notice, "Discord") == NULL);
    ui_build("setup", 1);
    CHECK(g_nasked == 0 && !setting_is("discord_shown", "1"));
    ui_build("connection", 1);
    CHECK(g_nasked == 1 && !strcmp(g_ask_id, "discord") && setting_is("discord_shown", "1"));
    ui_build("connection", 0);
    ui_build("connection", 1);
    CHECK(g_nasked == 1);
    if (g_ask_cb) {
        g_ask_cb(NULL, "discord", -1);   // dismissed: nothing opens
        CHECK(g_opened_url[0] == 0);
        g_ask_cb(NULL, "discord", 0);
        CHECK(strstr(g_opened_url, "discord.gg/CE4yubxBR4") != NULL);
    }
    // not connected: the sidebar shows the setup and what is always there; the shortcut is not shown
    static const char *const kShown[] = {"setup", "updates", "bug", "community", "debug"};
    static const char *const kHidden[] = {"connection", "servers", "profile", "friends"};
    for (int i = 0; i < 5; i++) {
        CHECK(nav_shown(kShown[i]) == 1);
        ui_build(kShown[i], 1);
        CHECK(g_built.sections >= 1 && g_built.texts + g_built.busy + g_built.progress >= 1);
    }
    for (int i = 0; i < 4; i++) CHECK(nav_shown(kHidden[i]) == 0);
    CHECK(!strcmp(page_start(), "setup") && (g_shortcut.flags & SAR_UI_HIDDEN));

    // Get connected, step 1: the providers. One today: nothing to choose, so it is taken and the setup goes on to the
    // servers, with no way back to a step that asks nothing (the sidebar's first build of the setup above took it)
    ui_build("setup", 1);
    CHECK(ui_until("setup", "Step 2 of 4") && g_built.progress == 1);
    CHECK(g_built.toggles == 0 && strstr(g_text, "Back") == NULL);
    for (int i = 0; i < 100 && !setting_is("provider", "starfoxmp"); i++) usleep(50000);
    CHECK(setting_is("provider", "starfoxmp"));
    CHECK(ui_until("setup", "Infinity lists no servers yet") && strstr(g_text, "Type an address") != NULL);
    CHECK(g_built.toggles == 0 && strstr(g_text, "Choose your provider") == NULL);   // no Back to the provider step
    ui_build("setup", 1);                                // shown anew: the first step that is not settled
    CHECK(strstr(g_text, "Step 2 of 4") != NULL);

    // Debug mode: the setting and the trace's volume, at once, both ways
    g_press = "debug.on";
    ui_build("debug", 1);
    CHECK(setting_is("debug", "1") && g_cfg.verbose == 1 && features_debug_mode() == 1);
    g_press = "debug.on";
    ui_build("debug", 0);
    CHECK(setting_is("debug", "0") && g_cfg.verbose == 0);

    // Report a bug: the worker writes the zip, the page says where, the issue page opens
    g_press = "bug.make";
    ui_build("bug", 1);
    for (int i = 0; i < 400 && !strstr(g_text, "Saved ") && !strstr(g_text, "not saved"); i++) {
        usleep(50000);
        ui_build("bug", 0);
    }
    CHECK(strstr(g_text, "Saved starfoxmp-bug-") != NULL && g_invalidated >= 1);
    g_press = "bug.issue";
    ui_build("bug", 0);
    CHECK(strstr(g_opened_url, "github.com/InfinityMP/SpaceAnimalsMP/issues/new") != NULL);
    g_press = "bug.copy";
    ui_build("bug", 0);
    CHECK(strstr(g_clip, "starfoxmp-bug-") != NULL);

    // Updates: the version, the channel and the mode's settings; a development build has nothing to check
    ui_build("updates", 1);
    CHECK(strstr(g_text, "SpaceAnimalsMP " SFMP_VERSION) != NULL && g_built.choices == 2 && strstr(g_text, "Check now") != NULL);
    g_choose_id = "update.channel"; g_choose = 1;
    ui_build("updates", 0);
    CHECK(setting_is("update_channel", "alpha"));
    g_choose_id = "update.mode"; g_choose = 2;
    ui_build("updates", 0);
    CHECK(setting_is("update", "install"));
    g_choose_id = "update.mode"; g_choose = 0;
    ui_build("updates", 0);
    CHECK(setting_is("update", "off"));
    g_press = "update.check";
    ui_build("updates", 0);
    ui_build("updates", 0);
    CHECK(strstr(g_text, "development build") != NULL);

    // Community: the card opens the invitation
    g_opened_url[0] = 0;
    g_press = "community.discord";
    ui_build("community", 1);
    CHECK(g_built.cards == 1 && strstr(g_opened_url, "discord.gg/CE4yubxBR4") != NULL);
    g_press = "community.copy";
    ui_build("community", 0);
    CHECK(strstr(g_clip, "discord.gg/CE4yubxBR4") != NULL);
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // the browser's choice is the seat server's address: the lobby is that host, at the lobby's own port
    ui_reset();
    set("server", "http://192.0.2.9:7000");
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(!strcmp(g_cfg.server, "192.0.2.9") && g_cfg.port == 8905);

    // runtimes without the UI: a plugin table that ends before `extension`, one whose extension knows no "ui", a
    // "ui" table that ends before the first version's entries. The mod loads and registers nothing.
    ui_reset();
    g_api_fake.size = offsetof(SarPluginApi, extension);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 0 && g_nnav == 0 && g_nasked == 0);
    ui_reset();
    g_ui_on = 0;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 0);
    ui_reset();
    g_ui_fake.size = offsetof(SarUiApi, on_close);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 0);
    // the first runtime with the header (no open_url, clipboard_set, ask): the pages, no question, the
    // invitation as the notice it was
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    mode_env("trace");
    g_ui_fake.size = offsetof(SarUiApi, data_dir);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 6 && g_nnav == 9 && g_nasked == 0);
    CHECK(strstr(g_notice, "Discord") == NULL);   // no welcome at the start, as a notice either
    g_notice[0] = 0;
    g_press = "community.discord";
    ui_build("community", 1);
    CHECK(g_opened_url[0] == 0 && strstr(g_notice, "discord.gg/CE4yubxBR4") != NULL);
    CHECK(step_until(UI_STEP_PROVIDER));
    g_press = "setup.provider.0";
    ui_build("setup", 0);
    CHECK(ui_until("setup", "Step 2 of 4"));
    for (int i = 0; i < 100 && !setting_is("provider", "starfoxmp"); i++) usleep(50000);   // (the worker is done with it)
    if (g_ui_close) g_ui_close(NULL);
    // a runtime with the mod's catalogs: a text of the catalog is shown, in a build and in a notice, with its places
    // filled; a key the catalog lacks keeps its English text; the entries and the tab carry their keys; the mod
    // core's texts are the catalog's only with the conversions of the English ones
    char line[64];
    CHECK(sfmp_trf(NULL, line, sizeof line, "sfmp.none", "A {a} B {b} {c}", "a", "1", "b", "2", NULL) == 11 && !strcmp(line, "A 1 B 2 {c}"));
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    mode_env("trace");
    g_ui_fake.text = fu_text; g_ui_fake.format = fu_format;
    g_catalogs = 1;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_nnav == 9 && g_nav_keys == 9);
    CHECK(step_until(UI_STEP_PROVIDER));
    ui_build("setup", 1);
    CHECK(strstr(g_text, "QUEM OPERA OS SERVIDORES") != NULL && strstr(g_text, "A provider runs") == NULL &&
          strstr(g_text, "Choose your provider") != NULL);
    g_press = "setup.provider.0";
    ui_build("setup", 0);
    CHECK(ui_until("setup", "SEM LISTA: Infinity"));
    for (int i = 0; i < 100 && !setting_is("provider", "starfoxmp"); i++) usleep(50000);
    static const char kHttp[] = "The release list could not be read (HTTP %d). Try again later.", kFailed[] = "The update could not be installed.";
    CHECK(!strcmp(npln_tr("update.feed_http", kHttp), "Lista: HTTP %d.") && npln_tr("update.install_failed", kFailed) == kFailed);
    CHECK(npln_tr("update.feed_bad", kFailed) == kFailed);
    if (g_ui_close) g_ui_close(NULL);
    CHECK(sfmp_tr(NULL, "sfmp.setup.provider_about", kFailed) == kFailed);   // the UI closed: the English text again
}

// ui_welcome.c: on a runtime with popups the Discord welcome is a two-column popup, shown once, the first time
// ONLINE > Connection is seen; Not now closes it, Join opens the invitation and closes it. Its pictures are files of the
// mod's folder (package: native/package/assets), and it is whole without them. A popup refused is the question.
static void welcome_init(void) {
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    mode_env("trace");
    g_ui_fake.popup = fu_popup; g_popup_ok = 1; g_columns = 1;
}
static void welcome_end(void) {
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();
}
static int about(float a, float b) { return a - b < 0.001f && b - a < 0.001f; }
// The package's picture into the mod's folder (take: 0 removes it there); 1 done.
static int welcome_asset(const char *package, const char *name, int take) {
    static uint8_t bytes[4 << 20];
    char from[1200], to[700];
    snprintf(to, sizeof to, "%s/assets", g_mod_dir);
#ifdef _WIN32
    _mkdir(to);
#else
    mkdir(to, 0755);
#endif
    snprintf(to, sizeof to, "%s/assets/%s", g_mod_dir, name);
    if (!take) return remove(to) == 0;
    snprintf(from, sizeof from, "%s/%s", package, name);
    long n = plat_read_file(from, bytes, sizeof bytes);
    FILE *f = n > 0 ? fopen(to, "wb") : NULL;
    if (!f) return 0;
    int ok = fwrite(bytes, 1, (size_t)n, f) == (size_t)n;
    return fclose(f) == 0 && ok;
}
static uint32_t nav_icon(const char *id) {
    for (int i = 0; i < g_nnav; i++)
        if (!strcmp(g_nav[i].id, id)) return __atomic_load_n(&g_nav[i].icon, __ATOMIC_SEQ_CST);
    return 0;
}
static uint32_t page_icon(const char *id) {
    for (int i = 0; i < g_npages; i++)
        if (!strcmp(g_pages[i].id, id)) return __atomic_load_n(&g_pages[i].icon, __ATOMIC_SEQ_CST);
    return 0;
}

// ONLINE BATTLE of a player not set up yet: the sign-in is held while the welcome, then the setup are on screen, goes on
// once the player may sign in, and is an account screen that was closed when the window goes.
typedef void (*HeldFrameFn)(SarCpu *c, uint64_t frame, void *user);
static HeldFrameFn g_held_frame[8];
static int g_nheld_frames;
static int32_t g_held_done;
static uint64_t g_held_answer;
static int fk_held_frame(HeldFrameFn fn, void *user) {
    (void)user;
    if (g_nheld_frames < 8) g_held_frame[g_nheld_frames++] = fn;
    return 1;
}
static void held_thread(void *arg) {
    SarCpu c = {0};
    ((SarGuestFn)arg)(&c);
    g_held_answer = c.x[0];
    plat_store(&g_held_done, 1);
}
static void held_frames(int n, const char *page, const char *entry) {
    static uint64_t frame;
    SarCpu c = {0};
    for (int i = 0; i < n && !plat_load(&g_held_done); i++) {
        for (int k = 0; k < g_nheld_frames; k++) g_held_frame[k](&c, ++frame, NULL);
        if (page) page_build(page, 0);
        if (entry) ui_build(entry, 0);
        usleep(10000);
    }
}
static void test_held_sign_in(void) {
    char ca[600];
    for (int way = 0; way < 3; way++) {
        welcome_init();
        snprintf(ca, sizeof ca, "%s/lobby-ca.pem", g_mod_dir);
        write_pem(ca);
        mode_env("online");
        if (way == 2) set("discord_shown", "1");
        g_ui_fake.open_entry = fu_open_entry;
        g_nheld_frames = 0;
        g_api_fake.on_guest_frame = fk_held_frame;
        CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
        SarGuestFn avail = find("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE");
        CHECK(avail != NULL && g_nheld_frames > 0);
        if (!avail) return;
        CHECK(step_until(UI_STEP_PROVIDER));
        g_cfg.server_set = 0;
        g_open_entry[0] = 0;
        g_npopups = 0;
        plat_store(&g_held_done, 0);
        PlatThread *t = plat_thread_new(held_thread, (void *)avail);
        for (int i = 0; i < 200 && !online_sign_in_held(); i++) usleep(10000);
        usleep(100000);
        CHECK(online_sign_in_held() && !plat_load(&g_held_done));
        if (way < 2) {                                   // the welcome comes first, and only it
            CHECK(g_npopups == 1 && !strcmp(g_popup_page, "welcome") && g_open_entry[0] == 0 && setting_is("discord_shown", "1"));
            held_frames(20, "welcome", NULL);
            if (way == 0) {                              // Not now: the setup
                g_press = "welcome.later";
                page_build("welcome", 0);
            } else {                                     // dismissed with Back: the setup all the same
                for (int i = 0; i < 40 && !g_open_entry[0]; i++) held_frames(10, NULL, NULL);
            }
        } else {
            CHECK(g_npopups == 0);                       // shown before: the setup at once
        }
        CHECK(!strcmp(g_open_entry, "options/setup"));
        held_frames(150, NULL, "setup");                 // on screen: the sign-in waits as long as it takes
        CHECK(!plat_load(&g_held_done) && online_sign_in_held());
        if (way == 0) g_cfg.server_set = 1;              // set up (here: the dev loop's lobby)
        for (int i = 0; i < 60 && !plat_load(&g_held_done); i++) held_frames(10, NULL, NULL);   // the window is gone
        plat_thread_join(t);
        CHECK(plat_load(&g_held_done) && g_held_answer == (way == 0 ? 0u : 0x27cu) && !online_sign_in_held());
        CHECK(strstr(g_notice, "choose a server") == NULL);
        g_cfg.server_set = 0;
        g_api_fake.on_guest_frame = NULL;
        welcome_end();
    }
}

static void test_welcome(void) {
    char package[1024] = "";
    float uv[4];
    // a picture is cut to its box, never bent: the middle of a wide one, the middle band of a tall one
    ui_welcome_cover(660, 420, 1280, 720, uv);
    CHECK(about(uv[0], (1 - (660.0f / 420) / (1280.0f / 720)) / 2) && about(uv[2], 1 - uv[0]) && uv[1] == 0 && uv[3] == 1);
    ui_welcome_cover(600, 400, 500, 1000, uv);
    CHECK(uv[0] == 0 && uv[2] == 1 && about(uv[1], 1.0f / 3) && about(uv[3], 2.0f / 3));
    if (g_hooks_path) {   // native/hooks.txt: the package is beside it
        snprintf(package, sizeof package, "%s", g_hooks_path);
        char *s = strrchr(package, '/'), *w = strrchr(package, '\\'), *cut = s > w ? s : w;
        snprintf(cut ? cut + 1 : package, 32, "package/assets");
    }
    int pictured = package[0] && welcome_asset(package, "community-bg.jpg", 1) && welcome_asset(package, "community-logo.png", 1);
    CHECK(pictured);

    // a runtime with popups, columns and textures: the popup's page beside the others; nothing at the start
    welcome_init();
    g_ui_fake.texture_create = fu_texture_create;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 7 && g_nnav == 9);
    {
        int popup = 0;
        for (int i = 0; i < g_npages; i++) popup += !strcmp(g_pages[i].id, "welcome") && g_pages[i].present == SAR_UI_PRESENT_POPUP;
        CHECK(popup == 1);
    }
    CHECK(step_until(UI_STEP_PROVIDER));
    CHECK(g_npopups == 0 && g_nasked == 0 && !setting_is("discord_shown", "1") && strstr(g_notice, "Discord") == NULL);
    ui_build("setup", 1);       // never over the setup
    ui_build("updates", 1);     // another entry of the tab is not its start entry
    ui_build("community", 1);
    CHECK(g_npopups == 0 && !setting_is("discord_shown", "1"));
    // the first build of Connection shows it, once
    ui_build("connection", 1);
    CHECK(g_npopups == 1 && !strcmp(g_popup_page, "welcome") && g_nasked == 0 && setting_is("discord_shown", "1"));
    ui_build("connection", 0);
    ui_build("connection", 1);
    CHECK(g_npopups == 1 && g_nasked == 0);
    // two columns: the card on the art at the left, the message and Not now at the right
    page_build("welcome", 1);
    CHECK(g_built.columns == 2 && g_built.headings == 1 && g_built.sections == 1 && g_built.buttons == 2);
    CHECK(about(g_column[0].weight, 1.1f) && g_column[0].align == SAR_UI_ALIGN_CENTER && about(g_column[0].inset, 40) &&
          g_column[0].flags == SAR_UI_COLUMN_DARK && g_column[0].background != NULL && g_column[0].size == sizeof(SarUiColumn));
    CHECK(about(g_column[1].weight, 1) && g_column[1].align == SAR_UI_ALIGN_START && !g_column[1].background && !g_column[1].flags);
    CHECK(strstr(g_text, "You're invited\nSpaceAnimalsMP\nJoin the Discord\n") != NULL && strstr(g_text, "SpaceAnimalsMP on Discord\n") != NULL);
    CHECK(strstr(g_text, "ONLINE > Community.\nNot now\ndiscord.gg/CE4yubxBR4\n") != NULL && strstr(g_text, "https://") == NULL);
    // the pictures come from the worker: the logo on the card, the art under it, cut to the column's box, and the
    // dark card over the art, 22 units inside the box
    if (pictured) {
        for (int i = 0; i < 400 && !(g_built.images == 1 && g_drawn.cmds == 1 && tex_side(g_drawn.texture[0], 0) > 2); i++) {
            usleep(50000);
            page_build("welcome", 0);
        }
        int w = tex_side(g_drawn.texture[0], 0), h = tex_side(g_drawn.texture[0], 1);
        CHECK(g_built.images == 1 && g_image && tex_side(g_image, 0) > 2 && g_image != g_drawn.texture[0]);
        CHECK(g_drawn.cmds == 1 && w > 2 && h > 2);   // the art alone: no card over it
        if (w > 2 && h > 2) {
            ui_welcome_cover(660, 420, (float)w, (float)h, uv);
            CHECK(about(g_drawn.uv[0], uv[0]) && about(g_drawn.uv[1], uv[1]) && about(g_drawn.uv[2], uv[2]) && about(g_drawn.uv[3], uv[3]));
        }
        // (no card: the picture is the whole background)
        // the logo is also the popup's icon, Community's in the sidebar and its card's
        for (int i = 0; i < 400 && !(nav_icon("community") && page_icon("welcome")); i++) usleep(50000);
        CHECK(nav_icon("community") == g_image && page_icon("welcome") == g_image && nav_icon("updates") == 0);
        ui_build("community", 1);
        CHECK(g_built.cards == 1 && g_built.card_icons == 1);
    }
    // Not now closes the popup and opens nothing; Join opens the invitation and closes the popup
    g_press = "welcome.later";
    page_build("welcome", 0);
    CHECK(g_popup_closes == 1 && g_popup_page[0] == 0 && g_opened_url[0] == 0);
    g_press = "welcome.join";
    page_build("welcome", 0);
    CHECK(g_popup_closes == 2 && !strcmp(g_opened_url, "https://discord.gg/CE4yubxBR4"));
    welcome_end();
    // the next start: shown already, nothing comes
    ui_reset();
    set("update", "off");
    mode_env("trace");
    g_ui_fake.popup = fu_popup; g_popup_ok = 1; g_columns = 1;
    CHECK(setting_is("discord_shown", "1") && sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    ui_build("connection", 1);
    CHECK(g_npopups == 0 && g_nasked == 0);
    welcome_end();

    // without the pictures' files: the same popup on a plain dark ground, no logo
    welcome_asset(package, "community-bg.jpg", 0);
    welcome_asset(package, "community-logo.png", 0);
    welcome_init();
    g_ui_fake.texture_create = fu_texture_create;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    CHECK(step_until(UI_STEP_PROVIDER));
    ui_build("connection", 1);
    CHECK(g_npopups == 1);
    for (int i = 0; i < 3; i++) {
        page_build("welcome", i == 0);
        usleep(100000);
    }
    CHECK(g_built.columns == 2 && g_built.images == 0 && g_built.buttons == 2 && g_column[0].flags == SAR_UI_COLUMN_DARK);
    CHECK(g_drawn.cmds == 1 && tex_side(g_drawn.texture[0], 0) == 2);   // a plain dark ground
    CHECK(nav_icon("community") == 0 && page_icon("welcome") == 0);
    welcome_end();
    // a runtime that makes no textures: nothing is drawn under the column, which keeps the player's theme
    welcome_init();
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    ui_build("connection", 1);
    page_build("welcome", 1);
    CHECK(g_npopups == 1 && g_built.columns == 2 && !g_column[0].background && !g_column[0].flags && g_built.buttons == 2);
    welcome_end();
    // a builder without columns: one under another, the same two buttons
    welcome_init();
    g_columns = 0;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    ui_build("connection", 1);
    CHECK(g_npopups == 1);
    page_build("welcome", 1);
    CHECK(g_built.columns == 0 && g_built.buttons == 2 && strstr(g_text, "Not now\ndiscord.gg/CE4yubxBR4\n") != NULL);
    g_press = "welcome.later";
    page_build("welcome", 0);
    CHECK(g_popup_closes == 1 && g_opened_url[0] == 0);
    welcome_end();

    // the runtime refuses the popup (its classic menu shows no mod's page): the question, as a runtime from before
    // popups asks it (test_ui), and once
    welcome_init();
    g_popup_ok = 0;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_nasked == 0);
    ui_build("connection", 1);
    CHECK(g_npopups == 0 && g_nasked == 1 && !strcmp(g_ask_id, "discord") && setting_is("discord_shown", "1"));
    ui_build("connection", 1);
    CHECK(g_nasked == 1);
    if (g_ask_cb) {
        g_ask_cb(NULL, "discord", 0);
        CHECK(strstr(g_opened_url, "discord.gg/CE4yubxBR4") != NULL);
    }
    welcome_end();
    // a runtime with neither a popup nor a question: nothing is shown, and nothing is recorded as shown
    welcome_init();
    g_ui_fake.popup = NULL; g_ui_fake.ask = NULL;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_npages == 6);
    ui_build("connection", 1);
    CHECK(g_npopups == 0 && g_nasked == 0 && !setting_is("discord_shown", "1"));
    welcome_end();
}

#include "test_invite.h"
// ---- ui_online.c and ui_friends.c: the setup, Connection, Servers, Profile and the friends drawer, against a fake seat
// server (the mod core's tests/fake_seat.py) ------------------------------------------------------------------------
static OnlineSnapshot snap(void) {
    OnlineSnapshot s;
    online_core_snapshot(&s);
    return s;
}
// A press on an entry that asks the server: built again once the account's action ended.
static void entry_act(const char *entry, const char *id) {
    uint32_t seq = snap().acct.seq;
    g_press = id;
    ui_build(entry, 0);
    for (int i = 0; i < 600 && (snap().acct.seq == seq || snap().acct.busy); i++) usleep(50000);
    ui_build(entry, 0);
}
static void profile_act(const char *id) { entry_act("profile", id); }
static int has_digits(const char *text, const char *six) { return six[0] && strstr(text, six) != NULL; }
// The fake seat server's own route: two names made friends, a request from a to b, or nothing between them.
static void fake_friends(const char *seat_url, const char *a, const char *b, const char *kind) {
    char url[128], json[160], body[256];
    snprintf(url, sizeof url, "%s/test/v1/friends", seat_url);
    snprintf(json, sizeof json, "{\"a\":\"%s\",\"b\":\"%s\",\"kind\":\"%s\"}", a, b, kind);
    PlatHttpResult h = plat_http("POST", url, NULL, json, body, sizeof body, 5000);
    CHECK(h.status == 204);
}
static int said_until(const char *what) {
    for (int i = 0; i < 400; i++) {
        if (said(what)) return 1;
        usleep(50000);
    }
    plat_lock(&g_said_lock);
    fprintf(stderr, "no toast \"%s\" in\n%s\n", what, g_said);
    plat_unlock(&g_said_lock);
    return 0;
}

// The fake server's policy becomes `text`, and it refuses who has not accepted it (enforce) or not.
static void fake_policy(const char *seat_url, const char *text, int enforce) {
    char url[300], json[300];
    snprintf(url, sizeof url, "%s/test/v1/config", seat_url);
    snprintf(json, sizeof json, "{\"text\": \"%s\", \"enforce\": %s}", text, enforce ? "true" : "false");
    char body[256];
    PlatHttpResult h = plat_http("POST", url, NULL, json, body, sizeof body, 5000);
    CHECK(h.status / 100 == 2);
}
// `name` accepts the fake server's policy of now, as the pages would have it stored.
static void fake_accept(const char *seat_url, const char *name, const char *pin) {
    SeatApiPresence p;
    memset(&p, 0, sizeof p);
    CHECK(seatapi_sign_in(seat_url, name, pin, &p).status == 200);
    CHECK(seatapi_privacy_put(seat_url, p.token, 1, p.privacy_version).status / 100 == 2);
    seatapi_presence_end(seat_url, p.token);
}

static void test_ui_online(const char *seat_url) {
    char pin[16] = "", line[300];
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("trace");
    g_holds = 1; g_ui_fake.open_entry = fu_open_entry;   // a runtime whose toasts are answered during play
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_nnav == 9);
    CHECK(step_until(UI_STEP_PROVIDER));
    g_press = "setup.provider.0";
    ui_build("setup", 1);
    CHECK(ui_until("setup", "Step 2 of 4"));

    // Advanced, a page over the tab: the directory's address is checked
    g_press = "srv.advanced";
    ui_build("setup", 0);
    CHECK(!strcmp(g_open_page, "sfmp.advanced"));
    page_build("sfmp.advanced", 1);
    CHECK(page_until("sfmp.advanced", "Server directory") && g_built.text_rows == 1 && g_built.toggles == 1);
    g_type_id = "srv.directory"; g_type_text = "http://example.com/";   // plain http on the internet: never asked
    page_build("sfmp.advanced", 0);
    CHECK(strstr(g_text, "That address cannot be used") != NULL);
    g_type_id = "srv.directory"; g_type_text = "";
    page_build("sfmp.advanced", 0);
    // Profile, should it be reached: a gamertag needs a server, and the way to one
    CHECK(ui_until("profile", "A gamertag belongs to a server") && g_built.text_rows == 0);
    g_press = "profile.to_servers";
    ui_build("profile", 0);
    CHECK(!strcmp(g_open_entry, "options/setup") && snap().acct.seq == 0);   // the setup, by open_entry
    // the friends drawer: nothing without a gamertag
    page_build("sfmp.friends", 1);
    CHECK(strstr(g_text, "finish Get connected first") != NULL && g_built.text_rows == 0);

    // a server by its address, on a page of its own: asked who it is before it can be used
    g_press = "srv.type";
    ui_build("setup", 0);
    CHECK(!strcmp(g_open_page, "sfmp.address"));
    page_build("sfmp.address", 1);
    CHECK(strstr(g_text, "Check") != NULL && strstr(g_text, "Use this server") == NULL);
    g_type_id = "srv.address"; g_type_text = "http://127.0.0.1:9";   // nothing listens there
    page_build("sfmp.address", 0);
    CHECK(page_until("sfmp.address", "Nothing answered at that address."));
    CHECK(strstr(g_text, "Use this server") == NULL);
    if (!seat_url) {
        if (g_ui_close) g_ui_close(NULL);
        if (g_exit_cb) g_exit_cb(g_exit_user);
        sfmp_log_open();
        return;
    }
    g_type_id = "srv.address"; g_type_text = seat_url;
    page_build("sfmp.address", 0);
    CHECK(page_until("sfmp.address", "Use this server") && strstr(g_text, "This is a SpaceAnimalsMP server.") != NULL);
    CHECK(strstr(g_text, "Ping") != NULL && strstr(g_text, " ms") != NULL && strstr(g_text, "0/24 playing") != NULL &&
          strstr(g_text, "Server version") != NULL);
    g_opens = 0;
    g_press = "srv.use_typed";                           // used: the page closes, and choosing a server is choosing to play online
    page_build("sfmp.address", 0);
    CHECK(g_opens == 1 && g_open_page[0] == 0);
    CHECK(ui_until("setup", "Step 3 of 4"));
    CHECK(setting_is("seat", seat_url) && setting_is("server", seat_url));
    CHECK(g_built.toggles == 0 && !setting_is("mode", "online"));   // no switch: online is a server being chosen
    g_press = "setup.back";                              // the step before: the server in use, and the way on
    ui_build("setup", 0);
    ui_build("setup", 0);
    CHECK(strstr(g_text, "Step 2 of 4") != NULL && strstr(g_text, "Playing on: ") != NULL && strstr(g_text, seat_url + 7) != NULL);
    g_press = "setup.continue";
    ui_build("setup", 0);
    ui_build("setup", 0);
    CHECK(strstr(g_text, "Step 3 of 4") != NULL);

    // step 3: a gamertag that is someone's asks for its PIN; a wrong one saves nothing
    CHECK(strstr(g_text, "Register a gamertag to play.") != NULL);
    snprintf(line, sizeof line, "It will be registered on %s.", seat_url + 7);
    CHECK(strstr(g_text, line) != NULL && g_built.text_rows == 1);
    g_type_id = "profile.name"; g_type_text = "x";       // no gamertag: said at once, nothing asked
    ui_build("setup", 0);
    {
        uint32_t seq = snap().acct.seq;
        g_press = "profile.register";
        ui_build("setup", 0);
        ui_build("setup", 0);
        CHECK(strstr(g_text, "3-16 letters") != NULL && snap().acct.seq == seq && !snap().acct.busy);
    }
    g_type_id = "profile.name"; g_type_text = "Rafa";
    ui_build("setup", 0);
    entry_act("setup", "profile.register");
    CHECK(strstr(g_text, "That gamertag is registered. If it's yours, enter its PIN.") != NULL && g_built.text_rows == 2);
    CHECK(!setting_is("pin_name", "Rafa"));
    g_type_id = "profile.pin_entry"; g_type_text = "000000";
    ui_build("setup", 0);
    entry_act("setup", "profile.use");
    CHECK(strstr(g_text, "Wrong PIN for this gamertag.") != NULL && !setting_is("pin_name", "Rafa"));

    // a new gamertag: registered at once, and its PIN on the step until the player has it; never in the log
    g_type_id = "profile.name"; g_type_text = "FoxMcCloud";
    ui_build("setup", 0);
    CHECK(g_built.text_rows == 1);                       // another name: the PIN's row is gone
    g_notice[0] = 0;
    entry_act("setup", "profile.register");
    fk_setting_get("pin", pin, sizeof pin);
    CHECK(strlen(pin) == 6 && setting_is("pin_name", "FoxMcCloud"));
    CHECK(strstr(g_text, "Step 3 of 4") != NULL && ui_online_step() == UI_STEP_ACCOUNT);
    CHECK(strstr(g_text, "FoxMcCloud is registered on") != NULL && strstr(g_text, "a new gamertag was created") != NULL);
    snprintf(line, sizeof line, "Your PIN: %s", pin);
    CHECK(strstr(g_text, line) != NULL && strstr(g_text, "Next") != NULL);
    CHECK(!has_digits(g_notice, pin));
    ui_build("setup", 1);                                // leaving the page and coming back: still there
    CHECK(strstr(g_text, line) != NULL);
    g_press = "profile.pin_ok";
    ui_build("setup", 0);
    CHECK(ui_until("setup", "Step 4 of 4") && !has_digits(g_text, pin));

    // step 4: the server's privacy policy, read on the page and accepted; the player is connected
    CHECK(ui_until("setup", "The fake server keeps a name") && g_built.docs == 1);
    CHECK(strstr(g_text, "Accept") != NULL && !setting_is("consent18", "1"));
    CHECK(nav_shown("connection") == 0 && (g_shortcut.flags & SAR_UI_HIDDEN));
    int (*no_popup)(void *, const char *) = g_ui_fake.popup;
    g_ui_fake.popup = fu_popup;
    int closes = g_popup_closes;
    entry_act("setup", "privacy.accept");
    CHECK(setting_is("consent18", "1") && step_until(UI_STEP_DONE));
    ui_build("connection", 1);                           // nothing is left to do: the window closes, once
    CHECK(g_popup_closes == closes + 1);
    ui_build("setup", 0);
    ui_build("connection", 0);
    CHECK(g_popup_closes == closes + 1);
    g_ui_fake.popup = no_popup;
    static const char *const kConnected[] = {"connection", "servers", "profile", "updates", "bug", "community", "debug"};
    for (int i = 0; i < 7; i++) CHECK(nav_shown(kConnected[i]) == 1);
    CHECK(nav_shown("friends") == 0);                    // the shortcut (Y) is the way to the friends drawer
    CHECK(nav_shown("setup") == 0 && !strcmp(page_start(), "connection") && !(g_shortcut.flags & SAR_UI_HIDDEN));
    ui_build("setup", 0);
    CHECK(strstr(g_text, "You are connected") != NULL);

    // Connection: the server, how it answers, the consent; this run started offline
    ui_build("connection", 1);
    CHECK(ui_until("connection", " ms") && strstr(g_text, "fake\n") != NULL && strstr(g_text, seat_url + 7) != NULL);
    CHECK(strstr(g_text, "Not connected yet: the game goes online at its next start.") != NULL);
    CHECK(strstr(g_text, "0/24 playing") != NULL && strstr(g_text, "can play here") != NULL && strstr(g_text, "Accepted\n") != NULL);
    CHECK(g_built.toggles == 0 && strstr(g_text, "Switch Server") != NULL && strstr(g_text, "Disconnect") != NULL);
    g_press = "conn.privacy_open";
    ui_build("connection", 0);
    CHECK(!strcmp(g_open_page, "sfmp.privacy"));
    page_build("sfmp.privacy", 1);
    CHECK(page_until("sfmp.privacy", "The fake server keeps a name") && strstr(g_text, "Withdraw My Consent") != NULL);
    g_press = "conn.switch";
    ui_build("connection", 0);
    CHECK(!strcmp(g_open_entry, "options/servers"));   // the Servers entry, by open_entry
    page_build("sfmp.servers", 1);
    CHECK(page_until("sfmp.servers", "Playing on: fake"));
    ui_build("servers", 1);
    CHECK(strstr(g_text, "Playing on: fake") != NULL && strstr(g_text, "Type an address") != NULL && !has_digits(g_text, pin));

    // Profile: the gamertag's card; the PIN only while the player asks to see it
    ui_build("profile", 1);
    CHECK(ui_until("profile", "Registered on") && !has_digits(g_text, pin) && strstr(g_text, "Show My PIN") != NULL);
    CHECK(strstr(g_text, "Online play starts with the game's next start.") != NULL);
    g_press = "profile.pin_show";
    ui_build("profile", 0);
    CHECK(ui_until("profile", line) && strstr(g_text, "Hide the PIN") != NULL);
    g_press = "profile.pin_hide";
    ui_build("profile", 0);
    CHECK(ui_until("profile", "Show My PIN") && !has_digits(g_text, pin));
    g_press = "profile.pin_show";
    ui_build("profile", 0);
    CHECK(ui_until("profile", line));
    ui_build("profile", 1);                              // left and shown again: not there unasked
    CHECK(ui_until("profile", "Show My PIN") && !has_digits(g_text, pin));
    {
        static char log[1 << 20];
        char path[600];
        snprintf(path, sizeof path, "%s/starfoxmp.log", g_mod_dir);
        FILE *f = fopen(path, "rb");   // (the mod has it open, and writes each line through)
        long n = f ? (long)fread(log, 1, sizeof log - 1, f) : 0;
        if (f) fclose(f);
        log[n > 0 ? n : 0] = 0;
        CHECK(n > 0 && strstr(log, "account: registered FoxMcCloud") != NULL && !has_digits(log, pin));
    }

    // Friends: the entry (a runtime without shortcuts shows it) says who is around and opens the drawer; adding by gamertag, said in the drawer and by a toast
    CHECK(ui_until("friends", "Friends online: 0 of 0"));
    g_press = "friends.open";
    ui_build("friends", 0);
    CHECK(!strcmp(g_open_page, "sfmp.friends"));
    page_build("sfmp.friends", 1);
    CHECK(page_until("sfmp.friends", "No friends yet") && strstr(g_text, "Add a friend") != NULL);
    g_type_id = "friends.name"; g_type_text = "x";
    page_build("sfmp.friends", 0);
    g_press = "friends.add";
    page_build("sfmp.friends", 0);
    page_build("sfmp.friends", 0);
    CHECK(strstr(g_text, "A gamertag is 3 to 16 letters") != NULL);
    g_type_id = "friends.name"; g_type_text = "Nobody99";
    page_build("sfmp.friends", 0);
    g_press = "friends.add";
    page_build("sfmp.friends", 0);
    CHECK(page_until("sfmp.friends", "No player named Nobody99 on this server.") && said_until("No player named Nobody99"));
    g_type_id = "friends.name"; g_type_text = "Rafa";
    page_build("sfmp.friends", 0);
    g_press = "friends.add";
    page_build("sfmp.friends", 0);
    CHECK(page_until("sfmp.friends", "Friend request sent to Rafa.") && said_until("Friend request sent to Rafa.|sfmp.friends"));
    CHECK(page_until("sfmp.friends", "Requests you sent") && strstr(g_text, "Waiting for their answer") != NULL);
    // Rafa accepts: a friend, and a toast says so; nobody's presence was news
    fake_friends(seat_url, "Rafa", "FoxMcCloud", "friends");
    CHECK(said_until("Rafa accepted your friend request") && page_until("sfmp.friends", "Offline"));
    CHECK(strstr(g_text, "Requests you sent") == NULL && !said(" is playing"));
    CHECK(strstr(g_text, "To invite a friend, choose INVITE FRIENDS") != NULL);   // no invitation of the game is held
    CHECK(ui_until("friends", "Friends online: 0 of 1"));
    // Luz asks: a toast, the badge on the shortcut, and Accept in the drawer
    fake_friends(seat_url, "Luz", "FoxMcCloud", "request");
    CHECK(said_until("Luz sent you a friend request|\n"));   // held to accept: it opens no page
    CHECK(g_toast_hold == SAR_UI_BUTTON_A && g_toast_dismiss == SAR_UI_BUTTON_B && g_toast_hold_cb != NULL);
    CHECK(page_until("sfmp.friends", "Wants to be your friend") && strstr(g_text, "Accept") != NULL && strstr(g_text, "Decline") != NULL);
    for (int i = 0; i < 100 && g_shortcut.badge != 1; i++) usleep(50000);
    CHECK(g_shortcut.badge == 1 && nav_badge("friends") == 1);
    if (g_toast_hold_cb) g_toast_hold_cb(g_toast_user);  // OK held on the toast: accepted
    CHECK(page_until("sfmp.friends", "You and Luz are friends now.") && said_until("You and Luz are friends now."));
    // a runtime from before those toasts: the toast points at the drawer, where Decline is
    g_holds = 0; g_ui_fake.open_entry = NULL;
    ui_toast_holds(&g_ui_fake, 1);
    fake_friends(seat_url, "Rafa", "FoxMcCloud", "none");
    fake_friends(seat_url, "Rafa", "FoxMcCloud", "request");
    CHECK(said_until("Rafa sent you a friend request|sfmp.friends"));
    CHECK(page_until("sfmp.friends", "Wants to be your friend"));
    g_press = "r:Rafa"; g_press_action = 1;
    page_build("sfmp.friends", 0);
    CHECK(page_until("sfmp.friends", "Rafa's request declined."));
    fake_friends(seat_url, "Rafa", "FoxMcCloud", "friends");
    CHECK(page_until("sfmp.friends", "Rafa\n"));
    for (int i = 0; i < 100 && g_shortcut.badge != 0; i++) usleep(50000);
    CHECK(g_shortcut.badge == 0);
    // a friend removed, after the question
    g_press = "f:Rafa";
    page_build("sfmp.friends", 0);                       // the question, dismissed: still a friend
    CHECK(!strcmp(g_asked, "friends.remove_yes") && strstr(g_text, "Remove Rafa from your friends?") != NULL);
    page_build("sfmp.friends", 0);
    CHECK(g_asked[0] == 0 && strstr(g_text, "Rafa\n") != NULL);
    g_press = "f:Rafa";
    g_answer = 1;
    page_build("sfmp.friends", 0);
    CHECK(page_until("sfmp.friends", "Rafa is no longer your friend."));
    CHECK(ui_until("friends", "Friends online: 0 of 1"));

    // the check, another gamertag kept, the consent withdrawn and given again, signing out with its question
    ui_build("profile", 1);
    profile_act("profile.check");
    CHECK(strstr(g_text, "Signed in as FoxMcCloud.") != NULL);
    g_press = "profile.change";
    ui_build("profile", 0);
    ui_build("profile", 0);
    CHECK(strstr(g_text, "Nothing changes until you press Register or Sign In.") != NULL && strstr(g_text, "Register") != NULL);
    g_press = "profile.have_pin";
    ui_build("profile", 0);
    ui_build("profile", 0);
    CHECK(g_built.text_rows == 2 && strstr(g_text, "Sign In") != NULL);
    g_press = "profile.keep";
    ui_build("profile", 0);
    ui_build("profile", 0);
    CHECK(strstr(g_text, "Registered on") != NULL && setting_is("pin_name", "FoxMcCloud"));
    page_build("sfmp.privacy", 1);
    g_press = "privacy.withdraw";
    page_build("sfmp.privacy", 0);
    {
        uint32_t seq = snap().acct.seq;
        g_answer = 1;
        page_build("sfmp.privacy", 0);
        CHECK(!strcmp(g_asked, "privacy.withdraw_yes"));
        for (int i = 0; i < 600 && (snap().acct.seq == seq || snap().acct.busy); i++) usleep(50000);
    }
    CHECK(!setting_is("consent18", "1") && step_until(UI_STEP_PRIVACY) && nav_shown("friends") == 0);
    CHECK(ui_until("setup", "Step 4 of 4"));
    entry_act("setup", "privacy.accept");
    CHECK(setting_is("consent18", "1") && step_until(UI_STEP_DONE));
    ui_build("profile", 1);
    g_press = "profile.sign_out";
    ui_build("profile", 0);
    ui_build("profile", 0);                              // the question, dismissed: nothing happens
    CHECK(!strcmp(g_asked, "profile.sign_out_yes") && strstr(g_text, "Sign out on this device?") != NULL);
    ui_build("profile", 0);
    CHECK(g_asked[0] == 0 && setting_is("pin_name", "FoxMcCloud"));
    g_press = "profile.sign_out";
    ui_build("profile", 0);
    {
        uint32_t seq = snap().acct.seq;
        g_answer = 1;
        ui_build("profile", 0);
        for (int i = 0; i < 600 && (snap().acct.seq == seq || snap().acct.busy); i++) usleep(50000);
    }
    ui_build("profile", 0);
    CHECK(setting_is("pin_name", "") && setting_is("pin", "") && strstr(g_text, "Signed out on this device.") != NULL);
    CHECK(step_until(UI_STEP_ACCOUNT));                  // no gamertag: the setup is back, at its step

    // the gamertag again with the PIN the player wrote down; then deleted from the server
    ui_build("setup", 1);
    CHECK(strstr(g_text, "Step 3 of 4") != NULL);
    g_type_id = "profile.name"; g_type_text = "FoxMcCloud";
    ui_build("setup", 0);
    g_press = "profile.have_pin";
    ui_build("setup", 0);
    g_type_id = "profile.pin_entry"; g_type_text = pin;
    ui_build("setup", 0);
    entry_act("setup", "profile.use");
    CHECK(setting_is("pin_name", "FoxMcCloud") && setting_is("pin", pin) && !has_digits(g_text, pin));   // a typed PIN is never shown
    for (int i = 0; i < 400 && ui_online_step() < UI_STEP_PRIVACY; i++) usleep(50000);
    if (ui_online_step() == UI_STEP_PRIVACY) {           // signing out forgot the consent on this device
        CHECK(ui_until("setup", "Step 4 of 4"));
        entry_act("setup", "privacy.accept");
    }
    CHECK(step_until(UI_STEP_DONE));
    ui_build("profile", 1);
    CHECK(ui_until("profile", "Danger zone"));
    g_press = "profile.delete";
    ui_build("profile", 0);
    {
        uint32_t seq = snap().acct.seq;
        g_answer = 1;
        ui_build("profile", 0);
        CHECK(!strcmp(g_asked, "profile.delete_yes"));
        for (int i = 0; i < 600 && (snap().acct.seq == seq || snap().acct.busy); i++) usleep(50000);
    }
    ui_build("profile", 0);
    CHECK(setting_is("pin_name", "") && strstr(g_text, "Profile deleted.") != NULL);

    // Disconnect, after its question: no server, and the setup asks for one again
    ui_build("connection", 1);
    g_press = "conn.disconnect";
    ui_build("connection", 0);
    g_answer = 1;
    ui_build("connection", 0);
    CHECK(!strcmp(g_asked, "conn.disconnect_yes"));
    CHECK(ui_until("connection", "No server chosen"));
    CHECK(setting_is("seat", "") && setting_is("server", "") && step_until(UI_STEP_SERVER));
    CHECK(ui_until("profile", "A gamertag belongs to a server"));
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // a runtime without home items, a connected player: Friends is an entry of the sidebar
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("trace");
    set("provider", "starfoxmp");
    set("seat", seat_url);
    set("pin_name", "Rafa");
    set("pin", "222222");
    set("consent18", "1");
    fake_accept(seat_url, "Rafa", "222222");
    g_ui_fake.home_item = NULL;
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_nhome == 0);
    CHECK(step_until(UI_STEP_DONE) && nav_shown("friends") == 1 && nav_shown("connection") == 1);
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // online play on, a server and a profile in the settings: the seat plays with it, and a change before the game
    // signs in is this run's (seat.c seat_apply)
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("online");
    set("seat", seat_url);
    set("pin_name", "Rafa");
    set("pin", "222222");
    char no_ca[600];   // a fresh install: no certificate file, the server's own is the one the game gets
    snprintf(no_ca, sizeof no_ca, "%s/lobby-ca.pem", g_mod_dir);
    remove(no_ca);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_cfg.mode == SFMP_ONLINE);
    if (g_cfg.mode == SFMP_ONLINE) {
        CHECK(step_until(UI_STEP_PRIVACY));              // the policy is not accepted yet: the setup's last step
        CHECK(ui_until("profile", "This game is signed in with it."));
        CHECK(ui_until("connection", "Connected as Rafa") && strstr(g_text, "Not accepted") != NULL && strstr(g_text, "Lobby") != NULL);
        g_press = "profile.change";
        ui_build("profile", 0);
        g_type_id = "profile.name"; g_type_text = "Luz";
        ui_build("profile", 0);
        g_press = "profile.have_pin";
        ui_build("profile", 0);
        g_type_id = "profile.pin_entry"; g_type_text = "333333";
        ui_build("profile", 0);
        profile_act("profile.use");
        CHECK(setting_is("pin_name", "Luz") && strstr(g_text, "Signed in as Luz.") != NULL);
        CHECK(ui_until("connection", "Connected as Luz"));
        CHECK(ui_until("profile", "This game is signed in with it."));
        // the game signs in: from here the run keeps its account, and the page says so
        CHECK(seat_ticket_wait(5000) == 1 && g_cfg.ticket[0] != 0);
        SarGuestFn certs = find("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj");
        uint8_t der[128];
        uint64_t at = 0;
        SarCpu cc = {0};
        cc.x[0] = (uint64_t)(uintptr_t)&at, cc.x[1] = (uint64_t)(uintptr_t)der, cc.x[2] = sizeof der;
        if (certs) certs(&cc);
        CHECK(certs && cc.x[0] == 0 && *(uint32_t *)(der + 8) == sizeof kServerDer && !memcmp(der + 24, kServerDer, sizeof kServerDer));
        g_press = "profile.change";
        ui_build("profile", 0);
        g_type_id = "profile.name"; g_type_text = "Rafa";
        ui_build("profile", 0);
        g_press = "profile.have_pin";
        ui_build("profile", 0);
        g_type_id = "profile.pin_entry"; g_type_text = "222222";
        ui_build("profile", 0);
        profile_act("profile.use");
        CHECK(setting_is("pin_name", "Rafa"));
        CHECK(ui_until("profile", "The game signed in already: this takes effect the next time it starts."));
        ui_build("connection", 0);
        CHECK(strstr(g_text, "Connected as Luz") != NULL);
    }
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // the policy changed since the player accepted it: the next start asks again
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("trace");
    set("provider", "starfoxmp");
    set("seat", seat_url);
    set("pin_name", "Rafa");
    set("pin", "222222");
    set("consent18", "1");
    fake_policy(seat_url, "A changed policy.", 0);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0);
    for (int i = 0; i < 200 && setting_is("consent18", "1"); i++) usleep(50000);
    CHECK(!setting_is("consent18", "1") && step_until(UI_STEP_PRIVACY));
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // a friend request waiting in the settings does not accept the new policy for the player
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("online");
    set("provider", "starfoxmp");
    set("seat", seat_url);
    set("pin_name", "Rafa");
    set("pin", "222222");
    set("consent18", "1");
    set("friend_add", "Luz");
    fake_policy(seat_url, "A new policy.", 0);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_cfg.mode == SFMP_ONLINE);
    for (int i = 0; i < 200 && setting_is("consent18", "1"); i++) usleep(50000);
    CHECK(!setting_is("consent18", "1") && step_until(UI_STEP_PRIVACY) && setting_is("friend_add", "Luz"));
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();

    // a server that refuses the seat until its policy is accepted: the page accepts it, also after the game asked for
    // its ticket, and this run is seated
    ui_reset();
    g_nsettings = 0;
    set("update", "off");
    set("discord_shown", "1");
    mode_env("online");
    set("provider", "starfoxmp");
    set("seat", seat_url);
    set("pin_name", "Rafa");
    set("pin", "222222");
    set("consent18", "1");
    fake_policy(seat_url, "Another new policy.", 1);
    CHECK(sar_plugin_init(&g_api_fake, 1, NULL) == 0 && g_cfg.mode == SFMP_ONLINE);
    CHECK(seat_ticket_wait(1500) == 0 && step_until(UI_STEP_PRIVACY) && !setting_is("consent18", "1"));
    CHECK(seat_status(NULL, 0, NULL, 0) == SEAT_REFUSED);
    CHECK(ui_until("connection", "This server asks you to accept its privacy policy first."));
    ui_build("setup", 1);
    CHECK(ui_until("setup", "Another new policy."));
    entry_act("setup", "privacy.accept");
    CHECK(setting_is("consent18", "1") && seat_ticket_wait(5000) == 1);
    CHECK(seat_status(NULL, 0, NULL, 0) == SEAT_SEATED && step_until(UI_STEP_DONE));
    if (g_ui_close) g_ui_close(NULL);
    if (g_exit_cb) g_exit_cb(g_exit_user);
    sfmp_log_open();
    fake_policy(seat_url, "The last policy.", 0);
}

// ---- prof.c: where a slow frame's time went ---------------------------------------------------------------------------
static void prof_slow(SarCpu *c) {   // an override that blocks, as a poll with a timeout does
    uint64_t w = prof_wait_begin();
    plat_sleep_ms(30);
    prof_wait_end(w);
    c->x[0] = 5;
}
static void prof_quick(SarCpu *c) { c->x[0] = 6; }
static volatile int g_prof_done;
static void prof_thread(void *arg) {
    SarCpu c;
    memset(&c, 0, sizeof c);
    c.x[30] = 0x7100002222ull;
    ((SarGuestFn)arg)(&c);
    g_prof_done = 1;
}
static void test_prof(void) {
    static char out[6000];
    static const char kNick[] = "_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE";
    SarGuestFn slow = prof_wrap(kNick, NULL, prof_slow), quick = prof_wrap("poll", "passed on", prof_quick);
    CHECK(slow != prof_slow && quick != prof_quick && slow != quick);
    CHECK(prof_wrap(kNick, NULL, prof_slow) == slow);   // the same function under the same name: the same entry
    CHECK(prof_wrap("poll", NULL, NULL) == NULL);
    prof_frame(NULL, 0);                                // what the tests before this one left
    SarCpu c;
    memset(&c, 0, sizeof c);
    c.x[30] = 0x7100001111ull;
    slow(&c);
    CHECK(c.x[0] == 5);                                 // the override itself ran, on the same SarCpu
    slow(&c);
    quick(&c);
    CHECK(c.x[0] == 6);
    sfmp_log("prof: a line in the frame");
    g_prof_done = 0;
    CHECK(plat_thread_start(prof_thread, (void *)slow));
    for (int i = 0; i < 5000 && !g_prof_done; i++) plat_sleep_ms(1);
    plat_sleep_ms(20);                                  // the thread's call has returned and is counted
    size_t n = prof_frame(out, sizeof out);
    CHECK(n > 0 && n == strlen(out) && out[n - 1] == '\n');
    CHECK(!strncmp(out, "log writes: ", 12));
    char *mine = strstr(out, "frame thread "), *other = strstr(out, "\nthread ");
    CHECK(mine && other && mine < other);
    if (mine && other) {
        *other++ = 0;   // the frame thread's line, then the other thread's
        double total = 0, waiting = 0;
        unsigned calls = 0;
        const char *at = strstr(mine, ": ");
        CHECK(at && sscanf(at, ": %lf ms in %u calls of the mod's functions (%lf ms waiting)", &total, &calls, &waiting) == 3);
        CHECK(calls == 3 && waiting >= 50.0 && total >= waiting && total < 5000.0);
        // the slowest first, by its readable name, with the caller of its longest call; the tag of a call passed on
        const char *a = strstr(mine, "nn::account::GetNickname x2 "), *b = strstr(mine, "poll [passed on] x1 ");
        CHECK(a && b && a < b);
        CHECK(a && strstr(a, "waiting ") && strstr(a, "caller 0x7100001111") && strstr(a, "caller 0x7100001111") < b);
        CHECK(b && !strstr(b, "waiting "));
        CHECK(!strstr(mine, PROF_LOG));   // the log's own time is the first line's
        CHECK(strstr(other, "nn::account::GetNickname x1 ") && strstr(other, "caller 0x7100002222"));
        CHECK(sscanf(strstr(other, ": "), ": %lf ms in %u calls", &total, &calls) == 2 && calls == 1 && total >= 25.0);
    }
    // one frame's numbers: the next frame starts empty
    n = prof_frame(out, sizeof out);
    CHECK(strstr(out, "frame thread ") && strstr(out, "no time in the mod's functions") && !strstr(out, "\nthread "));
    // a small buffer is filled, not overrun
    slow(&c);
    char small[40];
    n = prof_frame(small, sizeof small);
    CHECK(n < sizeof small && strlen(small) == n);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _putenv("SFMP_DIRECTORY=none");   // the release's directory is never asked by a test
#else
    setenv("SFMP_DIRECTORY", "none", 1);
#endif
    snprintf(g_mod_dir, sizeof g_mod_dir, "%s", argc > 1 ? argv[1] : ".");
    g_hooks_path = argc > 2 ? argv[2] : NULL;
    static char seat_url[64];   // the fake seat server (argv[3]: the file with its port); none: that part is skipped
    char port[16] = "";
    long port_len = argc > 3 ? plat_read_file(argv[3], port, sizeof port - 1) : 0;
    if (port_len > 0 && atoi(port) > 0) snprintf(seat_url, sizeof seat_url, "http://127.0.0.1:%d", atoi(port));
    test_hostmap();
    test_trace_mode();
    test_mode_setting();
    test_trace_net();
    g_old_api = 1;   // a runtime without vreg / fiber_to_thread / guest_alloc: the mod's own ways around
    test_trace_net();
    g_old_api = 0;
    test_online_mode();
    test_online_slot2();
    test_online_without_ca();
    test_other_game_version();
    test_features();
    test_ui();
    test_welcome();
    test_held_sign_in();
    test_ui_online(seat_url[0] ? seat_url : NULL);
    test_seat();
    test_invite_parse();
    test_invite_ui();
    test_old_runtime();
    test_crypto();
    test_prof();
    sfmp_log_close();
    printf("test_plugin: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
