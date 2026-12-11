// SpaceAnimalsMP: game invitations between friends through the seat server.
//
// On a Switch, INVITE FRIENDS hands the system an invitation (nn::friends::StartFriendInvitation: the system picks
// the friends; StartSendingFriendInvitation: given friends) carrying 0x48 bytes of the game's app data (the sender's
// account and user id, its party lobby and sign-in session). The recipient's system raises the invitation
// notification event and the game pops the app data (TryPopFriendInvitationNotificationInfo), then asks the host to
// let it in over the game's own messaging. The recomp has no friend service, so the mod carries the app data and
// plays the system's two parts (invite_ui.c):
//   - sending: the invitation is held and the friends picker opens; POST /seat/v1/invites goes to the friends the
//     player chose there (the seat server keeps the friendships and says who is in the game). Closing the picker
//     without choosing sends nothing. Where the runtime cannot show the picker, every friend is invited, as before;
//   - receiving: GET /seat/v1/invites is polled; an invitation waits for the player's answer (the notification, held
//     to accept) and only an accepted one reaches the game: online.c raises the event and pops from the queue here.
// Only the game's private matches use this: matchmaking never comes through here.

#include "sfmp.h"
#include "seatapi.h"
#include "plat.h"
#include "plat_http.h"
#include "product.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define INVITE_POLL_MS 2000
#define INVITE_QUEUE 8
#define FRIENDS_WANTED_MS 4000   // the picker asked for the list this recently: it is read again at each poll

_Static_assert(INVITE_NAME_MAX == SEATAPI_NAME_MAX, "a gamertag's length");

typedef struct Incoming {
    char from[INVITE_NAME_MAX + 1];
    unsigned char data[INVITE_DATA_MAX];
    size_t len;
} Incoming;

static atomic_flag g_lock = ATOMIC_FLAG_INIT;
// sending: the game's invitation, and who gets it
static unsigned char g_out[INVITE_DATA_MAX];
static size_t g_out_len;
static int g_out_all;                              // to every friend (no picker)
static InviteFriend g_friends[SEATAPI_FRIENDS_MAX];
static int g_nfriends, g_friends_status;           // INVITE_FRIENDS_*
static uint64_t g_friends_wanted;                  // plat_ms of the picker's last build (0: never)
// receiving: waiting for the player's answer, then accepted and waiting for the game
static Incoming g_ask[INVITE_QUEUE];
static int g_ask_n;
static unsigned char g_in[INVITE_QUEUE][INVITE_DATA_MAX];
static size_t g_in_len[INVITE_QUEUE];
static int g_in_n;
static atomic_int g_stop, g_wake;
static atomic_int g_running;   // the thread that sends runs
static atomic_int g_served;    // the friends service keeps g_friends current: the thread does not read the list itself
static PlatThread *g_thread;

static void lock(void) { while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {} }
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

// ---- sending ------------------------------------------------------------------------------------------------------
void invite_begin(const void *data, size_t len) {
    if (!data || !len) return;
    if (len > INVITE_DATA_MAX) len = INVITE_DATA_MAX;
    lock();
    memcpy(g_out, data, len);
    g_out_len = len;
    g_out_all = 0;
    for (int i = 0; i < g_nfriends; i++) g_friends[i].sent = INVITE_NOT_SENT;   // a new invitation: nobody has it yet
    g_friends_wanted = plat_ms();
    unlock();
    if (invite_ui_pick()) {
        sfmp_log("invite: the game invites (%zu bytes): the friends picker is open", len);
    } else {
        lock();
        g_out_all = 1;
        unlock();
        sfmp_log("invite: the game invites its friends (%zu bytes); no picker on this runtime: every friend", len);
    }
    atomic_store(&g_wake, 1);
}

