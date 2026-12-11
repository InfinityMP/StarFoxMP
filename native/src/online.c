// Online mode: the game's own NPLN client, sent to a SpaceAnimalsMP lobby instead of the console maker's servers.
//
// The game runs the same NPLN stack as MKW (gRPC over TLS with its own OpenSSL, libjuice ICE for P2P),
// so this is the recipe of MKWMP's npln.c. The sockets themselves are netsock.c's (the runtime has
// no network); this file
//   - answers the network service account: available, an id derived from the player's name, and the lobby ticket as
//     the id token (the NPLN sign-in's credential, which the lobby verifies as MKWMP's does),
//   - answers the network clock task and the environment ("lp1"),
//   - hands the game's OpenSSL the lobby's CA as the only trusted root (nn::ssl::BuiltInManager),
//   - says where the NPLN names go: the lobby (netsock.c resolves; hostmap.c refuses the console maker's and the
//     studio's other names),
//   - keeps the error applet (which the runtime lacks) from being shown, and logs what it would have said.
#include "sfmp.h"
#include "plat.h"
#include "ui_online.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the lobby's CA ------------------------------------------------------------------------------------------------
// The server's own, from its status (seat.c, before the seat counts as taken: the game reads it after that). Until then, or
// when the server has none, the file's (SFMP_CA; a development server's).
static PlatLock g_ca_lock = PLAT_LOCK_INIT;
static unsigned char *g_ca;
static size_t g_ca_len;

static void use_ca(unsigned char *der, size_t len) {
    plat_lock(&g_ca_lock);
    free(g_ca);
    g_ca = der, g_ca_len = len;
    plat_unlock(&g_ca_lock);
}
// PEM (the first certificate) -> DER, malloc'd; NULL when there is none.
static unsigned char *pem_der(const char *pem, size_t *len) {
    const char *begin = strstr(pem, "-----BEGIN CERTIFICATE-----");
    const char *end = begin ? strstr(begin += 27, "-----END CERTIFICATE-----") : NULL;
    unsigned char *der = end && end > begin ? malloc((size_t)(end - begin)) : NULL;
    if (!der) return NULL;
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
        if (bits >= 8) { bits -= 8; der[out++] = (unsigned char)(acc >> bits); }
    }
    if (!out) { free(der); return NULL; }
    *len = out;
    return der;
}
int online_set_ca(const char *pem) {
    size_t len = 0;
    unsigned char *der = pem ? pem_der(pem, &len) : NULL;
    if (!der) return 0;
    use_ca(der, len);
    sfmp_log("online: the server's lobby CA is the one trusted (%u bytes)", (unsigned)len);
    return 1;
}

// PEM -> DER (the first certificate), or the file as it is when it is already DER.
static int load_ca(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    static unsigned char buf[16385];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    size_t len = n;
    unsigned char *der;
    if (strstr((const char *)buf, "-----BEGIN CERTIFICATE-----")) der = pem_der((const char *)buf, &len);
    else if ((der = malloc(n ? n : 1)) != NULL) memcpy(der, buf, n);   // DER
    if (!der || !len) { free(der); return 0; }
    use_ca(der, len);
    return 1;
}

