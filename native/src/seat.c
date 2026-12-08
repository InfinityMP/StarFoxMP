// The player's StarFoxMP account on a seat server, as MKWMP's: a gamertag (3-16 of [A-Za-z0-9_-]) proven by the
// 6-digit PIN the server gave for it, and friends between gamertags. The game signs in to the lobby with the seat's
// ticket (online.c presents it as the account's id token), so the lobby knows the player by name: its user id comes
// from the gamertag, and the game's friends list (SubscribeFriendUsers) is the gamertag's friends.
//
// Settings (the mod's settings of the instance; each also from the environment, for the dev loop):
//   seat       / SFMP_SEAT        the seat server ("http://host:7000"); none: no account, dev tokens as before
//   pin_name   / SFMP_PIN_NAME    the gamertag
//   pin        / SFMP_PIN         its PIN; empty with a gamertag: the gamertag is registered and its PIN kept here
//   consent18  / SFMP_CONSENT18   "1": the player accepted the server's privacy policy (friends need it)
//   friend_add / SFMP_FRIEND_ADD  gamertags to befriend, comma-separated: asks them, or accepts their request;
//                                 cleared once sent
// Until the mod has pages (the runtime's "ui" extension), these are how a player registers and adds friends.
//
// One thread of its own: register if asked, join the seat queue, poll until seated (the ticket and the lobby's
// address), then keep the seat by polling as the server asks; leave at exit. A seat server that does not answer is
// asked again, 5 s doubling to 120 s.
#include "sfmp.h"
#include "common/seatapi.h"
#include "common/plat.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_base[256], g_name[SEATAPI_NAME_MAX + 1], g_pin[SEATAPI_PIN_LEN + 1];
static atomic_int g_ready;      // 1 once g_cfg.ticket holds the seat's ticket
static atomic_int g_stop;
static PlatThread *g_thread;
static char g_session_id[80], g_session_key[160];
static atomic_int g_ended;      // the thread gave up (the server refused the gamertag or its PIN)
static atomic_int g_wake;       // seat_friend_add: friend_add is read again now
static PlatLock g_friend_lock = PLAT_LOCK_INIT;
static char g_friend_line[200]; // how the last friend request went, for the page (ui.c)

static void friend_line(const char *line) {
    plat_lock(&g_friend_lock);
    snprintf(g_friend_line, sizeof g_friend_line, "%s", line);
    plat_unlock(&g_friend_lock);
}

static int setting(const char *key, const char *env, char *out, size_t cap) {
    out[0] = 0;
    if (g_api->setting_get && g_api->setting_get(key, out, cap) && out[0]) return 1;
    const char *e = getenv(env);
    if (e && *e) { snprintf(out, cap, "%s", e); return 1; }
    return 0;
}
static void say(const char *text, int seconds) {
    sfmp_log("seat: %s", text);
    if (g_api->notice) g_api->notice(text, seconds);
}
static void sleep_unless_stopped(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !atomic_load(&g_stop) && !atomic_load(&g_wake); t += 100) plat_sleep_ms(100);
}

// A new gamertag: the server makes its PIN, kept in the settings (the player's proof of the name).
static int register_name(void) {
    char pin[SEATAPI_PIN_LEN + 1] = "";
    SeatApiResult r = seatapi_register(g_base, g_name, pin);
    if (r.status / 100 != 2 || !seatapi_pin_ok(pin)) {
        char line[320];
        snprintf(line, sizeof line, "StarFoxMP: the gamertag %s could not be registered (%d %s: %s)", g_name, r.status,
                 r.code, r.message);
        say(line, 10);
        return 0;
    }
    snprintf(g_pin, sizeof g_pin, "%s", pin);
    if (g_api->setting_set) g_api->setting_set("pin", pin);
    char line[160];
    snprintf(line, sizeof line, "StarFoxMP: %s is your gamertag. Your PIN is %s: keep it to sign in elsewhere.",
             g_name, pin);
    if (g_api->notice) g_api->notice(line, 15);
    sfmp_log("seat: %s registered (its PIN is in the settings)", g_name);
    return 1;
}

