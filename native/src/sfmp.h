// SpaceAnimalsMP: the plugin's shared declarations. One header, as MKWMP's probe.h: the runtime table, the mode, logging
// and the guest-call helpers every part uses.
#ifndef SFMP_H
#define SFMP_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "sar_plugin.h"

#ifndef SFMP_VERSION
#define SFMP_VERSION "dev"
#endif

// The game build this plugin knows (update 2.0.0, v131072). The addresses in
// gameaddrs.h are for it only; the overrides by name work on any build that keeps the SDK names.
#define SFMP_GAME_VERSION "2.0.0"

// What the plugin does this run (setting "mode", env SFMP_MODE):
//   off     loaded, nothing installed: the game runs as without the mod
//   trace   the debug hook: every network-relevant SDK call is logged and passed on unchanged (nettrace.c).
//           With net=1 the mod's network is on too (netsock.c), so the game's online start-up can be watched going
//           as far as it gets (names of the console maker's servers are never resolved: hostmap.c refuses them in
//           every mode)
//   online  the game's online services go to a SpaceAnimalsMP lobby (online.c), and trace's logging stays on for errors
typedef enum { SFMP_OFF = 0, SFMP_TRACE = 1, SFMP_ONLINE = 2 } SfmpMode;

typedef struct SfmpConfig {
    SfmpMode mode;
    int net;                // trace: the mod's network on (netsock.c; online always has it)
    int verbose;            // log every traced call (else the first few of each name, then every 256th)
    char server[256];       // the lobby: host or IP the game's NPLN names are sent to
    int server_auto;        // server = auto: the server browser picks the nearest listed server (features.c)
    int server_set;         // SFMP_SERVER named a lobby: the dev loop's, which may sign in without a seat (dev tokens)
    uint16_t port;          // its NPLN TLS port (the lobby's default: 8905)
    char name[33];          // the player's name, nn::account::Nickname (char[33])
    int slot;               // 1 or 2: which local test player this instance is (setting "slot", SFMP_PLAYER, else the
                            // runtime's RECOMP_INSTANCE); picks the dev token so one lobby tells two instances apart
    char ticket[1024];      // the lobby ticket the game presents as its account token (seat API); empty: a dev token
    char ca_file[512];      // the lobby's CA (PEM or DER); default <mod_dir>/lobby-ca.pem; the server's own replaces it
} SfmpConfig;

extern const SarPluginApi *g_api;
// 1: the runtime has the entries added after `extension` (vreg_get / vreg_set, fiber_to_thread, guest_alloc /
// guest_free). An older runtime of the same API version does not: each use keeps its own way around then.
static inline int sfmp_api_has_guest(void) {
    return g_api->size > offsetof(SarPluginApi, guest_free) && g_api->vreg_get && g_api->vreg_set && g_api->fiber_to_thread &&
           g_api->guest_alloc && g_api->guest_free;
}
extern SfmpConfig g_cfg;

// config.c
void sfmp_config_load(void);
const char *sfmp_mode_name(SfmpMode m);

// log.c: <mod_dir>/starfoxmp.log (truncated at each start) and, for sfmp_log, the runtime's log too
void sfmp_log_open(void);
void sfmp_log(const char *fmt, ...);     // both logs
void sfmp_trace(const char *fmt, ...);   // the mod's log only (high volume)
void sfmp_log_close(void);

// Arguments and result of a guest call (AArch64 procedure call standard: x0-x7 in, x0 out).
static inline uint64_t arg_x(const SarCpu *c, int i) { return c->x[i]; }
static inline void *arg_p(const SarCpu *c, int i) { return c->x[i] ? sar_guest_ptr(c->x[i]) : NULL; }
static inline void ret_x(SarCpu *c, uint64_t v) { c->x[0] = v; }

// A guest export by name, cached by the caller (0 when the module defines none).
uint64_t sfmp_sym(const char *name);
unsigned sfmp_log_lines(void);     // log.c: lines written so far

// prof.c: the time spent in the mod's functions, per thread and per frame, for the frame-hitch report (online.c)
typedef struct ProfScope { int id; void *table; uint64_t start, waited; } ProfScope;
// fn timed under name (the function to install in fn's place; fn itself when the table is full). tag: a note shown
// after the name in a report (NULL: none). name and tag are kept, not copied.
SarGuestFn prof_wrap(const char *name, const char *tag, SarGuestFn fn);
// A stretch of the mod's own code, timed under name: id = prof_id(name) once, then prof_enter / prof_leave around it
// (caller: 0). An id of -1 (the table is full) times nothing.
int prof_id(const char *name);
ProfScope prof_enter(int id);
void prof_leave(const ProfScope *s, uint64_t caller);
// Around a call that blocks the thread on purpose (a poll with a timeout, a blocking recv, a sleep): the timed
// function it happens in shows the time as waiting.
uint64_t prof_wait_begin(void);
void prof_wait_end(uint64_t began);
// The frame thread, once a frame: the numbers since the last call are dropped, or written to out when it is given
// (lines ending in '\n': the log writes, the frame thread, the busiest other threads). Returns the text's length.
size_t prof_frame(char *out, size_t cap);
uint64_t prof_ticks(void);         // the host's monotonic clock, in its own unit
double prof_ms(uint64_t ticks);    // a difference of two prof_ticks, in milliseconds
#define PROF_LOG "log write"       // the log's own entry (log.c), which a report sums apart

