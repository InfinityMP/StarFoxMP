// The player's SpaceAnimalsMP account on a seat server, as MKWMP's: a gamertag (3-16 of [A-Za-z0-9_-]) proven by the
// 6-digit PIN the server gave for it, and friends between gamertags. The game signs in to the lobby with the seat's
// ticket (online.c presents it as the account's id token), so the lobby knows the player by name: its user id comes
// from the gamertag, and the game's friends list (SubscribeFriendUsers) is the gamertag's friends.
//
// Settings (the mod's settings of the instance; each also from the environment, for the dev loop):
//   seat       / SFMP_SEAT        the seat server ("http://host:7000"); none: no account, dev tokens as before
//   pin_name   / SFMP_PIN_NAME    the gamertag
//   pin        / SFMP_PIN         its PIN; empty with a gamertag: the gamertag is registered and its PIN kept here
//   consent18  / SFMP_CONSENT18   "1": the player accepted the server's privacy policy (friends need it). The server's
//                                 word counts: only the pages accept a policy for the player (or the environment's "1",
//                                 for the dev loop), and a new policy is asked about again
//   friend_add / SFMP_FRIEND_ADD  gamertags to befriend, comma-separated: asks them, or accepts their request;
//                                 cleared once sent
// The mod's pages (ui_online.c: Servers and Profile) write the first four through the mod core's account
// (online/account.h, whose server setting is `seat`); on a runtime without pages they are written by hand.
//
// One thread of its own: register if asked, join the seat queue, poll until seated (the ticket and the lobby's
// address), then keep the seat by polling as the server asks; leave at exit. A seat server that does not answer is
// asked again, 5 s doubling to 120 s.
//
// The account may change until the game signs in (seat_ticket_wait) or looks its lobby up: seat_apply then starts the
// seat again with what the settings hold. After that the run keeps the account it signed in with, and a change is the
// next start's.
#include "sfmp.h"
#include "seatapi.h"
#include "plat.h"
#include "online/account.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_base[256], g_name[SEATAPI_NAME_MAX + 1], g_pin[SEATAPI_PIN_LEN + 1];
// The accounts address (seatapi_accounts_base): the server's Identity Provider, tagged, or the server itself. The
// account, its friends and its consent are there; the seat is at g_base.
static char g_accounts[300];
static PlatLock g_id_lock = PLAT_LOCK_INIT;   // the four above, for the threads that are not the seat's
static atomic_int g_ready;      // 1 once g_cfg.ticket holds the seat's ticket
static atomic_int g_stop;
static PlatThread *g_thread;    // under g_life
static PlatLock g_life = PLAT_LOCK_INIT;      // a start, a stop, seat_apply, and the game saying it signs in now
static atomic_int g_active;     // the seat's thread was started and not stopped
static atomic_int g_taken;      // the game asked for its token (seat_ticket_wait): the account is this run's
static atomic_int g_invites;    // invite.c's thread was started
static char g_session_id[80], g_session_key[160];
static atomic_int g_ended;      // the server refused the gamertag or its PIN (the thread gave up), or wants the consent
static atomic_int g_consent;    // the pages stored the consent on the server (seat_consent_given)


static int setting(const char *key, const char *env, char *out, size_t cap) {
    out[0] = 0;
    if (g_api->setting_get && g_api->setting_get(key, out, cap) && out[0]) return 1;
    const char *e = getenv(env);
    if (e && *e) { snprintf(out, cap, "%s", e); return 1; }
    return 0;
}
static void sleep_unless_stopped(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !atomic_load(&g_stop); t += 100) plat_sleep_ms(100);
}