// friend_add: each name asked (or their request accepted), with the privacy consent the friends routes need
static void add_friends(void) {
    char list[512];
    if (!setting("friend_add", "SFMP_FRIEND_ADD", list, sizeof list)) return;
    char consent[8];
    setting("consent18", "SFMP_CONSENT18", consent, sizeof consent);
    SeatApiPresence p;
    memset(&p, 0, sizeof p);
    SeatApiResult r = seatapi_sign_in(g_base, g_name, g_pin, &p);
    if (r.status / 100 != 2) {
        sfmp_log("seat: friends: sign-in refused (%d %s)", r.status, r.code);
        friend_line("StarFoxMP: the seat server did not take the sign-in for friends; it is asked again in a minute");
        return;
    }
    if (p.privacy_known && !p.privacy_accepted) {
        if (strcmp(consent, "1")) {
            static const char need[] = "StarFoxMP: friends need the server's privacy policy accepted (consent18 = 1 in the mod's settings)";
            say(need, 10);
            friend_line(need);
            seatapi_presence_end(g_base, p.token);
            return;
        }
        r = seatapi_privacy_put(g_base, p.token, 1, p.privacy_version);
        sfmp_log("seat: privacy policy %s accepted: %d", p.privacy_version, r.status);
    }
    int all_sent = 1;
    for (char *tok = list, *next; tok && *tok; tok = next) {
        next = tok + strcspn(tok, ", ");
        if (*next) *next++ = 0;
        else next = NULL;
        if (!*tok) continue;
        if (!seatapi_name_ok(tok)) { sfmp_log("seat: friends: \"%s\" is no gamertag", tok); friend_line("StarFoxMP: that is no gamertag"); continue; }
        r = seatapi_friend_request(g_base, p.token, tok);
        char line[200];
        if (r.status / 100 == 2) snprintf(line, sizeof line, "StarFoxMP: friend request to %s sent (or theirs accepted)", tok);
        else { snprintf(line, sizeof line, "StarFoxMP: friend request to %s: %s", tok, r.message[0] ? r.message : r.code); all_sent = 0; }
        say(line, 6);
        friend_line(line);
    }
    if (all_sent && g_api->setting_set) g_api->setting_set("friend_add", "");
    seatapi_presence_end(g_base, p.token);
}

// "host:port" of the ticket's lobby (or "host"): the online mode's lookups go there
static void use_lobby(const char *lobby) {
    char host[128];
    snprintf(host, sizeof host, "%s", lobby);
    unsigned port = 0;
    char *colon = strrchr(host, ':');
    if (colon && !strchr(colon + 1, ']')) { port = (unsigned)atoi(colon + 1); *colon = 0; }
    if (host[0] && online_set_lobby(host, (uint16_t)port)) sfmp_log("seat: the lobby is %s:%u", host, port);
}

static void seated(const SeatApiView *v) {
    if (atomic_load(&g_ready)) return;
    snprintf(g_cfg.ticket, sizeof g_cfg.ticket, "%s", v->ticket);
    if (v->ticket_lobby[0]) use_lobby(v->ticket_lobby);
    atomic_store(&g_ready, 1);
    sfmp_log("seat: seated as %s (ticket %u bytes)", g_name, (unsigned)strlen(v->ticket));
}

static void seat_thread(void *arg) {
    (void)arg;
    if (!g_pin[0] && !register_name()) { atomic_store(&g_ended, 1); return; }
    add_friends();
    uint32_t backoff = 5000;
    uint64_t friends_at = plat_ms() + 60000;
    while (!atomic_load(&g_stop)) {
        if (atomic_exchange(&g_wake, 0) || plat_ms() >= friends_at) {   // friend_add not all sent (a gamertag not there yet): asked again each minute
            add_friends();
            friends_at = plat_ms() + 60000;
        }
        SeatApiView v;
        memset(&v, 0, sizeof v);
        SeatApiResult r = g_session_id[0] ? seatapi_poll(g_base, g_session_id, g_session_key, &v)
                                          : seatapi_join(g_base, g_name, g_pin, &v);
        if (r.status / 100 != 2) {
            if (r.status == 401 || r.status == 403) {   // a wrong PIN or a ban: asking again changes nothing
                char line[300];
                snprintf(line, sizeof line, "StarFoxMP: the seat server refused %s (%s)", g_name,
                         r.message[0] ? r.message : r.code);
                say(line, 10);
                atomic_store(&g_ended, 1);
                return;
            }
            if (r.status == 404 || r.status == 410) g_session_id[0] = 0;   // the session lapsed: join again
            sfmp_log("seat: %s failed (%d %s), again in %u s", g_session_id[0] ? "poll" : "join", r.status, r.code,
                     (unsigned)(backoff / 1000));
            sleep_unless_stopped(r.retry_after > 0 ? (uint32_t)r.retry_after * 1000 : backoff);
            backoff = backoff * 2 > 120000 ? 120000 : backoff * 2;
            continue;
        }
        backoff = 5000;
        if (v.session_id[0]) snprintf(g_session_id, sizeof g_session_id, "%s", v.session_id);
        if (v.session_key[0]) snprintf(g_session_key, sizeof g_session_key, "%s", v.session_key);
        if (!strcmp(v.state, "seated") && v.ticket[0]) seated(&v);
        else if (!atomic_load(&g_ready)) sfmp_log("seat: queued (%d of %d seats)", v.position, v.seats_total);
        sleep_unless_stopped(v.next_poll_ms > 0 ? (uint32_t)v.next_poll_ms : 10000);
    }
    if (g_session_id[0]) seatapi_leave(g_base, g_session_id, g_session_key);
}