// nettrace.c: the debug hook. Installs its logging overrides (trace and online modes). Returns how many.
int nettrace_install(void);
// online.c: the redirection to a lobby (online mode). Returns how many overrides, -1 when it cannot go online.
int online_install(void);
// Where the game's NPLN names go, for netsock.c's resolver: 1 with the lobby's host and port (and the lobby is then
// fixed: online_set_lobby refuses from there on), 0 when there is none.
int online_lobby(char *host, size_t host_cap, char *port, size_t port_cap);
int online_sign_in_held(void);  // 1 while a sign-in waits for the player to be set up (the mod's window is over the game)
int online_lobby_fixed(void);   // 1 once the game looked an NPLN name up: the lobby cannot change in this run
// netsock.c: the game's sockets and nifm on the host (online mode; trace mode with net = 1). Returns how many
// functions it answers, -1 when the host's sockets do not start.
int netsock_install(void);
int netsock_claims(const char *name);   // 1: netsock.c answers this name (nettrace.c leaves it alone)
// sdkcrypto.c: the SDK's nn::crypto functions made of AES / SHA / PMULL instructions, which the runtime cannot run
int sdkcrypto_install(void);
// fiber.c: nn::os::SwitchToFiber(0)
int fiber_install(void);
// Point the NPLN names at another lobby (port 0: keep it). 1 done; 0 once the game has looked a name up (too late).
int online_set_lobby(const char *host, uint16_t port);
int online_set_ca(const char *pem);   // the server's lobby CA (its status's lobbyCa), the one certificate trusted; 0: no certificate in it
// features.c: debug mode, server browser, updates, bug report, Discord (settings-driven until the ui extension)
int features_debug_mode(void);
void features_start(void);
void features_exit(void);
void features_debug_set(int on);          // the setting debug, and the trace's volume at once
const char *features_discord(void);       // the Discord invitation's address ("" when there is none)
void features_updates_begin(void);        // the update module started, whatever the setting update says (the page)
void features_bug_report(void *out);      // BugReportOut *: the zip is written now (slow: a worker's job)
// i18n.c: the mod's texts in the player's language (the catalogs mods/starfoxmp/i18n/<lang>.json, read by the
// runtime's "ui" extension), the English wording as the fallback. A text is written K("sfmp.key", "English").
#define K(key, en) key, en
typedef struct SfmpText { const char *key, *en; } SfmpText;
struct SarUiBuilder;
void i18n_start(void);
void i18n_closed(void);
// The text of a key: b is the builder inside a build, NULL anywhere else (any thread; valid until the UI closes).
const char *sfmp_tr(const struct SarUiBuilder *b, const char *key, const char *en);
// The text with each {name} replaced: pairs of a name and its value after the English text, then NULL.
size_t sfmp_trf(const struct SarUiBuilder *b, char *out, size_t cap, const char *key, const char *en, ...)
    __attribute__((sentinel));
size_t sfmp_trfv(const struct SarUiBuilder *b, char *out, size_t cap, const char *key, const char *en, va_list ap);   // key NULL: the English text
// A notice for the player in their language (seconds on screen); its English text goes to the log.
void sfmp_notice(int seconds, const char *key, const char *en, ...) __attribute__((sentinel));
#define K_EN(key, en) en   // the English text alone, where the key is put together elsewhere
const char *sfmp_num(char *buf, size_t cap, long long value);   // a number as a value of sfmp_trf
// ui.c: the mod's page in the runtime's menu (extension "ui"). 1 registered; 0 on a runtime without the extension.
int ui_start(void);
void ui_discord_first_visit(void);        // ui_welcome.c: the Discord welcome, once, on the first visit to Connection
// autopilot.c: development input from <mod_dir>/autopilot-<N>.txt (setting autopilot = 1)
void autopilot_install(void);
int seat_start(void);              // seat.c: the gamertag's account and seat (0: none configured)
int seat_ticket_wait(int ms);      // 1 once the seat's ticket is in g_cfg.ticket; 0 at once without a seat server
void seat_stop(void);
// The account in the settings changed: the seat starts again with it while the game has not signed in. 1: this run
// plays as the settings say; 0: the change is the next start's. Waits for the seat's thread: never the UI thread.
int seat_apply(void);
void seat_consent_given(void);     // the pages stored the player's consent: a seat refused for want of it goes on
// 1 once seated: the seat server, the accounts address (its Identity Provider's, or the server), gamertag and PIN
int seat_credentials(char *server, size_t scap, char *accounts, size_t acap, char *name, size_t ncap, char *pin,
                     size_t pcap);