// A new gamertag: the server makes its PIN, kept in the settings (the player's proof of the name).
static int register_name(void) {
    char pin[SEATAPI_PIN_LEN + 1] = "";
    SeatApiResult r = seatapi_register(g_accounts, g_name, pin);
    if (r.status / 100 != 2 || !seatapi_pin_ok(pin)) {
        char detail[280];
        snprintf(detail, sizeof detail, "%d %s: %s", r.status, r.code, r.message);
        sfmp_notice(10, K("sfmp.seat.register_failed", "SpaceAnimalsMP: the gamertag {name} could not be registered ({detail})"), "name",
                    g_name, "detail", detail, NULL);
        return 0;
    }
    plat_lock(&g_id_lock);
    snprintf(g_pin, sizeof g_pin, "%s", pin);
    plat_unlock(&g_id_lock);
    if (g_api->setting_set) g_api->setting_set("pin", pin);
    char line[400];   // the PIN: on the screen only, never in a log
    sfmp_trf(NULL, line, sizeof line,
             K("sfmp.seat.registered", "SpaceAnimalsMP: {name} is your gamertag. Your PIN is {pin}: keep it to sign in elsewhere."), "name",
             g_name, "pin", pin, NULL);
    if (g_api->notice) g_api->notice(line, 15);
    sfmp_log("seat: %s registered (its PIN is in the settings)", g_name);
    return 1;
}