// This game, as an Identity Provider names it to friends: the mods up to 0.3.0 play under the product's own id.
static int this_game(const char *game) { return !strcmp(game, NPLN_PRODUCT_GAME) || !strcmp(game, NPLN_PRODUCT_ID); }
// A server with its own accounts says no game (""): its friends who play are in this one.
static int rank(const SeatApiFriend *f) {
    if (!strcmp(f->state, "playing")) return !f->game[0] || this_game(f->game) ? INVITE_FRIEND_PLAYING : INVITE_FRIEND_ELSEWHERE;
    return !strcmp(f->state, "online") ? INVITE_FRIEND_ONLINE : INVITE_FRIEND_OFFLINE;
}
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int name_cmp(const char *a, const char *b) {
    for (; *a && lower((unsigned char)*a) == lower((unsigned char)*b); a++, b++) {}
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}
static int friend_before(const InviteFriend *a, const InviteFriend *b) {
    return a->state != b->state ? a->state < b->state : name_cmp(a->name, b->name) < 0;
}

// The seat server's friends as the picker lists them: those in the game first, then online, then offline, each group
// by name. Who was already sent this invitation keeps that mark.
void invite_friends_set(const SeatApiFriends *f) {
    static InviteFriend next[SEATAPI_FRIENDS_MAX];
    static atomic_flag one = ATOMIC_FLAG_INIT;       // the invite thread, the friends service's, the tests
    while (atomic_flag_test_and_set_explicit(&one, memory_order_acquire)) {}
    int n = 0;
    for (int i = 0; i < f->nfriends && n < SEATAPI_FRIENDS_MAX; i++) {
        InviteFriend x = {.state = (uint8_t)rank(&f->friends[i])};
        if (!strcmp(f->friends[i].state, "playing")) snprintf(x.game, sizeof x.game, "%s", f->friends[i].game_name);
        snprintf(x.name, sizeof x.name, "%s", f->friends[i].name);
        int at = n++;
        for (; at > 0 && friend_before(&x, &next[at - 1]); at--) next[at] = next[at - 1];
        next[at] = x;
    }
    lock();
    for (int i = 0; i < n; i++)
        for (int j = 0; j < g_nfriends; j++)
            if (!strcmp(next[i].name, g_friends[j].name)) next[i].sent = g_friends[j].sent;
    memcpy(g_friends, next, sizeof next[0] * (size_t)n);
    g_nfriends = n;
    g_friends_status = INVITE_FRIENDS_READY;
    unlock();
    atomic_flag_clear_explicit(&one, memory_order_release);
}

void invite_friends_served(int on) { atomic_store(&g_served, on); }

// The friends drawer's Invite: an invitation of the game is held (INVITE FRIENDS, in a private match's lobby) and the
// thread that sends it runs.
int invite_held(void) {
    lock();
    int held = g_out_len != 0;
    unlock();
    return held && atomic_load(&g_running);
}

int invite_friends(InviteFriend *out, int cap, int *status) {
    lock();
    g_friends_wanted = plat_ms();
    int n = g_nfriends < cap ? g_nfriends : cap;
    memcpy(out, g_friends, sizeof out[0] * (size_t)n);
    if (g_friends_status == INVITE_FRIENDS_NONE) g_friends_status = INVITE_FRIENDS_LOADING;
    if (status) *status = g_friends_status;
    unlock();
    return n;
}

int invite_send_to(const char *name) {
    int found = 0;
    lock();
    for (int i = 0; i < g_nfriends && g_out_len; i++)
        if (!strcmp(g_friends[i].name, name)) {
            if (g_friends[i].sent == INVITE_NOT_SENT || g_friends[i].sent == INVITE_FAILED) g_friends[i].sent = INVITE_SENDING;
            found = 1;
        }
    unlock();
    if (found) atomic_store(&g_wake, 1);
    return found;
}

