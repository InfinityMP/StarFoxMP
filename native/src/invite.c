// StarFoxMP: game invitations between friends through the seat server.
//
// On a Switch, INVITE FRIENDS hands the system an invitation (nn::friends::StartFriendInvitation: the system picks
// the friends; StartSendingFriendInvitation: given friends) carrying 0x48 bytes of the game's app data (the sender's
// account and user id, its party lobby and sign-in session). The recipient's system raises the invitation
// notification event and the game pops the app data (TryPopFriendInvitationNotificationInfo), then asks the host to
// let it in over the game's own messaging. The recomp has no friend service, so the mod carries the app data:
// POST /seat/v1/invites to every friend (the seat server keeps the friendships), and the recipient polls
// GET /seat/v1/invites. online.c raises the event and pops from the queue kept here.

#include "sfmp.h"
#include "common/seatapi.h"
#include "common/plat.h"
#include "common/plat_http.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define INVITE_POLL_MS 2000
#define INVITE_QUEUE 8

static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static unsigned char g_out[INVITE_DATA_MAX];
static size_t g_out_len;
static int g_out_pending;
static unsigned char g_in[INVITE_QUEUE][INVITE_DATA_MAX];
static size_t g_in_len[INVITE_QUEUE];
static int g_in_n;
static atomic_int g_stop;
static PlatThread *g_thread;

static void lock(void) { while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {} }
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

void invite_send(const void *data, size_t len) {
    if (!data || !len) return;
    if (len > INVITE_DATA_MAX) len = INVITE_DATA_MAX;
    lock();
    memcpy(g_out, data, len);
    g_out_len = len;
    g_out_pending = 1;
    unlock();
    sfmp_log("invite: the game invites its friends (%zu bytes)", len);
}

int invite_pending(void) {
    lock();
    int n = g_in_n;
    unlock();
    return n > 0;
}

size_t invite_pop(void *out, size_t cap) {
    size_t len = 0;
    lock();
    if (g_in_n > 0) {
        len = g_in_len[0] < cap ? g_in_len[0] : cap;
        memcpy(out, g_in[0], len);
        memmove(g_in[0], g_in[1], sizeof g_in[0] * (size_t)(g_in_n - 1));
        memmove(&g_in_len[0], &g_in_len[1], sizeof g_in_len[0] * (size_t)(g_in_n - 1));
        g_in_n--;
    }
    unlock();
    return len;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The value of "key" inside [obj, end): a quoted string's span.
static int field_span(const char *obj, const char *end, const char *key, const char **b, const char **e) {
    char pat[24];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    size_t n = strlen(pat);
    for (const char *p = obj; p + n < end; p++) {
        if (memcmp(p, pat, n)) continue;
        const char *q = p + n;
        while (q < end && (*q == ' ' || *q == ':')) q++;
        if (q >= end || *q != '"') return 0;
        const char *z = memchr(q + 1, '"', (size_t)(end - q - 1));
        if (!z) return 0;
        *b = q + 1;
        *e = z;
        return 1;
    }
    return 0;
}

// The invitations in a GET answer: {"invites":[{"at":..,"data":"<hex>","from":".."},...]}, fields in any order.
int invite_parse(const char *body, void (*each)(const char *from, const unsigned char *data, size_t len)) {
    int n = 0;
    const char *p = strstr(body, "\"invites\"");
    if (!p) return 0;
    while ((p = strchr(p, '{')) != NULL) {
        const char *end = strchr(p, '}');
        if (!end) break;
        const char *fb, *fe, *db, *de;
        char from[SEATAPI_NAME_MAX + 1] = "";
        if (field_span(p, end, "from", &fb, &fe) && (size_t)(fe - fb) < sizeof from) {
            memcpy(from, fb, (size_t)(fe - fb));
            from[fe - fb] = 0;
        }
        unsigned char data[INVITE_DATA_MAX];
        size_t len = 0;
        int ok = field_span(p, end, "data", &db, &de) && (de - db) % 2 == 0 && de > db;
        for (const char *q = db; ok && q < de && len < sizeof data; q += 2) {
            if (hexval(q[0]) < 0 || hexval(q[1]) < 0) ok = 0;
            else data[len++] = (unsigned char)(hexval(q[0]) << 4 | hexval(q[1]));
        }
        if (ok && len) { each(from, data, len); n++; }
        p = end + 1;
    }
    return n;
}
static void received(const char *from, const unsigned char *data, size_t len) {
    lock();
    if (g_in_n < INVITE_QUEUE) {
        memcpy(g_in[g_in_n], data, len);
        g_in_len[g_in_n] = len;
        g_in_n++;
    }
    unlock();
    sfmp_log("invite: %s invites you (%zu bytes)", from[0] ? from : "a friend", len);
}

static void sleep_unless_stopped(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !atomic_load(&g_stop); t += 100) plat_sleep_ms(100);
}

static void invite_thread(void *arg) {
    (void)arg;
    char base[256], name[SEATAPI_NAME_MAX + 1], pin[SEATAPI_PIN_LEN + 1], token[160] = "";
    while (!atomic_load(&g_stop) && !seat_credentials(base, sizeof base, name, sizeof name, pin, sizeof pin))
        sleep_unless_stopped(1000);
    while (!atomic_load(&g_stop)) {
        if (!token[0]) {
            SeatApiPresence p;
            SeatApiResult r = seatapi_sign_in(base, name, pin, &p);
            if (r.status != 200 && r.status != 201) {
                sfmp_log("invite: sign-in to the seat server failed (%d %s); again in 30 s", r.status, r.code);
                sleep_unless_stopped(30000);
                continue;
            }
            snprintf(token, sizeof token, "%s", p.token);
        }
        char url[400], body[4096];
        lock();
        int send = g_out_pending;
        char json[2 * INVITE_DATA_MAX + 64];
        if (send) {
            int o = snprintf(json, sizeof json, "{\"to\":[],\"data\":\"");
            for (size_t i = 0; i < g_out_len; i++) o += snprintf(json + o, sizeof json - (size_t)o, "%02x", g_out[i]);
            snprintf(json + o, sizeof json - (size_t)o, "\"}");
            g_out_pending = 0;
        }
        unlock();
        snprintf(url, sizeof url, "%s/seat/v1/invites", base);
        if (send) {
            PlatHttpResult h = plat_http("POST", url, token, json, body, sizeof body, 10000);
            if (h.status == 200) sfmp_log("invite: sent (%.200s)", body);
            else sfmp_log("invite: sending failed (HTTP %d)", h.status);
            if (h.status == 401) { token[0] = 0; lock(); g_out_pending = 1; unlock(); continue; }
        }
        body[0] = 0;
        PlatHttpResult h = plat_http("GET", url, token, NULL, body, sizeof body, 10000);
        if (h.status == 200) invite_parse(body, received);
        else if (h.status == 401) { token[0] = 0; continue; }
        sleep_unless_stopped(INVITE_POLL_MS);
    }
    if (token[0]) seatapi_presence_end(base, token);
}

int invite_start(void) {
    atomic_store(&g_stop, 0);
    g_thread = plat_thread_new(invite_thread, NULL);
    return g_thread != NULL;
}

void invite_stop(void) {
    atomic_store(&g_stop, 1);
    if (g_thread) { plat_thread_join(g_thread); g_thread = NULL; }
}