// friend_add: each name asked (or their request accepted); the friends routes need the privacy consent
static void add_friends(void) {
    char list[512];
    if (!setting("friend_add", "SFMP_FRIEND_ADD", list, sizeof list)) return;
    SeatApiPresence p;
    memset(&p, 0, sizeof p);
    SeatApiResult r = seatapi_sign_in(g_accounts, g_name, g_pin, &p);
    if (r.status / 100 != 2) {
        sfmp_log("seat: friends: sign-in refused (%d %s); asked again in a minute", r.status, r.code);
        return;
    }
    if (p.privacy_known && !p.privacy_accepted) {
        const char *dev = getenv("SFMP_CONSENT18");
        if (!dev || strcmp(dev, "1")) {   // never the one saved here: it may be for an older policy
            static const SfmpText need = {K("sfmp.friends.need_consent", "Friends need the server's privacy policy accepted.")};
            sfmp_notice(10, need.key, need.en, NULL);
            seatapi_presence_end(g_accounts, p.token);
            account_consent_sync(1);
            return;
        }
        r = seatapi_privacy_put(g_accounts, p.token, 1, p.privacy_version);
        sfmp_log("seat: privacy policy %s accepted: %d", p.privacy_version, r.status);
    }
    int all_sent = 1;
    for (char *tok = list, *next; tok && *tok; tok = next) {
        next = tok + strcspn(tok, ", ");
        if (*next) *next++ = 0;
        else next = NULL;
        if (!*tok) continue;
        if (!seatapi_name_ok(tok)) { sfmp_log("seat: friends: \"%s\" is no gamertag", tok); continue; }
        r = seatapi_friend_request(g_accounts, p.token, tok);
        if (r.status / 100 == 2) {
            static const SfmpText sent = {K("sfmp.seat.friend_sent", "SpaceAnimalsMP: friend request to {name} sent (or theirs accepted)")};
            sfmp_notice(6, sent.key, sent.en, "name", tok, NULL);
        } else {
            static const SfmpText failed = {K("sfmp.seat.friend_failed", "SpaceAnimalsMP: friend request to {name}: {detail}")};
            const char *detail = r.message[0] ? r.message : r.code;
            sfmp_notice(6, failed.key, failed.en, "name", tok, "detail", detail, NULL);
            all_sent = 0;
        }
    }
    if (all_sent && g_api->setting_set) g_api->setting_set("friend_add", "");
    seatapi_presence_end(g_accounts, p.token);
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

// The certificate the game must trust at this server's lobby, from the server's status. 0: no answer, asked again.
static int take_lobby_ca(void) {
    SeatApiStatus st;
    memset(&st, 0, sizeof st);
    SeatApiResult r = seatapi_status(g_base, &st);
    if (r.status == 200 && !online_set_ca(st.lobby_ca)) sfmp_log("seat: %s gives no lobby CA", g_base);
    free(st.lobby_ca);
    if (r.status != 200) sfmp_log("seat: the server's status was not read (%d %s): asked again", r.status, r.code);
    return r.status == 200;
}

// 1 once the game can sign in with the seat
static int seated(const SeatApiView *v) {
    if (atomic_load(&g_ready)) return 1;
    if (!take_lobby_ca()) return 0;
    snprintf(g_cfg.ticket, sizeof g_cfg.ticket, "%s", v->ticket);
    if (v->ticket_lobby[0]) use_lobby(v->ticket_lobby);
    atomic_store(&g_ready, 1);
    sfmp_log("seat: seated as %s (ticket %u bytes)", g_name, (unsigned)strlen(v->ticket));
    return 1;
}

static void seat_thread(void *arg) {
    (void)arg;
    if (!g_pin[0] && !register_name()) { atomic_store(&g_ended, 1); return; }
    add_friends();
    uint32_t backoff = 5000;
    uint64_t friends_at = plat_ms() + 60000, identity_at = 0;
    while (!atomic_load(&g_stop)) {
        if (plat_ms() >= friends_at) {   // friend_add not all sent (a gamertag not there yet): asked again each minute
            add_friends();
            friends_at = plat_ms() + 60000;
        }
        // Seated on a server of an Identity Provider: a fresh token every 5 min, with which the server reads the
        // player's friends again for the lobby.
        if (g_session_id[0] && seatapi_is_identity(g_accounts) && plat_ms() >= identity_at) {
            char tok[SEATAPI_TOKEN_MAX + 1];
            SeatApiResult t = seatapi_identity_token_for(g_accounts, g_name, g_pin, g_base, tok, sizeof tok);
            if (t.status == 200) t = seatapi_session_identity(g_base, g_session_id, g_session_key, tok);
            memset(tok, 0, sizeof tok);
            if (t.status / 100 != 2) sfmp_log("seat: the identity token was not renewed (%d %s)", t.status, t.code);
            identity_at = plat_ms() + (t.status / 100 == 2 ? 300000 : 60000);
        }
        SeatApiView v;
        memset(&v, 0, sizeof v);
        int joining = !g_session_id[0];
        atomic_store(&g_consent, 0);   // before the server is asked: a consent given meanwhile is not missed
        SeatApiResult r = joining ? seatapi_join_account(g_base, g_accounts, g_name, g_pin, &v)
                                  : seatapi_poll(g_base, g_session_id, g_session_key, &v);
        int unaccepted = r.status == 403 && !strcmp(r.code, "PRIVACY_REQUIRED");
        if (!unaccepted) atomic_store(&g_ended, 0);
        if (r.status / 100 != 2) {
            // At an Identity Provider's server a token the server did not take (401 TOKEN_INVALID: its keys not read
            // yet, a clock apart) is no wrong PIN: asked again like a server that is not there.
            int token_refused = joining && r.status == 401 && !strcmp(r.code, "TOKEN_INVALID");
            if (unaccepted) {   // the pages ask for the consent, then the seat is asked for again
                static const SfmpText need = {K("sfmp.profile.e_privacy_required", "This server asks you to accept its privacy policy first.")};
                if (!atomic_exchange(&g_ended, 1)) {   // said once, not at each refusal
                    sfmp_log("seat: the server wants its privacy policy accepted first");
                    sfmp_notice(10, need.key, need.en, NULL);
                }
                uint64_t again = plat_ms() + 60000;   // the consent may also be given on another device
                for (int asked = 0; !atomic_load(&g_stop) && !atomic_load(&g_consent) && plat_ms() < again; plat_sleep_ms(100))
                    if (!asked) asked = account_consent_sync(1);   // not queued while the core has not started
                if (atomic_load(&g_consent)) atomic_store(&g_ended, 0);   // the seat is near: ONLINE BATTLE waits for it
                continue;
            }
            if (!token_refused && (r.status == 401 || r.status == 403)) {   // a wrong PIN or a ban: asking again changes nothing
                sfmp_notice(10, K("sfmp.seat.refused", "SpaceAnimalsMP: the seat server refused {name} ({detail})"), "name", g_name, "detail",
                            r.message[0] ? r.message : r.code, NULL);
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
        if (joining) identity_at = plat_ms() + 300000;   // the join brought a fresh token
        if (v.session_id[0]) snprintf(g_session_id, sizeof g_session_id, "%s", v.session_id);
        if (v.session_key[0]) snprintf(g_session_key, sizeof g_session_key, "%s", v.session_key);
        if (!strcmp(v.state, "seated") && v.ticket[0]) {
            if (!seated(&v)) { sleep_unless_stopped(2000); continue; }
        } else if (!atomic_load(&g_ready)) sfmp_log("seat: queued (%d of %d seats)", v.position, v.seats_total);
        sleep_unless_stopped(v.next_poll_ms > 0 ? (uint32_t)v.next_poll_ms : 10000);
    }
    if (g_session_id[0]) seatapi_leave(g_base, g_session_id, g_session_key);
}

// g_life held and no thread running. quiet: a change from the pages, which say themselves what is missing.
static int start_locked(int quiet) {
    char seat[256], base[256], name[SEATAPI_NAME_MAX + 1], pin[SEATAPI_PIN_LEN + 1];
    if (!setting("seat", "SFMP_SEAT", seat, sizeof seat)) return 0;
    if (!seatapi_base(seat, base, sizeof base)) { sfmp_log("seat: \"%s\" is no seat server", seat); return 0; }
    setting("pin_name", "SFMP_PIN_NAME", name, sizeof name);
    setting("pin", "SFMP_PIN", pin, sizeof pin);
    if (!seatapi_name_ok(name)) {
        if (!quiet)
            sfmp_notice(10, K("sfmp.seat.choose_tag", "SpaceAnimalsMP: choose a gamertag (ONLINE in the menu, F1: 3-16 letters, digits, _ or -)"),
                        NULL);
        return 0;
    }
    if (pin[0] && !seatapi_pin_ok(pin)) {
        if (!quiet) sfmp_notice(10, K("sfmp.seat.pin_bad", "SpaceAnimalsMP: the PIN in the mod's settings is not 6 digits"), NULL);
        return 0;
    }
    char identity[256], accounts[300];
    setting("identity", "SFMP_IDENTITY", identity, sizeof identity);   // the server's Identity Provider, if it names one
    if (!seatapi_accounts_base(base, identity, accounts, sizeof accounts)) snprintf(accounts, sizeof accounts, "%s", base);
    plat_lock(&g_id_lock);
    snprintf(g_base, sizeof g_base, "%s", base);
    snprintf(g_accounts, sizeof g_accounts, "%s", accounts);
    snprintf(g_name, sizeof g_name, "%s", name);
    snprintf(g_pin, sizeof g_pin, "%s", pin);
    plat_unlock(&g_id_lock);
    memset(pin, 0, sizeof pin);
    g_session_id[0] = g_session_key[0] = 0;
    atomic_store(&g_stop, 0);
    atomic_store(&g_ended, 0);
    atomic_store(&g_ready, 0);
    g_thread = plat_thread_new(seat_thread, NULL);
    atomic_store(&g_active, g_thread != NULL);
    sfmp_log("seat: %s on %s%s", g_name, g_base, g_pin[0] ? "" : " (registering)");
    return g_thread != NULL;
}

static void stop_locked(void) {
    if (!g_thread) return;
    atomic_store(&g_stop, 1);
    plat_thread_join(g_thread);
    g_thread = NULL;
    atomic_store(&g_active, 0);
}

// The player accepted the policy and the server has it: a seat refused for want of it is asked for again.
void seat_consent_given(void) { atomic_store(&g_consent, 1); }

int seat_start(void) {
    plat_lock(&g_life);
    stop_locked();
    atomic_store(&g_taken, 0);
    int on = start_locked(0);
    if (on) atomic_store(&g_invites, 1);   // plugin.c starts invite.c after a seat that started
    plat_unlock(&g_life);
    return on;
}

// The account in the settings changed (the pages; called on the online core's worker, never the UI thread: it waits
// for the seat's thread). While the game has not signed in and has not looked its lobby up, the seat starts again with
// the new account, or stops when there is none: 1, this run plays as the settings say. 0: the run keeps what it
// started with (or online play is off) and the change is the next start's.
int seat_apply(void) {
    if (g_cfg.mode != SFMP_ONLINE) return 0;
    plat_lock(&g_life);
    int open = !atomic_load(&g_taken) && !online_lobby_fixed(), on = 0;
    if (open) {
        int ours = atomic_load(&g_ready);
        stop_locked();
        if (ours) g_cfg.ticket[0] = 0;   // the seat that was left gave it
        atomic_store(&g_ready, 0);
        on = start_locked(1);
        sfmp_log("seat: the account changed: %s", on ? "the seat starts again with it" : "no account now");
    }
    plat_unlock(&g_life);
    if (on && !atomic_exchange(&g_invites, 1)) invite_start();
    return open;
}

// The gamertag the account is known by (1), or none (0: no seat server, or no valid pin_name). Read from the settings
// until the seat is started, so the answer is the same before and after seat_start.
int seat_gamertag(char *out, size_t cap) {
    char seat[256], base[256], name[SEATAPI_NAME_MAX + 1];
    if (cap) out[0] = 0;
    if (atomic_load(&g_active)) {
        plat_lock_shared(&g_id_lock);
        snprintf(out, cap, "%s", g_name);
        plat_unlock_shared(&g_id_lock);
        return 1;
    }
    if (!setting("seat", "SFMP_SEAT", seat, sizeof seat) || !seatapi_base(seat, base, sizeof base)) return 0;
    setting("pin_name", "SFMP_PIN_NAME", name, sizeof name);
    if (!seatapi_name_ok(name)) return 0;
    snprintf(out, cap, "%s", name);
    return 1;
}

// The game's sign-in asks for the account's token: with a seat server, it waits (up to ms) for the seat's ticket.
// server: the seat server; accounts: where the account's calls go (the Identity Provider's address, or the server).
int seat_credentials(char *server, size_t scap, char *accounts, size_t acap, char *name, size_t ncap, char *pin,
                     size_t pcap) {
    if (!atomic_load(&g_ready)) return 0;
    plat_lock_shared(&g_id_lock);
    int has = g_name[0] && g_pin[0];
    if (has) {
        snprintf(server, scap, "%s", g_base);
        snprintf(accounts, acap, "%s", g_accounts);
        snprintf(name, ncap, "%s", g_name);
        snprintf(pin, pcap, "%s", g_pin);
    }
    plat_unlock_shared(&g_id_lock);
    return has;
}

int seat_ticket_wait(int ms) {
    plat_lock(&g_life);   // after a seat_apply that runs now, and before any later one
    atomic_store(&g_taken, 1);
    plat_unlock(&g_life);
    if (!atomic_load(&g_active)) return 0;
    uint64_t w = prof_wait_begin();   // the game's sign-in thread stands still here (prof.c: the hitch report says so)
    for (int t = 0; t < ms && !atomic_load(&g_ready); t += 50) plat_sleep_ms(50);
    prof_wait_end(w);
    return atomic_load(&g_ready);
}

void seat_stop(void) {
    plat_lock(&g_life);
    stop_locked();
    plat_unlock(&g_life);
}

// What the pages show (ui_online.c): SEAT_NONE no account started, SEAT_WAITING signing in or queued, SEAT_SEATED the ticket
// is held, SEAT_REFUSED the server refused the gamertag or its PIN, or wants its policy accepted. base and name: the
// seat server and the gamertag.
int seat_status(char *base, size_t bcap, char *name, size_t ncap) {
    if (bcap) base[0] = 0;
    if (ncap) name[0] = 0;
    if (!atomic_load(&g_active)) return SEAT_NONE;
    plat_lock_shared(&g_id_lock);
    if (bcap) snprintf(base, bcap, "%s", g_base);
    if (ncap) snprintf(name, ncap, "%s", g_name);
    plat_unlock_shared(&g_id_lock);
    return atomic_load(&g_ended) ? SEAT_REFUSED : atomic_load(&g_ready) ? SEAT_SEATED : SEAT_WAITING;
}