int seat_start(void) {
    char seat[256];
    if (!setting("seat", "SFMP_SEAT", seat, sizeof seat)) return 0;
    if (!seatapi_base(seat, g_base, sizeof g_base)) { sfmp_log("seat: \"%s\" is no seat server", seat); return 0; }
    setting("pin_name", "SFMP_PIN_NAME", g_name, sizeof g_name);
    setting("pin", "SFMP_PIN", g_pin, sizeof g_pin);
    if (!seatapi_name_ok(g_name)) {
        say("StarFoxMP: choose a gamertag (pin_name in the mod's settings: 3-16 letters, digits, _ or -)", 10);
        return 0;
    }
    if (g_pin[0] && !seatapi_pin_ok(g_pin)) { say("StarFoxMP: the PIN in the mod's settings is not 6 digits", 10); return 0; }
    atomic_store(&g_stop, 0);
    atomic_store(&g_ended, 0);
    g_thread = plat_thread_new(seat_thread, NULL);
    sfmp_log("seat: %s on %s%s", g_name, g_base, g_pin[0] ? "" : " (registering)");
    return g_thread != NULL;
}

// The gamertag the account is known by (1), or none (0: no seat server, or no valid pin_name). Read from the settings
// until the seat is started, so the answer is the same before and after seat_start.
int seat_gamertag(char *out, size_t cap) {
    char seat[256], base[256], name[SEATAPI_NAME_MAX + 1];
    if (cap) out[0] = 0;
    if (g_thread) { snprintf(out, cap, "%s", g_name); return 1; }
    if (!setting("seat", "SFMP_SEAT", seat, sizeof seat) || !seatapi_base(seat, base, sizeof base)) return 0;
    setting("pin_name", "SFMP_PIN_NAME", name, sizeof name);
    if (!seatapi_name_ok(name)) return 0;
    snprintf(out, cap, "%s", name);
    return 1;
}

// The game's sign-in asks for the account's token: with a seat server, it waits (up to ms) for the seat's ticket.
int seat_credentials(char *base, size_t bcap, char *name, size_t ncap, char *pin, size_t pcap) {
    if (!atomic_load(&g_ready) || !g_name[0] || !g_pin[0]) return 0;
    snprintf(base, bcap, "%s", g_base);
    snprintf(name, ncap, "%s", g_name);
    snprintf(pin, pcap, "%s", g_pin);
    return 1;
}

int seat_ticket_wait(int ms) {
    if (!g_thread) return 0;
    uint64_t w = prof_wait_begin();   // the game's sign-in thread stands still here (prof.c: the hitch report says so)
    for (int t = 0; t < ms && !atomic_load(&g_ready); t += 50) plat_sleep_ms(50);
    prof_wait_end(w);
    return atomic_load(&g_ready);
}

void seat_stop(void) {
    if (!g_thread) return;
    atomic_store(&g_stop, 1);
    plat_thread_join(g_thread);
    g_thread = NULL;
}

// What the page shows (ui.c): SEAT_NONE no account started, SEAT_WAITING signing in or queued, SEAT_SEATED the ticket
// is held, SEAT_REFUSED the server refused the gamertag or its PIN. base and name: the seat server and the gamertag.
int seat_status(char *base, size_t bcap, char *name, size_t ncap) {
    if (bcap) base[0] = 0;
    if (ncap) name[0] = 0;
    if (!g_thread) return SEAT_NONE;
    snprintf(base, bcap, "%s", g_base);
    snprintf(name, ncap, "%s", g_name);
    return atomic_load(&g_ended) ? SEAT_REFUSED : atomic_load(&g_ready) ? SEAT_SEATED : SEAT_WAITING;
}

// A gamertag to befriend, from the page: added to friend_add, which the seat's thread sends at once (the same request
// accepts theirs). 1 queued; 0 without a running account or when name is no gamertag.
int seat_friend_add(const char *name) {
    if (!g_thread || atomic_load(&g_ended) || !seatapi_name_ok(name) || !g_api->setting_set) return 0;
    char list[512] = "", next[512];
    if (g_api->setting_get) g_api->setting_get("friend_add", list, sizeof list);
    size_t n = strlen(name);
    for (const char *p = list; (p = strstr(p, name)) != NULL; p += n)   // there already: only asked again
        if ((p == list || p[-1] == ',') && (p[n] == 0 || p[n] == ',')) { atomic_store(&g_wake, 1); return 1; }
    if ((size_t)snprintf(next, sizeof next, "%s%s%s", list, list[0] ? "," : "", name) >= sizeof next) return 0;
    g_api->setting_set("friend_add", next);
    friend_line("");
    atomic_store(&g_wake, 1);
    return 1;
}

// How the last friend request went ("" while none has an answer); 1 when there is a line.
int seat_friend_result(char *out, size_t cap) {
    plat_lock(&g_friend_lock);
    snprintf(out, cap, "%s", g_friend_line);
    plat_unlock(&g_friend_lock);
    return out[0] != 0;
}