// The game an invitation is for. Several games share an Identity Provider's accounts: it is sent with the invitation and
// asked for in the GET, so that no other game takes it (both or neither: a server gives a GET without it only the
// invitations sent without it; an older server ignores both).
// The POST's body for what waits to be sent: {"to":[the chosen friends],"game":"<game>","data":"<hex>"}, or "to":[]
// (the server reads that as every friend) only when no picker chose. 0: nothing to send.
size_t invite_post_body(char *json, size_t cap, const char *game) {
    size_t o = 0;
    int n = 0;
    lock();
    int all = g_out_all;
    if (g_out_len && cap > 2 * g_out_len + 64 + strlen(game) + (size_t)g_nfriends * (INVITE_NAME_MAX + 3)) {
        o = (size_t)snprintf(json, cap, "{\"to\":[");
        for (int i = 0; i < g_nfriends && !all; i++)
            if (g_friends[i].sent == INVITE_SENDING) {
                g_friends[i].sent = INVITE_POSTING;
                o += (size_t)snprintf(json + o, cap - o, "%s\"%s\"", n++ ? "," : "", g_friends[i].name);
            }
        o += (size_t)snprintf(json + o, cap - o, "],\"game\":\"%s\",\"data\":\"", game);
        for (size_t i = 0; i < g_out_len; i++) o += (size_t)snprintf(json + o, cap - o, "%02x", g_out[i]);
        o += (size_t)snprintf(json + o, cap - o, "\"}");
    }
    unlock();
    return all || n ? o : 0;
}

// How the POST went (1 sent, 0 refused, -1 to be sent again): the friends it named are marked, and an invitation to
// everyone is done.
void invite_posted(int ok) {
    lock();
    if (ok >= 0) g_out_all = 0;
    for (int i = 0; i < g_nfriends; i++)
        if (g_friends[i].sent == INVITE_POSTING) g_friends[i].sent = ok < 0 ? INVITE_SENDING : ok ? INVITE_SENT : INVITE_FAILED;
    unlock();
}

// ---- receiving ----------------------------------------------------------------------------------------------------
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

int invite_incoming(char *from, size_t cap) {
    lock();
    int has = g_ask_n > 0;
    if (has && cap) snprintf(from, cap, "%s", g_ask[0].from);
    unlock();
    return has;
}

void invite_answer(int accept) {
    char from[INVITE_NAME_MAX + 1] = "";
    int had = 0;
    lock();
    if (g_ask_n > 0) {
        had = 1;
        snprintf(from, sizeof from, "%s", g_ask[0].from);
        if (accept && g_in_n < INVITE_QUEUE) {
            memcpy(g_in[g_in_n], g_ask[0].data, g_ask[0].len);
            g_in_len[g_in_n++] = g_ask[0].len;
        }
        memmove(&g_ask[0], &g_ask[1], sizeof g_ask[0] * (size_t)(g_ask_n - 1));
        g_ask_n--;
    }
    unlock();
    if (had) sfmp_log("invite: %s's invitation %s", from[0] ? from : "a friend", accept ? "accepted: the game gets it" : "not accepted");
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

// An invitation arrived: it waits for the player's answer (a newer one of the same friend takes the older one's
// place). Where nothing can ask the player, it goes to the game at once, as before the notification existed.
void invite_deliver(const char *from, const unsigned char *data, size_t len) {
    if (!len || len > INVITE_DATA_MAX) return;
    lock();
    int at = g_ask_n;
    for (int i = 0; i < g_ask_n; i++)
        if (from[0] && !strcmp(g_ask[i].from, from)) at = i;
    if (at < INVITE_QUEUE) {
        snprintf(g_ask[at].from, sizeof g_ask[at].from, "%s", from);
        memcpy(g_ask[at].data, data, len);
        g_ask[at].len = len;
        if (at == g_ask_n) g_ask_n++;
    }
    unlock();
    sfmp_log("invite: %s invites you (%zu bytes)", from[0] ? from : "a friend", len);
    if (!invite_ui_can_ask()) invite_answer(1);
}

// ---- the thread ---------------------------------------------------------------------------------------------------
static void sleep_unless_stopped(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !atomic_load(&g_stop) && !atomic_load(&g_wake); t += 100) {
        plat_sleep_ms(100);
        invite_ui_tick(plat_ms());
    }
}

static int friends_wanted(void) {
    lock();
    uint64_t at = g_friends_wanted;
    unlock();
    return at && plat_ms() - at < FRIENDS_WANTED_MS;
}