// ---- the account -------------------------------------------------------------------------------------------------
// The first 8 bytes of the player's lobby user id, top bit cleared, never 0. The lobby's user id is
// uuid5(URL, "starfoxmp-user/<lowercase name>") (npln/rust/lobby/src/users.rs ticket_user_id), and the name is the gamertag
// when the account has one, else the display name. So an account id can be read from a user id alone, which the
// party roster needs (party_frame below), and the lobby answers the same number for a peer
// (UserService/QueryUserExternalIds, social.rs starfox_account_id).
static void sha1(const uint8_t *msg, size_t len, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    uint8_t blk[64];
    size_t total = ((len + 8) / 64 + 1) * 64;
    for (size_t off = 0; off < total; off += 64) {
        for (size_t i = 0; i < 64; i++) {
            size_t at = off + i;
            blk[i] = at < len ? msg[at] : at == len ? 0x80 : at >= total - 8 ? (uint8_t)((uint64_t)len * 8 >> (8 * (total - 1 - at))) : 0;
        }
        uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)blk[4 * i] << 24 | (uint32_t)blk[4 * i + 1] << 16 | (uint32_t)blk[4 * i + 2] << 8 | blk[4 * i + 3];
        for (int i = 16; i < 80; i++) { uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = x << 1 | x >> 31; }
        for (int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            uint32_t k = i < 20 ? 0x5a827999u : i < 40 ? 0x6ed9eba1u : i < 60 ? 0x8f1bbcdcu : 0xca62c1d6u;
            uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
            e = d; d = c; c = b << 30 | b >> 2; b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}
static uint64_t account_id(void) {
    char tag[64];
    const char *name = seat_gamertag(tag, sizeof tag) ? tag : g_cfg.name[0] ? g_cfg.name : "player";
    static const uint8_t kUrlNamespace[16] = {0x6b, 0xa7, 0xb8, 0x11, 0x9d, 0xad, 0x11, 0xd1, 0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8};
    static const char kPrefix[] = "starfoxmp-user/";
    uint8_t msg[16 + sizeof kPrefix - 1 + 128], digest[20];
    size_t n = 0;
    memcpy(msg, kUrlNamespace, 16); n = 16;
    memcpy(msg + n, kPrefix, sizeof kPrefix - 1); n += sizeof kPrefix - 1;
    for (const char *p = name; *p && n < sizeof msg; p++) msg[n++] = (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    sha1(msg, n, digest);
    digest[6] = (uint8_t)((digest[6] & 0x0f) | 0x50);   // the UUID's version 5, as in the id's text
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | digest[i];
    v &= 0x7fffffffffffffffull;
    return v ? v : 1;
}
// The account id of the player a lobby user id names ("hhhhhhhh-hhhh-hhhh-..."), 0 when the text is no such id or is
// a development user's (00000000-0000-4000-8000-0000000000NN: the same 8 bytes for all of them).
static uint64_t account_of_user_id(const char *id) {
    uint64_t v = 0;
    for (int i = 0; i < 18; i++) {
        char ch = id[i];
        if (i == 8 || i == 13) { if (ch != '-') return 0; continue; }
        int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint64_t)d;
    }
    if (v >> 16 == 0) return 0;
    v &= 0x7fffffffffffffffull;
    return v ? v : 1;
}
// Without a ticket (development against a local lobby with require_ticket off): the two local tokens, which the
// lobby signs in as local users 1 and 2 (npln/rust/lobby/src/users.rs second_local_token), one per instance.
static const char kDevToken1[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwiLCJpc3MiOiJzdGFyZm94bXAifQ.";
static const char kDevToken2[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwtMiIsImlzcyI6InN0YXJmb3htcCJ9.";
static void dev_token(char *out, size_t cap) { snprintf(out, cap, "%s", g_cfg.slot == 2 ? kDevToken2 : kDevToken1); }

static void ov_ok(SarCpu *c) { ret_x(c, 0); }
// ONLINE BATTLE was chosen: the first thing the game's sign-in asks, on a task's thread of its own, is whether the
// player has an online account (EnsureNetworkServiceAccountAvailable). Only a player who is set up and has a seat on a
// server has one. For any other the sign-in is held here while the mod's window is over the game: the Discord welcome
// (once), then the setup, or the seat's state; with the setup done and the seat taken it goes on to the lobby. A window
// the player closed is an account screen that was closed: the game stays in its menu, has neither asked for a token nor
// looked its lobby up, and the account made later plays in this run (seat_apply).
#define RESULT_ACCOUNT_CANCELLED 0x27cu   // nn::account::ResultCancelledByUser, 2124-0001
#define SEAT_PATIENCE_MS 3000             // a seat being asked for at the game's start
static atomic_ullong g_sign_in_refused;   // plat_ms() of the last refusal
static atomic_int g_sign_in_held;
static atomic_uint g_frames;              // the game's frames (party_frame)
int online_sign_in_held(void) { return atomic_load(&g_sign_in_held); }
static int may_sign_in(int *state) {
    *state = seat_status(NULL, 0, NULL, 0);
    if (g_cfg.server_set || (*state == SEAT_NONE && g_cfg.ticket[0])) return 1;   // the dev loop's lobby, or its ticket
    if (*state != SEAT_SEATED) return 0;
    int step = ui_api() ? ui_online_step() : UI_STEP_DONE;
    return step != UI_STEP_ACCOUNT && step != UI_STEP_PRIVACY;   // (the seat is there before the policy is accepted)
}
// 1 once the player may sign in; 0 when the window is gone: not built for a second in which the game drew frames (a
// minimised game draws none).
static int hold_sign_in(int *state) {
    uint64_t from = plat_ms(), seen = 0;
    unsigned frames = atomic_load(&g_frames);
    while (ui_api()) {
        if (may_sign_in(state)) return 1;
        plat_sleep_ms(50);
        int page;
        uint64_t now = plat_ms(), at = ui_seen(&page);
        if (at != seen) { seen = at; frames = atomic_load(&g_frames); }
        int shown = at >= from;
        if (now - (shown ? at : from) < (shown ? 1000u : 5000u) || atomic_load(&g_frames) - frames < 30) continue;
        if (shown && page == UI_SEEN_WELCOME) {   // the welcome was dismissed with Back: the setup is next all the same
            from = plat_ms();
            if (!ui_open_online()) return 0;
            continue;
        }
        if (shown && *state == SEAT_WAITING && ui_online_step() == UI_STEP_DONE && now - at < 30000) continue;   // set up: the seat is near
        return 0;
    }
    return 0;
}
static void ov_account_available(SarCpu *c) {
    int state, ready = may_sign_in(&state), shown = 0;
    for (int t = 0; !ready && state == SEAT_WAITING && t < SEAT_PATIENCE_MS; t += 50) {
        plat_sleep_ms(50);
        ready = may_sign_in(&state);
    }
    if (!ready) {
        sfmp_log("online: the sign-in is held: %s", state == SEAT_NONE ? "no server and gamertag yet" : state == SEAT_REFUSED ?
                 "the server refused the account" : state == SEAT_SEATED ? "the setup is not done" : "no seat on the server yet");
        atomic_store(&g_sign_in_held, 1);
        shown = (ui_online_step() != UI_STEP_DONE && ui_welcome_show()) || ui_open_online();
        uint64_t w = prof_wait_begin();
        ready = shown && hold_sign_in(&state);
        prof_wait_end(w);
        atomic_store(&g_sign_in_held, 0);
        if (ready) ui_close();
        sfmp_log("online: %s", ready ? "the player is set up: the sign-in goes on" : shown ? "no sign-in: the window was closed"
                                                                                          : "no sign-in: no window to set up in");
    }
    if (ready) { ret_x(c, 0); return; }
    atomic_store(&g_sign_in_refused, plat_ms());
    if (!shown)
        sfmp_notice(10, K("sfmp.notice.not_connected", "SpaceAnimalsMP: to play online, choose a server and a gamertag first (ONLINE in the menu, F1)"),
                    NULL);
    ret_x(c, RESULT_ACCOUNT_CANCELLED);
}
// The game's error for a sign-in the mod refused: the ONLINE tab says it already.
static int refused_just_now(void) {
    unsigned long long at = atomic_load(&g_sign_in_refused);
    return at && plat_ms() - at < 5000;
}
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
// The player's nn::account::Uid. The game accepts an invitation only for the user it then signs in (its platform+0x198,
// the Uid popped with the invitation, must equal +0x18350, the signed-in user's): an invitation popped with no Uid
// makes try_join_party refuse ("UNABLE TO JOIN LOBBY"). It is known from the game's first account::GetUserId (the
// user opened at boot) or from NotificationQueue::Initialize (after sign-in); an invitation popped before either has
// its Uid written into the platform at Initialize (g_invite_no_uid).
static _Alignas(16) unsigned char g_own_uid[16];
static atomic_int g_has_uid;
static atomic_int g_invite_no_uid;
static void own_uid_set(const unsigned char *uid) {
    static const unsigned char zero[16];
    if (!uid || !memcmp(uid, zero, 16)) return;
    memcpy(g_own_uid, uid, 16);
    atomic_store(&g_has_uid, 1);
}
// account::GetUserId(Uid *out, const UserHandle &)
static void ov_get_user_id(SarCpu *c) {
    uint64_t r = g_api->call_original(c);
    if (!r && !atomic_load(&g_has_uid)) own_uid_set(arg_p(c, 0));
    ret_x(c, r);
}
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
    int has = atomic_load(&g_has_uid);
    if (uid && has) memcpy(uid, g_own_uid, 16);
    if (!has) atomic_store(&g_invite_no_uid, 1);
    sfmp_log("invite: handed to the game (%zu bytes)%s", len, has ? "" : "; the player's Uid comes at sign-in");
    if (g_cfg.verbose) {   // debug mode: what the inviter's game put in it (its own format), to read where it leads
        char hex[2 * INVITE_DATA_MAX + 1], txt[INVITE_DATA_MAX + 1];
        for (size_t i = 0; i < len; i++) {
            snprintf(hex + 2 * i, 3, "%02x", data[i]);
            txt[i] = data[i] >= 0x20 && data[i] < 0x7f ? (char)data[i] : '.';
        }
        txt[len] = 0;
        sfmp_log("invite: data %s \"%s\"", hex, txt);
    }
    if (!invite_pending() && g_clear_event) g_api->call(c, g_clear_event, 1, quiet_event(c, EV_FRIEND_INVITE));
    ret_x(c, 1);
}
// StartFriendInvitation(uid, count, desc, appdata, size): the system's friend picker; the mod's own opens (invite_ui.c) and
// the call returns at once, as a call that sent nothing: a picker closed without a choice needs no other answer.
static void ov_start_friend_invite(SarCpu *c) {
    invite_begin(arg_p(c, 3), (size_t)arg_x(c, 4));
    ret_x(c, 0);
}
// StartSendingFriendInvitation(uid, ids, n, desc, appdata, size): given friends, by ids the mod cannot name: its picker too.
static void ov_send_friend_invite(SarCpu *c) {
    invite_begin(arg_p(c, 4), (size_t)arg_x(c, 5));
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
// The player's name in the game (the lobby's player cards): the gamertag; else `name` (the dev loop's); else the
// runtime's profile name ("Player" in the menu's language).
//
// The game asks once, when it opens its user at startup (0x710fa51540, game 2.0.0), and keeps the answer in that
// user's object: +0x18 open, +0x20 the Uid's hash, +0x2c the name (33 bytes). An account made in the menus comes after
// that, so nick_frame writes the gamertag there when it changes.
#define NICK_CALLER 0x710fa516fcull
static uint64_t rd64(uint64_t a);
static _Atomic uint64_t g_nick_user, g_nick_hash;
static void ov_nickname(SarCpu *c) {
    char tag[64];
    if (c->x[30] == NICK_CALLER) {
        atomic_store(&g_nick_hash, rd64(c->x[20] + 0x20));
        atomic_store(&g_nick_user, c->x[20]);
    }
    const char *name = seat_gamertag(tag, sizeof tag) ? tag : g_cfg.name;
    if (!name[0]) { ret_x(c, g_api->call_original(c)); return; }
    char *out = arg_p(c, 0);
    if (out) { memset(out, 0, 33); snprintf(out, 33, "%s", name); }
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
    plat_lock(&g_ca_lock);
    if (out) *out = (uint32_t)(sizeof(CertInfo) + g_ca_len);
    plat_unlock(&g_ca_lock);
    ret_x(c, 0);
}
static void ov_ssl_certificates(SarCpu *c) {
    uint64_t *out = arg_p(c, 0);
    CertInfo *info = arg_p(c, 1);
    const uint32_t *ids = arg_p(c, 3);
    plat_lock(&g_ca_lock);
    if (!g_ca || !out || !info || arg_x(c, 2) < sizeof *info + g_ca_len) {
        if (!g_ca) sfmp_log("online: the game asks for the lobby's CA and there is none: it will trust no lobby");
        plat_unlock(&g_ca_lock);
        ret_x(c, (uint64_t)-1);
        return;
    }
    memset(info, 0, sizeof *info);
    info->id = ids ? ids[0] : 0;
    info->size = (uint32_t)g_ca_len;
    info->data = (uint64_t)(uintptr_t)(info + 1);
    memcpy(info + 1, g_ca, g_ca_len);
    plat_unlock(&g_ca_lock);
    *out = (uint64_t)(uintptr_t)info;
    ret_x(c, 0);
}

// ---- names -------------------------------------------------------------------------------------------------------
// The lobby the game's NPLN names go to. The sockets and the resolver are netsock.c's: it asks here where an NPLN name
// goes, and gets the lobby's host and its port (the game asks for 443; the lobby listens on g_cfg.port).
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
int online_lobby_fixed(void) { return atomic_load(&g_lobby_fixed); }

int online_lobby(char *host, size_t host_cap, char *port, size_t port_cap) {
    if (!g_cfg.server[0]) return 0;
    atomic_store(&g_lobby_fixed, 1);
    snprintf(host, host_cap, "%s", g_cfg.server);
    snprintf(port, port_cap, "%s", g_port_str);
    return 1;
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
        // The game's scripts log on "script", with the script as the file: the online ones are wanted (net_manager's
        // "START join_ready_server", "mms: {}, lsa: {}, msk: {}", ... once eclipse.net_flow_verbose is true, below).
        // SFMP_GAME_LOG=all (the dev loop): every channel and every script, for a flow whose script is not known yet.
        static int all = -1;
        if (all < 0) {
            const char *e = getenv("SFMP_GAME_LOG");
            all = e && !strcmp(e, "all");
        }
        int script = !strcmp(chan, "script") && printable_str(file, 200) &&
                     (all || strstr(file, "net_") || strstr(file, "lobby") || strstr(file, "invite") || strstr(file, "matchmak"));
        for (size_t i = 0; i < sizeof kChans / sizeof kChans[0]; i++)
            if (all || script || strstr(chan, kChans[i])) {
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
        own_uid_set((const unsigned char *)(uintptr_t)uid);
        if (atomic_exchange(&g_invite_no_uid, 0)) {   // the invitation's Uid (platform+0x198), as the system gives it
            static const unsigned char zero[16];
            unsigned char *inv = (unsigned char *)(uintptr_t)(uid - 0x18350 + 0x198);
            if (!memcmp(inv, zero, 16)) {
                memcpy(inv, (const void *)(uintptr_t)uid, 16);
                sfmp_log("invite: the invitation taken before sign-in is for the user now signed in");
            }
        }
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
static void state_frame_run(uint64_t frame);
static void state_frame(SarCpu *c, uint64_t frame, void *user) {
    (void)c; (void)user;
    static int prof = -2;
    if (prof == -2) prof = prof_id("the mod's state log (each frame)");
    ProfScope timed = prof_enter(prof);
    state_frame_run(frame);
    prof_leave(&timed, 0);
}
static void state_frame_run(uint64_t frame) {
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
        for (uint32_t i = 0; i < n && i < 8 && o < (int)sizeof line - 90; i++) {   // id, in the lobby, account, seq, invited
            uint64_t e = p + 0x198d0 + 0x60ull * i;
            char id[9];
            for (int k = 0; k < 8; k++) { uint8_t ch = rd8(e + 0x10 + k); id[k] = ch >= 0x20 && ch < 0x7f ? (char)ch : ch ? '?' : '\0'; }
            id[8] = '\0';
            o += snprintf(line + o, sizeof line - o, " [%s in %d %#llx seq %d inv %u]", id, (rd64(e) | rd64(e + 8)) != 0,
                          (unsigned long long)rd64(e + 0x30), (int)rd32(e + 0x5c), rd8(e + 0x58));
        }
    }
    // What an invited player waits for (net_manager's join_ready_server): the matchmaking lobby (slot 1), and in it
    // the host's address (platform+0x19ee8, set once the peer-to-peer link to the host is up) and the server key.
    o += snprintf(line + o, sizeof line - o, "; mm: lobby1 %#llx server %#llx/%#x joinable %u/%u",
                  (unsigned long long)rd64(p + 0x19638), (unsigned long long)rd64(p + 0x19ee8), rd32(p + 0x19ef0),
                  rd8(p + 0x196d0), rd8(p + 0x196d1));
    {   // "I am a backfilling player" (vonline.platform.nn.cpp:2852) is lobby1+0x78 < my seq there (lobby1+0xa8)
        uint64_t lobby1 = rd64(p + 0x19638);
        if (guest_ok(lobby1))
            o += snprintf(line + o, sizeof line - o, " seq %d +0x70 %#llx +0x78 %#llx +0x80 %#llx", (int)rd32(lobby1 + 0xa8),
                          (unsigned long long)rd64(lobby1 + 0x70), (unsigned long long)rd64(lobby1 + 0x78),
                          (unsigned long long)rd64(lobby1 + 0x80));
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

// ---- the party (game 2.0.0 offsets) --------------------------------------------------------------------------------
// The party roster, the menu's player count (START PRIVATE GAME needs 2) and the scripts' get_party_role all read
// net.get_lobby_members (0x710f56fb40, the platform's table): the player, then each entry of the party table
// (platform+0x198d0, 0x60 bytes each, count at +0x198c8) that is in the lobby (+0x00, its session GUID) AND has an
// account id (+0x30). The game only learns that id after the peer-to-peer link to the member is up
// (_resolve_nsa_id_start_task, queued by _nat_traversal_completed), which takes the party's matchmaking lobby (slot
// 1). Here the id is in the member's user id (+0x10, see account_id), so the mod writes it as soon as the member is
// in the lobby, and raises net_lobby_changed (bit 0x100 of the platform's events, +0x19fa0) for the menu.
//
// The party's matchmaking lobby: an invited player's script (net_manager.vscript handle_invite) joins the party, then
// waits 10 s for the leader's col/matchmaking_lobby_guid, and leaves the party without it. The leader's game writes
// that document when it creates a lobby in slot 1. The game's own scripts make both lobbies when a player arrives
// (multiplayer_lobby.vscript on net_player_joining_no_lobby: net.create_lobby(0, ..) then net.create_lobby(1, 8, 1,
// "mm_config_eight_player_party")), but with the netgameflow the party lobby exists from sign-in on, that event never
// comes, and the leader stays with slot 0 only. The mod makes the same call when the leader's first member arrives
// and slot 1 is empty (the platform's table +0x2a8). SFMP_PARTY_MM=0 turns that off.
#define PARTY_MM_CONFIG_ADDR 0x711002b0c0ull   // "mm_config_eight_player_party" in main
#define GET_MEMBERS_ADDR 0x710f56fb40ull
static void wr64(uint64_t a, uint64_t v) { if (guest_ok(a)) memcpy((void *)(uintptr_t)a, &v, 8); }
static void guest_str(uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap; i++) { uint8_t ch = rd8(a + i); if (!ch) break; out[i] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?'; }
    out[i] = '\0';
}
// The platform's lobby creation (0x710f576620, game 2.0.0: platform, slot, capacity, type, config, 0), called through
// its table only (+0x2a8), so it needs no build-time hook. The netgameflow makes the party lobby (slot 0) with the
// config "play". After a match or a search that failed the player has none, and an invited player's arrival then
// raises net_player_joining_no_lobby, whose script makes slot 0 and slot 1 both with "mm_config_eight_player_party".
// The server tells the two sessions of a player apart by their config, and a new one ends the older one of its kind:
// the leader left the party it had just made, and the invited player got UNABLE TO JOIN LOBBY. Slot 0 is always "play".
#define CREATE_LOBBY_ADDR 0x710f576620ull
#define PARTY_CONFIG_ADDR 0x711005221aull      // "play" in main
static atomic_int g_script_makes_mm;           // the script that made the party lobby makes slot 1 too: not the mod
static void ov_create_lobby(SarCpu *c) {
    int slot = (int)(uint32_t)arg_x(c, 1), renamed = 0;
    char cfg[40], play[8];
    guest_str(arg_x(c, 4), cfg, sizeof cfg);
    if (slot == 0) {
        int script = !strcmp(cfg, "mm_config_eight_player_party");
        atomic_store(&g_script_makes_mm, script);
        guest_str(PARTY_CONFIG_ADDR, play, sizeof play);
        renamed = script && !strcmp(play, "play");
        if (renamed) c->x[4] = PARTY_CONFIG_ADDR;
    }
    sfmp_log("online: the game creates a lobby in slot %d (%s)%s", slot, cfg, renamed ? ": made as the party's, \"play\"" : "");
    ret_x(c, g_api->call_original(c));
}
// (Y) on INVITE FRIENDS, "About Friends": the platform object's entry that opens the console's help page on friends
// (0x710f5761b0, reached through its table only), which no PC has. The mod's Friends opens in its place.
#define FRIEND_HELP_ADDR 0x710f5761b0ull
static void ov_friend_help(SarCpu *c) {
    sfmp_log("online: (Y) on INVITE FRIENDS: the Friends page %s", ui_open(UI_FRIENDS_PAGE) ? "opens" : "cannot open");
    ret_x(c, 0);
}
// Its label follows: a script's text as the game's functions read it (0x710f992d10: the value, the script's context).
// A value of type 0x11 is a text (vlocs_string_t), itself or behind a reference; the text holds the English it was
// written in, at +0x1c, or behind +0x20 when long (the byte +0x1b says which), so the label is known in any language.
// Main calls it directly: a build-time hook (hooks.txt).
#define SCRIPT_TEXT_ADDR 0x710f992d10ull
static void ov_script_text(SarCpu *c) {
    static const char kLabel[] = "About Friends";
    uint64_t value = arg_x(c, 0), r = g_api->call_original(c), text = 0;
    if (r && guest_ok(value) && rd8(value + 0x10) == 0x11) {
        text = rd64(value);
        if ((text & 1) || (text && (rd8(value + 9) & 1))) text = rd64(text & ~1ull);
    }
    if (guest_ok(text)) {
        char had[sizeof kLabel + 1];
        guest_str(rd8(text + 0x1b) & 0x60 ? rd64(text + 0x20) : text + 0x1c, had, sizeof had);
        if (!strcmp(had, kLabel)) {
            static atomic_int told;
            if (!atomic_exchange(&told, 1)) sfmp_log("online: the label \"%s\" is the Friends page's title now", kLabel);
            r = (uint64_t)(uintptr_t)sfmp_tr(NULL, K("sfmp.friends.title", "Friends"));
        }
    }
    ret_x(c, r);
}
// From that object the game makes a record of the local player (0x710f567a40, 0x198 bytes: +0xe8 the name, +0x128 the
// Uid's hash, +0x130 the name again) when the player is picked at the title, and the simulation keeps its own copy in
// each of its 3 frames. The lobby's player card shows the simulation's.
#define PLAYER_RECORD_PTR 0x711309f8b8ull
#define SIM_PLAYER_PTR 0x711309f858ull
#define SIM_FRAME_SIZE 0xdc88ull
static int nick_put(uint64_t at, const char *want, char *had) {
    char has[33];
    memcpy(has, (const void *)(uintptr_t)at, sizeof has);
    has[32] = 0;
    if (!strcmp(has, want)) return 0;
    memcpy(had, has, sizeof has);
    memset(has, 0, sizeof has);
    memcpy(has, want, strlen(want));
    memcpy((void *)(uintptr_t)at, has, sizeof has);
    return 1;
}
static int nick_put_record(uint64_t r, const char *want, char *had) {
    if (!guest_ok(r) || rd64(r + 0x128) != atomic_load(&g_nick_hash)) return 0;
    return nick_put(r + 0xe8, want, had) + nick_put(r + 0x130, want, had);
}
static void nick_frame(void) {
    static unsigned n;
    uint64_t u = atomic_load(&g_nick_user);
    if (n++ % 30 || !u || !guest_ok(u)) return;
    if (rd32(u + 0x18) != 1 || rd64(u + 0x20) != atomic_load(&g_nick_hash)) return;   // closed, or another user's now
    char tag[64], had[33] = "", want[33];
    if (!seat_gamertag(tag, sizeof tag) || !tag[0]) return;
    snprintf(want, sizeof want, "%.32s", tag);
    int put = nick_put(u + 0x2c, want, had);
    put += nick_put_record(rd64(PLAYER_RECORD_PTR), want, had);
    uint64_t sim = rd64(SIM_PLAYER_PTR);
    for (int i = 0; guest_ok(sim) && i < 3; i++) put += nick_put_record(sim + i * SIM_FRAME_SIZE, want, had);
    if (put) sfmp_log("online: the game's player name is the gamertag now: %s (it had %s, in %d places)", want, had, put);
}
// How long the game searches for a match before it gives up with 2321-4992 and signs out: 210 s, in seconds in main's
// data (what MatchmakingClient::GetMatchmakingExpireDuration answers; game 2.0.0). A server with few players online
// needs longer to find opponents, and the player can cancel at any time.
#define SEARCH_LIMIT_ADDR 0x7111196748ull
#define SEARCH_LIMIT_SECS 3600
static void search_limit(void *user) {
    (void)user;
    if (!g_api->guest_modules || g_api->guest_modules() <= 0) return;   // no game in memory (the tests)
    uint64_t was = rd64(SEARCH_LIMIT_ADDR);
    if (was == 210) wr64(SEARCH_LIMIT_ADDR, SEARCH_LIMIT_SECS);
    sfmp_log("online: a search for a match gives up after %llu s (the game's own limit: %llu s)",
             (unsigned long long)rd64(SEARCH_LIMIT_ADDR), (unsigned long long)was);
}
static void party_frame_run(SarCpu *c);
static void party_frame(SarCpu *c, uint64_t frame, void *user) {
    (void)frame; (void)user;
    atomic_fetch_add(&g_frames, 1);
    nick_frame();
    static int prof = -2;
    if (prof == -2) prof = prof_id("the mod's party roster (each frame)");
    ProfScope timed = prof_enter(prof);
    party_frame_run(c);
    prof_leave(&timed, 0);
}
static void party_frame_run(SarCpu *c) {
    uint64_t p = atomic_load(&g_platform);
    if (!p || !rd32(p + 0x28)) return;   // signed in
    static int said_self;
    if (!said_self && rd8(p + 0x18330)) {
        char me[32];
        guest_str(p + 0x18330, me, 29);
        uint64_t from_id = account_of_user_id(me);
        said_self = 1;
        sfmp_log("online: my lobby user id %s gives account %#llx, the game has %#llx (%s)", me, (unsigned long long)from_id,
                 (unsigned long long)rd64(p + 0x18328),
                 from_id == rd64(p + 0x18328) ? "the same: party members get their account from their id"
                                              : "NOT the same: no gamertag, or a lobby with other user ids");
    }
    uint32_t n = rd32(p + 0x198c8);
    if (n > 16) n = 16;
    int in_lobby = 0, filled = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t e = p + 0x198d0 + 0x60ull * i;
        if (!(rd64(e) | rd64(e + 8))) continue;
        in_lobby++;
        if (rd64(e + 0x30)) continue;
        char id[32], again[32];
        guest_str(e + 0x10, id, 29);
        uint64_t nsa = account_of_user_id(id);
        if (!nsa) {
            static char refused[32];
            if (strcmp(refused, id)) {
                snprintf(refused, sizeof refused, "%s", id);
                sfmp_log("online: party member %s has no account id in its user id: the roster will not show it", id);
            }
            continue;
        }
        wr64(e + 0x30, nsa);
        guest_str(e + 0x10, again, 29);   // the table moved meanwhile (a member left): not this entry's id
        if (strcmp(id, again)) { if (rd64(e + 0x30) == nsa) wr64(e + 0x30, 0); continue; }
        filled++;
        sfmp_log("online: party member %s (entry %u, seq %d) given its account id %#llx: it counts in the roster now", id, i,
                 (int)rd32(e + 0x5c), (unsigned long long)nsa);
    }
    if (filled && guest_ok(p + 0x19fa0))
        atomic_fetch_or((_Atomic uint32_t *)(uintptr_t)(p + 0x19fa0), 0x100u);   // net_lobby_changed
    // The leader's matchmaking lobby, once per arrival of a first member.
    static int had_members, mm_off = -1;
    if (mm_off < 0) { const char *e = getenv("SFMP_PARTY_MM"); mm_off = e && !strcmp(e, "0"); }
    int arrived = in_lobby && !had_members;
    had_members = in_lobby != 0;
    if (!arrived) return;
    uint64_t lobby0 = rd64(p + 0x19628), lobby1 = rd64(p + 0x19638);
    int leader = guest_ok(lobby0) && rd32(lobby0 + 0xa8) == rd32(p + 0x1971c);
    uint64_t create = rd64(rd64(0x71130d30e0ull + 8ull * rd32(p)) + 0x2a8);
    char cfg[40];
    guest_str(PARTY_MM_CONFIG_ADDR, cfg, sizeof cfg);
    int script = atomic_load(&g_script_makes_mm);
    int can = leader && !lobby1 && !mm_off && !script && guest_ok(create) && !strcmp(cfg, "mm_config_eight_player_party") && g_api->call;
    sfmp_log("online: a first party member arrived (leader %d, slot 1 %#llx, create %#llx%s): %s", leader,
             (unsigned long long)lobby1, (unsigned long long)create, mm_off ? ", SFMP_PARTY_MM=0" : "",
             can ? "creating the party's matchmaking lobby (slot 1, mm_config_eight_player_party)"
                 : script ? "the game's script makes the matchmaking lobby" : "no matchmaking lobby made by the mod");
    if (can) {
        uint64_t r = g_api->call(c, create, 6, p, (uint64_t)1, (uint64_t)8, (uint64_t)1, PARTY_MM_CONFIG_ADDR, (uint64_t)0);
        sfmp_log("online: the game's lobby creation for slot 1 answered %#llx", (unsigned long long)r);
    }
}
// Debug mode: what net.get_lobby_members answers (its count, the player included), when it changes.
static void ov_get_members(SarCpu *c) {
    uint64_t slot = arg_x(c, 1);
    uint64_t r = g_api->call_original(c);
    static long long last = -1;
    long long now = (long long)(slot << 8 | (r & 0xff));
    if (now != last) {
        last = now;
        sfmp_log("online: net.get_lobby_members(slot %llu) answers %d", (unsigned long long)slot, (int)(uint32_t)r);
    }
    ret_x(c, r);
}
// The game's cvar read (game 2.0.0: 0x710f6ac800(store, name, hash, type, 0, out*), a build-time hook): the party
// lobby is made by the "work-in-progress vnetgameflow", which the game builds only when the bool cvar
// net.use_netgameflow is true at its online init. It defaults to false; the console maker's servers presumably turn it on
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
    // Debug mode: the scripts' own trace of the online flow (data/eclipse/mp/net_manager.vscript: what an accepted
    // invitation waits for, and which step gives up). A bool cvar (the read answers its type, 1), false by default.
    if (g_cfg.verbose && r == 1 && name && out && printable_str(name, 40) && !strcmp(name, "eclipse.net_flow_verbose")) {
        static int said;
        if (!said++) sfmp_log("online: eclipse.net_flow_verbose answered true (debug mode: the scripts trace the online flow)");
        *(uint8_t *)(uintptr_t)out = 1;
    }
    ret_x(c, r);
}

// The netgameflow's "is the match over" callback (0x710f544500, game 2.0.0: an entity of results_menu.vscript is
// alive; the flow object's +0x30, called through that pointer only, so it needs no build-time hook). The flow keeps
// the matchmaking lobby (slot 1) only while the party lobby's data "matchmaking" is set or this callback answers
// true; otherwise it logs "Leaving the matchmaking lobby, because matchmaking is not active." and leaves, the frame
// after the match is assigned. The nn platform has no lobby data at all (its table has no +0x2e0/+0x2e8 set/get, nor
// the member data +0x2f0/+0x2f8), so with net.use_netgameflow on, that data is never set. On this platform the
// callback's other uses only guard lobby data writes, which do nothing. The mod answers true while the platform holds
// a matchmaking lobby: the scripts (net_manager.vscript) leave it themselves, as they do with the flow off.
#define FLOW_IN_RESULTS_ADDR 0x710f544500ull
static void ov_flow_in_results(SarCpu *c) {
    uint64_t r = g_api->call_original(c);
    uint64_t p = atomic_load(&g_platform);
    int keep = !(r & 1) && p && rd64(p + 0x19638);
    static int last = -1;
    if (keep != last) {
        last = keep;
        sfmp_log("online: netgameflow asks if the match is over: %s", keep ? "the matchmaking lobby is kept (answered true)"
                                                                         : "the game's own answer");
    }
    ret_x(c, keep ? 1 : r);
}

void online_hook_game_log(void) {
    if (!g_api->override_address) return;
    int ok = g_api->override_address(GAME_LOG_ADDR, prof_wrap("the game's log", "passed on", ov_game_log));
    sfmp_log("online: the game's log %s (debug mode)", ok ? "hooked" : "not hooked");
}

// ---- errors ------------------------------------------------------------------------------------------------------
static void ov_show_error_result(SarCpu *c) {
    uint32_t r = (uint32_t)arg_x(c, 0);
    sfmp_log("online: the game shows error %#x (%04u-%04u), caller %#llx", r, 2000u + (r & 0x1ffu),
             (r >> 9) & 0x1fffu, (unsigned long long)c->x[30]);
    if (!refused_just_now()) sfmp_notice(6, K("sfmp.notice.online_error", "SpaceAnimalsMP: online error (see mods/starfoxmp/starfoxmp.log)"), NULL);
}
static void ov_show_error_code(SarCpu *c) {
    uint64_t v = arg_x(c, 0);
    sfmp_log("online: the game shows error code %04u-%04u, caller %#llx", (unsigned)(v & 0xffffffffu),
             (unsigned)(v >> 32), (unsigned long long)c->x[30]);
    if (!refused_just_now()) sfmp_notice(6, K("sfmp.notice.online_error", "SpaceAnimalsMP: online error (see mods/starfoxmp/starfoxmp.log)"), NULL);
}

typedef struct { const char *name; SarGuestFn fn; } Reg;
static const Reg kRegs[] = {
    {"_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", ov_account_available},
    {"_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", ov_nsa_get_id},
    {"_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", ov_nsa_load_token},
    {"_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", ov_ok},
    {"_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", ov_nsa_async_event},
    {"_ZN2nn7account12AsyncContext9GetResultEv", ov_ok},
    {"_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", ov_ok},
    {"_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", ov_nickname},
    {"_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE", ov_get_user_id},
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
    {"clock_gettime", ov_clock_gettime},
    {"_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", ov_net_clock_get},
    {"_ZN2nn4time26StandardNetworkSystemClock3nowEv", ov_net_clock_now},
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
    if (!g_create_event || !g_signal_event)
        sfmp_log("online: nn::os system events not found in the sdk: the account and clock tasks will fail");
}

// Frame hitches (online mode): a frame over 40 ms of host time is logged (at most one report a second) with the mod's
// log lines written meanwhile, and where the time went: the mod's functions the game called during that frame, per
// thread, with the time each spent waiting (prof.c). An example, a sign-in that waits for the seat's ticket:
//   hitch: frame 5231 took 212.4 ms (3 slow frames, worst 280.1 ms, since the last report; 12 log lines in it)
//   hitch:   log writes: 1.3 ms (0.9 ms on the frame thread)
//   hitch:   frame thread 14380: 205.3 ms in 9 calls of the mod's functions (200.1 ms waiting): nn::account::Load
//            NetworkServiceAccountIdTokenCache x1 200.2 ms (longest 200.2, waiting 200.1, caller 0x710f123456); ...
//   hitch:   thread 9120: 180.0 ms in 2 calls of the mod's functions (179.9 ms waiting): poll x2 180.0 ms (...)
// A frame thread line with little time in it says the hitch is not in the mod's functions on that thread.
static void hitch_frame(SarCpu *c, uint64_t frame, void *user) {
    (void)c; (void)user;
    static uint64_t last_ticks, last_report, slow;
    static double worst;
    static unsigned last_lines;
    static char where[6000];
    uint64_t now = prof_ticks();
    unsigned lines = sfmp_log_lines();
    double dt = last_ticks ? prof_ms(now - last_ticks) : 0.0;
    int report = 0;
    if (dt > 40.0) {
        slow++;
        if (dt > worst) worst = dt;
        report = !last_report || prof_ms(now - last_report) >= 1000.0;
    }
    prof_frame(report ? where : NULL, sizeof where);   // every frame: the numbers are one frame's
    if (report) {
        sfmp_log("hitch: frame %llu took %.1f ms (%llu slow frames, worst %.1f ms, since the last report; %u log lines in it)",
                 (unsigned long long)frame, dt, (unsigned long long)slow, worst, lines - last_lines);
        for (char *line = where, *end; (end = strchr(line, '\n')) != NULL; line = end + 1) {
            *end = 0;
            sfmp_log("hitch:   %s", line);
        }
        last_report = now;
        slow = 0;
        worst = 0.0;
    }
    last_ticks = now;
    last_lines = sfmp_log_lines();
}
int online_install(void) {
    use_ca(NULL, 0);
    if (!load_ca(g_cfg.ca_file)) sfmp_log("online: no lobby CA of our own: the server's is asked for with the seat");
    snprintf(g_port_str, sizeof g_port_str, "%u", (unsigned)g_cfg.port);
    atomic_store(&g_lobby_fixed, 0);
    int n = 0;
    for (int i = 0; i < N_REGS; i++) {
        if (g_api->override_symbol(kRegs[i].name, prof_wrap(kRegs[i].name, NULL, kWrapped[i]))) n++;
        else sfmp_log("online: override of %s refused", kRegs[i].name);
    }
    if (g_api->on_guest_frame) g_api->on_guest_frame(hitch_frame, NULL);
    g_api->on_game_loaded(resolve_events, NULL);
    g_api->on_game_loaded(search_limit, NULL);
    if (g_api->override_address) {
        int ok = g_api->override_address(CVAR_GET_ADDR, prof_wrap("the game's cvar read", "passed on", ov_cvar_get));
        int hooked = g_api->is_hooked ? g_api->is_hooked(CVAR_GET_ADDR) : -1;
        sfmp_log("online: the game's cvar read %s%s", ok ? "overridden" : "not overridden",
                 hooked == 0 ? " (but not a build-time hook in this build: rebuild with the mod's hooks.txt)" : "");
    }
    if (g_api->override_address) {
        int ok = g_api->override_address(FLOW_IN_RESULTS_ADDR, prof_wrap("the netgameflow's match-over callback", "passed on", ov_flow_in_results));
        sfmp_log("online: the netgameflow's match-over callback %s", ok ? "overridden" : "not overridden");
    }
    if (g_api->override_address) {
        int ok = g_api->override_address(CREATE_LOBBY_ADDR, prof_wrap("the game's lobby creation", "passed on", ov_create_lobby));
        sfmp_log("online: the game's lobby creation %s", ok ? "overridden" : "not overridden");
    }
    if (g_api->override_address) {
        int ok = g_api->override_address(FRIEND_HELP_ADDR, prof_wrap("the game's help on friends", "passed on", ov_friend_help));
        int text = g_api->override_address(SCRIPT_TEXT_ADDR, prof_wrap("the game's script texts", "passed on", ov_script_text));
        int hooked = g_api->is_hooked ? g_api->is_hooked(SCRIPT_TEXT_ADDR) : -1;
        sfmp_log("online: the game's help on friends %s, its script texts %s%s", ok ? "overridden" : "not overridden",
                 text ? "overridden" : "not overridden",
                 hooked == 0 ? " (but not a build-time hook in this build: the label stays \"About Friends\" until a rebuild)" : "");
    }
    if (g_api->on_guest_frame) g_api->on_guest_frame(party_frame, NULL);
    if (g_cfg.verbose) {
        online_hook_game_log();
        if (g_api->on_guest_frame) g_api->on_guest_frame(state_frame, NULL);
        if (g_api->override_address)
            sfmp_log("online: net.get_lobby_members %s (debug mode)", g_api->override_address(GET_MEMBERS_ADDR, prof_wrap("net.get_lobby_members", "passed on", ov_get_members)) ? "traced" : "not traced");
    }
    sfmp_log("online: %d of %d overrides, lobby %s:%u, CA %u bytes, account %#llx", n, N_REGS, g_cfg.server,
             (unsigned)g_cfg.port, (unsigned)g_ca_len, (unsigned long long)account_id());
    return n;
}