int seat_gamertag(char *out, size_t cap);   // 1 and the gamertag when the account has one (a seat server and pin_name)
enum { SEAT_NONE, SEAT_WAITING, SEAT_SEATED, SEAT_REFUSED };
int seat_status(char *base, size_t bcap, char *name, size_t ncap);   // SEAT_*, with the seat server and the gamertag
// invite.c: game invitations between friends through the seat server
#define INVITE_DATA_MAX 0x100
int invite_start(void);
void invite_stop(void);
#define INVITE_NAME_MAX 16
// the picker's order. ELSEWHERE: plays another game of the same Identity Provider, where an invitation to this one is not shown
enum { INVITE_FRIEND_PLAYING, INVITE_FRIEND_ONLINE, INVITE_FRIEND_ELSEWHERE, INVITE_FRIEND_OFFLINE };
enum { INVITE_NOT_SENT, INVITE_SENDING, INVITE_SENT, INVITE_FAILED, INVITE_POSTING };     // POSTING: on its way
enum { INVITE_FRIENDS_NONE, INVITE_FRIENDS_LOADING, INVITE_FRIENDS_READY, INVITE_FRIENDS_FAILED };
typedef struct InviteFriend {
    char name[INVITE_NAME_MAX + 1];
    uint8_t state, sent;                             // INVITE_FRIEND_*, INVITE_* of the invitation being sent
    char game[49];                                   // the game they play, by name; "" when not told
} InviteFriend;
void invite_begin(const void *data, size_t len);     // the game's invitation app data: held, and the picker opens
int invite_friends(InviteFriend *out, int cap, int *status);   // the picker's list (in the game first); its count
int invite_send_to(const char *name);                // the held invitation goes to this friend; 0: no such friend
const char *invite_state_text(const struct SarUiBuilder *b, const InviteFriend *f, char *out, size_t cap);   // "Playing <game>", "Online"
int invite_held(void);                               // 1: the game handed an invitation over and it can be sent
void invite_friends_served(int on);                  // 1: the friends service keeps that list current (features.c)
int invite_incoming(char *from, size_t cap);         // 1 and who sent the oldest invitation waiting for an answer
void invite_answer(int accept);                      // that one: to the game (invite_pending), or dropped
int invite_pending(void);                            // an accepted invitation waits for the game
size_t invite_pop(void *out, size_t cap);            // the oldest one (0: none)
int invite_parse(const char *body, void (*each)(const char *from, const unsigned char *data, size_t len));
// invite_ui.c: the invitation's two screens (the runtime's "ui" extension and input_filter)
void invite_ui_start(void);
void invite_ui_closed(void);                         // the runtime closed the mod's UI (ui.c's on_close)
int invite_ui_pick(void);                            // the friends picker, a centred popup; 0: this runtime has none
int invite_ui_can_ask(void);                         // 1: an invitation's notification can take the player's answer
void invite_ui_tick(uint64_t now_ms);                // the notification's life: shown, expired
// Accepting takes the confirm button held for INVITE_HOLD_FRAMES frames of the pad (60 Hz: a second).
enum { INVITE_HOLD_FRAMES = 60 };
enum { INVITE_HOLD_IDLE, INVITE_HOLD_ACCEPT, INVITE_HOLD_DECLINE };
typedef struct InviteHold { int armed, frames; } InviteHold;
int invite_hold_step(InviteHold *h, int a, int b);   // one frame with A and B as they are; INVITE_HOLD_*
void invite_ring_draw(uint8_t *rgba, int size, float fraction);   // the button in its progress ring, RGBA
int autopilot_parse(const char *line);
// chat.c: the game's GameChat session (nn::chat), answered by the mod in online mode
enum { CHAT_ROOM_SIZE = 0xf0, CHAT_ROOM_MEMBERS = 11 };   // nn::chat::RoomInfo as the game reads it
typedef struct ChatMember {
    uint64_t account;   // NetworkServiceAccountId
    uint8_t camera;     // the member's camera is on
} ChatMember;
int chat_install(void);                 // how many nn::chat functions it answers
int chat_claims(const char *name);      // 1: chat.c answers this name (nettrace.c leaves it alone)
// RoomInfo for the player `self` and the remote members (the player, account 0 and repeats left out; those with a
// camera first). Returns the count written (at most CHAT_ROOM_MEMBERS).
int chat_room_encode(uint8_t out[CHAT_ROOM_SIZE], uint64_t self, int self_camera, const ChatMember *members, int n);
// The room the game is told about, any thread. uid: the local user's nn::account::Uid (16 bytes); NULL or all zero:
// in no chat (the state at start).
void chat_room_set(const unsigned char *uid, uint64_t self, int self_camera, const ChatMember *members, int n);
size_t chat_sharing_key(char *out, size_t cap);   // the game's SetSharingKey string ("" when cleared); its length
// hostmap.c
typedef enum {
    HOST_LITERAL,     // an IPv4 literal: used as it is
    HOST_NPLN,        // a name of the console maker's NPLN services: sent to the lobby
    HOST_VENDOR,      // any other name of the console maker or of the game's studio (telemetry, shop, news): refused
    HOST_OTHER,       // anything else (an ICE server the lobby names, say): the host's DNS
} HostKind;
HostKind hostmap_classify(const char *node);
const char *hostmap_kind_name(HostKind k);

#endif