static void invite_thread(void *arg) {
    (void)arg;
    static SeatApiFriends friends;
    char server[256], accounts[300], name[SEATAPI_NAME_MAX + 1], pin[SEATAPI_PIN_LEN + 1], token[160] = "";
    while (!atomic_load(&g_stop) &&
           !seat_credentials(server, sizeof server, accounts, sizeof accounts, name, sizeof name, pin, sizeof pin)) {
        atomic_store(&g_wake, 0);
        sleep_unless_stopped(1000);
    }
    while (!atomic_load(&g_stop)) {
        atomic_store(&g_wake, 0);
        if (!token[0]) {
            SeatApiPresence p;
            SeatApiResult r = seatapi_sign_in(accounts, name, pin, &p);
            if (r.status != 200 && r.status != 201) {
                sfmp_log("invite: sign-in to the seat server failed (%d %s); again in 30 s", r.status, r.code);
                lock();
                if (g_friends_status == INVITE_FRIENDS_LOADING) g_friends_status = INVITE_FRIENDS_FAILED;
                unlock();
                sleep_unless_stopped(30000);
                continue;
            }
            snprintf(token, sizeof token, "%s", p.token);
            // What the player plays, for their friends (an Identity Provider shows the newest live presence's)
            if (seatapi_is_identity(accounts)) seatapi_activity(accounts, token, NPLN_PRODUCT_GAME, server, 1);
        }
        if (friends_wanted() && !atomic_load(&g_served)) {   // the picker is open and nobody keeps the list: who is in the game now
            SeatApiResult r = seatapi_friends(accounts, token, &friends);
            if (r.status == 200) {
                invite_friends_set(&friends);
            } else {
                sfmp_log("invite: the friends list was not read (%d %s)", r.status, r.code);
                lock();
                if (g_friends_status != INVITE_FRIENDS_READY) g_friends_status = INVITE_FRIENDS_FAILED;
                unlock();
                if (r.status == 401) { token[0] = 0; continue; }
            }
        }
        // a server with its own accounts keeps the id that the mods up to 0.3.0 send: they and this one invite each other there
        const char *game = seatapi_is_identity(accounts) ? NPLN_PRODUCT_GAME : NPLN_PRODUCT_ID;
        char url[600], body[4096];
        static char json[2 * INVITE_DATA_MAX + 64 + SEATAPI_GAME_MAX + SEATAPI_FRIENDS_MAX * (INVITE_NAME_MAX + 3) + 1];
        seatapi_url(accounts, "/seat/v1/invites", url, sizeof url);   // an Identity Provider's: /identity/v1/invites
        if (invite_post_body(json, sizeof json, game)) {
            PlatHttpResult h = plat_http("POST", url, token, json, body, sizeof body, 10000);
            if (h.status == 200) sfmp_log("invite: sent (%.200s)", body);
            else sfmp_log("invite: sending failed (HTTP %d)", h.status);
            invite_posted(h.status == 401 ? -1 : h.status == 200);
            if (h.status == 401) { token[0] = 0; continue; }   // what waits is sent with the next token
        }
        body[0] = 0;
        char path[64];
        snprintf(path, sizeof path, "/seat/v1/invites?game=%s", game);
        seatapi_url(accounts, path, url, sizeof url);
        PlatHttpResult h = plat_http("GET", url, token, NULL, body, sizeof body, 10000);
        if (h.status == 200) invite_parse(body, invite_deliver);
        else if (h.status == 401) { token[0] = 0; continue; }
        sleep_unless_stopped(INVITE_POLL_MS);
    }
    if (token[0]) {
        if (seatapi_is_identity(accounts)) seatapi_activity(accounts, token, NULL, NULL, 0);
        seatapi_presence_end(accounts, token);
    }
}

int invite_start(void) {
    atomic_store(&g_stop, 0);
    g_thread = plat_thread_new(invite_thread, NULL);
    atomic_store(&g_running, g_thread != NULL);
    return g_thread != NULL;
}

void invite_stop(void) {
    atomic_store(&g_stop, 1);
    if (g_thread) { plat_thread_join(g_thread); g_thread = NULL; }
    atomic_store(&g_running, 0);
}

// The tests': everything forgotten.
void invite_reset(void) {
    lock();
    g_out_len = 0;
    g_out_all = g_nfriends = g_ask_n = g_in_n = 0;
    g_friends_status = INVITE_FRIENDS_NONE;
    g_friends_wanted = 0;
    unlock();
    atomic_store(&g_served, 0);
}
