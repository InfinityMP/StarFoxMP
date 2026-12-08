// StarFoxMP > Servers and StarFoxMP > Profile: how the player sets online play up, in the model of MKWMP's Options >
// Servers and Options > Profile (its ui/page_servers.c and ui/page_profile.c).
//
//   Servers   the provider (who runs the servers: one today, a list), the server in use, an address typed, and the
//             servers the provider's directory lists, with each one's delay and players, nearest first
//   Profile   the gamertag on the server in use: register one (its PIN is shown once, there and then), or bring one
//             back with its PIN; check the sign-in, sign out, delete
//
// A build only copies state (servers_view, the online core's snapshot) and formats text; what the player asks for is
// queued in the mod core (online/servers.c, online/account.c, online/providers.c), whose worker does the rest and has
// the page built again. The PIN is shown by one line, right after a registration, until the player says they have it:
// it is in no log and no other text.
#include "ui_online.h"

#include "sfmp.h"

#include "online/account.h"
#include "online/core.h"
#include "online/providers.h"
#include "online/servers.h"
#include "seatapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void textf(const SarUiBuilder *b, uint32_t tone, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void textf(const SarUiBuilder *b, uint32_t tone, const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    b->text(b, tone, line);
}
static void disabled(const SarUiBuilder *b, int on) {
    if (b->disabled) b->disabled(b, on);
}
static int setting_is(const char *key, const char *value) {
    char v[64] = "";
    return g_api->setting_get && g_api->setting_get(key, v, sizeof v) && !strcmp(v, value);
}
// A text row with the on-screen keyboard's rule where the runtime has row_text2.
static int row_text(const SarUiBuilder *b, const char *id, const char *label, const char *hint, char *buf, int cap,
                    const SarUiTextRule *rule) {
    if (SAR_UI_HAS(b, SarUiBuilder, row_text2) && b->row_text2) return b->row_text2(b, id, label, hint, buf, cap, rule);
    return b->row_text(b, id, label, hint, buf, cap, rule ? rule->flags : 0);
}
// A question with one answer and Cancel: 0 still asked, 1 the answer, -1 not that. On a runtime without questions
// the page turns into it (a line, the answer's button, Cancel).
static int confirm(const SarUiBuilder *b, const char *id, const char *title, const char *text, const char *yes) {
    if (SAR_UI_HAS(b, SarUiBuilder, ask) && b->ask) {
        const char *const answers[] = {yes};
        int r = b->ask(b, id, title, text, answers, 1, SAR_UI_BUTTON_DANGER);
        return r == 1 ? 1 : r ? -1 : 0;
    }
    char cancel[80];
    snprintf(cancel, sizeof cancel, "%s.cancel", id);
    b->section(b, title);
    b->text(b, SAR_UI_TONE_WARN, text);
    if (b->button(b, id, yes, SAR_UI_BUTTON_DANGER)) return 1;
    return b->button(b, cancel, "Cancel", SAR_UI_BUTTON_NORMAL) ? -1 : 0;
}

// The game takes its account when it signs in: until then a change is this run's (seat.c seat_apply).
static const char kNextStart[] = "The game signed in already: this takes effect the next time it starts.";

// ---- Servers --------------------------------------------------------------------------------------------------------
enum { SAID_NONE, SAID_LOCKED, SAID_NO_SUCH, SAID_BAD, SAID_WORKER, SAID_ONLINE_ON };
static const char *const kSaid[] = {
    "",
    "Online play started with this setup: start the game again to change it.",
    "That server is not in the list any more.",
    "That address cannot be used.",
    "The mod's worker does not run: nothing can be asked now.",
    "Online play is on from the next start of the game.",
};

static struct {
    int limit;                 // rows shown now
    int said;                  // SAID_*
    char typed[256];           // the address field
    char directory[256];       // the directory field
    int directory_bad, directory_synced;   // synced: the field holds the setting (read on the worker, so not at once)
} P = {.limit = SERVERS_PAGE_SIZE};

static ServersView V;          // the copy a build works on: some tens of kilobytes, not on the UI thread's stack

static int said_of(int result) {
    return result == SERVERS_LOCKED ? SAID_LOCKED : result == SERVERS_NO_SUCH ? SAID_NO_SUCH
           : result == SERVERS_BAD_ADDRESS ? SAID_BAD : SAID_NONE;
}

// The player took a server: as in MKWMP, that is choosing to play online (no server: offline).
static void took(int result) {
    P.said = said_of(result);
    if (result != SERVERS_OK || setting_is("mode", "online")) return;
    if (g_api->setting_set) g_api->setting_set("mode", "online");
    P.said = SAID_ONLINE_ON;
}

// "In use · 23 ms · Europe · v1.2.0 · 3/16 playing"
static void row_words(const ServerRow *r, int closest, char *out, size_t cap) {
    char parts[5][96];
    int n = 0;
    out[0] = 0;
    if (closest) {
        if (r->online == 1 && r->latency_ms >= 0) snprintf(parts[n++], sizeof parts[0], "%d ms", r->latency_ms);
        else if (r->online == 0) snprintf(parts[n++], sizeof parts[0], "no answer");
        else snprintf(parts[n++], sizeof parts[0], "...");
    }
    if (r->region[0]) snprintf(parts[n++], sizeof parts[0], "%s", r->region);
    if (r->version[0]) snprintf(parts[n++], sizeof parts[0], "v%s", r->version);
    if (r->capacity > 0) {
        if (r->queued > 0) snprintf(parts[n++], sizeof parts[0], "%d/%d, %d in queue", r->seated, r->capacity, r->queued);
        else snprintf(parts[n++], sizeof parts[0], "%d/%d playing", r->seated, r->capacity);
    }
    size_t used = 0;
    for (int i = 0; i < n && used + 1 < cap; i++) {
        int w = snprintf(out + used, cap - used, "%s%s", i ? " \xC2\xB7 " : "", parts[i]);   // " · "
        if (w < 0 || (size_t)w >= cap - used) break;
        used += (size_t)w;
    }
}

static int server_row(const SarUiBuilder *b, const ServerRow *r, int closest) {
    static const char *const use[] = {"Use"};
    char words[400];
    row_words(r, closest, words, sizeof words);
    const char *title = r->name[0] ? r->name : r->host;
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        char second[520];
        snprintf(second, sizeof second, "%s%s%s", r->host, words[0] ? " \xC2\xB7 " : "", words);
        SarUiListItem it = {.size = sizeof it, .id = r->id, .title = title, .subtitle = second,
                            .detail = r->in_use ? "In use" : NULL,
                            .tone = r->in_use ? SAR_UI_TONE_OK : r->online == 0 ? SAR_UI_TONE_WARN : SAR_UI_TONE_DIM,
                            .actions = use, .n_actions = 1};
        return b->list_item2(b, &it);
    }
    char detail[440];
    snprintf(detail, sizeof detail, "%s%s%s", r->in_use ? "In use" : "", r->in_use && words[0] ? " \xC2\xB7 " : "", words);
    return b->list_item(b, r->id, title, detail, NULL, SAR_UI_BADGE_NONE, use, 1);
}

// The provider's servers: the one in use, an address typed, the directory's list.
static void servers_content(const SarUiBuilder *b, const OnlineProvider *provider) {
    static const char *const kTyped[] = {
        "", "Asking the server...", "This is a StarFoxMP server.", "That is not a server address.",
        "Nothing answered at that address.", "That address answered, but it is not a StarFoxMP server.",
        "This StarFoxMP server is too old to play on.",
    };
    static const char *const kNote[] = {
        "", "The list could not be read right now: the last good list is shown.", "The directory's answer was not a server list.",
        "The directory's list is too large.", "The list could not be saved on this device.",
    };
    char line[512], host[200];
    if (b->opened) {
        P.limit = SERVERS_PAGE_SIZE, P.said = SAID_NONE;
        P.typed[0] = 0;
        servers_check("");
        P.directory[0] = 0, P.directory_bad = P.directory_synced = 0;
        servers_refresh();      // the files, then the directory when there is one, then each server's delay
    } else {
        servers_poll();         // the delays again every few seconds while the list is on screen
    }
    servers_view(&V, P.limit);
    if (!P.directory_synced && V.loaded) snprintf(P.directory, sizeof P.directory, "%s", V.beholder), P.directory_synced = 1;

    account_server_host(V.selected, host, sizeof host);
    if (V.selected[0]) textf(b, SAR_UI_TONE_NORMAL, "Playing on: %s", host[0] ? host : V.selected);
    else b->text(b, SAR_UI_TONE_NORMAL, g_cfg.mode == SFMP_ONLINE ? "No server chosen." : "No server chosen: you play offline.");
    if (P.said) b->text(b, P.said == SAID_ONLINE_ON ? SAR_UI_TONE_INFO : SAR_UI_TONE_WARN, kSaid[P.said]);
    if (V.selected[0] && b->button(b, "srv.disconnect", "Disconnect", SAR_UI_BUTTON_NORMAL)) P.said = said_of(servers_disconnect());

    int closest = V.closest;
    if (b->row_toggle(b, "srv.closest", "Show closest to me",
                      "Measures the delay to each server to show the nearest first. Your location is never used.", &closest))
        servers_set_closest(closest);

    // an address of a server that is not listed: asked who it is before it can be used
    if (b->row_text(b, "srv.address", "Server address", "host:port or https://...", P.typed, (int)sizeof P.typed, 0)) {
        P.said = servers_check(P.typed) ? SAID_NONE : SAID_WORKER;
        servers_view(&V, P.limit);
    }
    if (V.typed_state > SERVERS_TYPED_NONE && V.typed_state <= SERVERS_TYPED_TOO_OLD) {
        uint32_t tone = V.typed_state == SERVERS_TYPED_OK ? SAR_UI_TONE_OK
                        : V.typed_state == SERVERS_TYPED_CHECKING ? SAR_UI_TONE_DIM : SAR_UI_TONE_WARN;
        if (V.typed_state == SERVERS_TYPED_CHECKING) b->busy(b, kTyped[V.typed_state]);
        else if (V.typed_state == SERVERS_TYPED_OK && V.typed_name[0])
            textf(b, tone, "%s: %s %d/%d playing.", V.typed_name, kTyped[V.typed_state], V.typed_seated, V.typed_seats);
        else b->text(b, tone, kTyped[V.typed_state]);
        if (V.typed_state == SERVERS_TYPED_OK && b->button(b, "srv.use_typed", "Use this server", SAR_UI_BUTTON_PRIMARY)) {
            took(servers_use_address(V.typed));
            if (P.said == SAID_NONE || P.said == SAID_ONLINE_ON) {
                P.typed[0] = 0;
                servers_check("");
            }
        }
    }

    // the servers the provider's directory lists
    b->section(b, "Listed servers");
    if (V.note > SERVERS_NOTE_NONE && V.note <= SERVERS_NOTE_SAVE) {
        snprintf(line, sizeof line, "%s%s%s", kNote[V.note], V.note_detail[0] ? " " : "", V.note_detail);
        b->text(b, SAR_UI_TONE_WARN, line);
    }
    if (V.busy) b->busy(b, "Looking for servers...");
    snprintf(line, sizeof line, "%s has no directory of its servers yet: type a server's address above, or a directory's below.",
             provider->name);
    const char *empty = V.state == SERVERS_OFF ? (V.beholder[0] ? "That directory cannot be asked. Type a server address instead." : line)
                        : V.state == SERVERS_LOADING ? "Looking for servers..."
                        : "No server is listed right now. Type an address instead.";
    b->list_begin(b, "srv.list", empty);
    for (int i = 0; i < V.nrows; i++) {
        const ServerRow *r = &V.rows[i];
        if (server_row(b, r, V.closest)) took(servers_use(r->id));
    }
    b->list_end(b);
    if (V.total > V.nrows) {
        textf(b, SAR_UI_TONE_DIM, "%d more servers", V.total - V.nrows);
        if (b->button(b, "srv.more", "Show more", SAR_UI_BUTTON_NORMAL)) P.limit += SERVERS_PAGE_SIZE;
    }
    if (V.beholder_ok && b->row_action(b, "srv.refresh", "Refresh the list", NULL, "Reads the directory's list again and measures the servers."))
        P.said = servers_refresh() ? SAID_NONE : SAID_WORKER;

    // the directory: the provider's, or the player's own
    if (b->row_text(b, "srv.directory", "Directory address", provider->directory && provider->directory[0] ? "empty: the provider's" : "https://...",
                    P.directory, (int)sizeof P.directory, 0)) {
        P.directory_bad = servers_set_beholder(P.directory) == SERVERS_BAD_ADDRESS;
        if (!P.directory_bad) servers_refresh();
        servers_view(&V, P.limit);
    }
    if (P.directory_bad || (V.beholder[0] && !V.beholder_ok))
        b->text(b, SAR_UI_TONE_WARN, "That address cannot be used: https, or http on this PC or the local network.");
    else
        textf(b, SAR_UI_TONE_DIM, "The small directory %s servers announce themselves to. Leave it as it is unless you run your own.",
              provider->name);
}

// The provider first (the setting provider; the first of the list when unset), then what belongs to it.
void ui_servers_build(const SarUiBuilder *b, void *user) {
    (void)user;
    const char *names[PROVIDERS_MAX];
    int n = providers_count(), index = providers_current();
    if (n <= 0 || index < 0) {
        b->section(b, "Servers");
        b->text(b, SAR_UI_TONE_DIM, "This build knows no provider of servers.");
        return;
    }
    for (int i = 0; i < n; i++) names[i] = providers_at(i)->name;
    const OnlineProvider *provider = providers_at(index);
    b->section(b, "Choose your provider");
    if (b->row_choice(b, "srv.provider", "Provider", provider->about ? provider->about : "Who runs the servers the game goes online on.",
                      names, n, &index)) {
        int r = providers_choose(index);
        P.said = r == PROVIDERS_LOCKED ? SAID_LOCKED : SAID_NONE;
        if (r == PROVIDERS_OK) {
            servers_refresh();   // the other provider's directory
            provider = providers_chosen();
        }
    }
    b->section(b, "Servers");
    servers_content(b, provider);
}

// ---- Profile --------------------------------------------------------------------------------------------------------
// How an action of the account's ended, as the page says it. {name}, {server}, {n} and {detail} are filled in.
static const char *result_text(int result, int op) {
    switch (result) {
    case ACCOUNT_REGISTERED: return "{name} is registered on {server}: a new gamertag was created.";
    case ACCOUNT_SIGNED_IN: return "Signed in as {name}.";
    case ACCOUNT_RESTORED: return "{name} had expired on the server: it is registered again with your PIN.";
    case ACCOUNT_PIN_KEPT: return "The server could not be asked right now. The PIN is kept and tried the next time you go online.";
    case ACCOUNT_DELETED: return "Profile deleted. Pick a gamertag to create a new one.";
    case ACCOUNT_SIGNED_OUT: return "Signed out on this device. The profile is still on the server.";
    case ACCOUNT_CONSENT_STORED: return "Your consent is stored on the server.";
    case ACCOUNT_CONSENT_HERE: return "Your consent is kept on this device.";
    case ACCOUNT_CONSENT_WITHDRAWN: return "Your consent is withdrawn.";
    case ACCOUNT_E_NAME_INVALID: return "3-16 letters, digits, - or _ (no spaces)";
    case ACCOUNT_E_PIN_INVALID: return "A PIN has 6 digits.";
    case ACCOUNT_E_NO_SERVER: return "Choose a server first (StarFoxMP > Servers).";
    case ACCOUNT_E_NO_ACCOUNT: return "Register your gamertag, or enter its 6-digit PIN.";
    case ACCOUNT_E_IN_GAME: return "Start the game again to change your profile.";
    case ACCOUNT_E_BUSY: return "Wait for the server's answer.";
    case ACCOUNT_E_NAME_TAKEN: return "That gamertag is registered. If it's yours, enter its PIN.";
    case ACCOUNT_E_NAME_RESERVED: return "That gamertag is set aside on this server. If it is yours, enter its PIN.";
    case ACCOUNT_E_EXPIRED_TAKEN: return "{name} expired on the server and someone else registered it: pick another gamertag.";
    case ACCOUNT_E_PIN_WRONG: return "Wrong PIN for this gamertag.";
    case ACCOUNT_E_NOT_REGISTERED: return "Register this gamertag first.";
    case ACCOUNT_E_BANNED: return "This server does not let this gamertag or this connection in (banned).";
    case ACCOUNT_E_RATE_LIMITED: return "Too many tries. Wait {n} min, then try again.";
    case ACCOUNT_E_NAME_IN_USE: return "This gamertag is online from somewhere else right now.";
    case ACCOUNT_E_PRIVACY_REQUIRED: return "This server asks you to accept its privacy policy first (below).";
    case ACCOUNT_E_PRIVACY_VERSION: return "The privacy policy changed: accept it again.";
    case ACCOUNT_E_SIGNED_OUT: return "The sign-in lapsed: try again.";
    case ACCOUNT_E_UNREACHABLE: return "The server did not answer: try again.";
    case ACCOUNT_E_BAD_ANSWER: return "The answer was not a StarFoxMP server's: check the server (StarFoxMP > Servers).";
    case ACCOUNT_E_SERVER: return "The server is in trouble right now: try again later.";
    case ACCOUNT_E_REFUSED: return "The server refused: {detail}";
    case ACCOUNT_E_NOT_SAVED:
        return op == ACCOUNT_OP_REGISTER ? "{name} is registered, but the settings could not be written: write this PIN down now."
                                         : "The settings could not be written: nothing was saved.";
    case ACCOUNT_E_CONSENT_NOT_STORED: return "The server could not store your answer: try again.";
    default: return "";   // ACCOUNT_NONE, ACCOUNT_SERVER_SET: the page says nothing
    }
}

static void fill(char *out, size_t cap, const char *tmpl, const char *name, const char *server, int n, const char *detail) {
    size_t k = 0;
    while (*tmpl && k + 1 < cap) {
        const char *with = NULL;
        char num[16];
        size_t skip = 0;
        if (!strncmp(tmpl, "{name}", 6)) with = name, skip = 6;
        else if (!strncmp(tmpl, "{server}", 8)) with = server, skip = 8;
        else if (!strncmp(tmpl, "{detail}", 8)) with = detail, skip = 8;
        else if (!strncmp(tmpl, "{n}", 3)) snprintf(num, sizeof num, "%d", n), with = num, skip = 3;
        if (!with) {
            out[k++] = *tmpl++;
            continue;
        }
        for (; *with && k + 1 < cap; with++) out[k++] = (unsigned char)*with >= 0x20 ? *with : ' ';   // a server's words: one line
        tmpl += skip;
    }
    out[k] = 0;
}

static uint32_t result_tone(int result) {
    if (account_failed(result))
        return result == ACCOUNT_E_NAME_TAKEN || result == ACCOUNT_E_NAME_RESERVED ? SAR_UI_TONE_WARN : SAR_UI_TONE_ERROR;
    if (result == ACCOUNT_PIN_KEPT) return SAR_UI_TONE_WARN;
    if (result == ACCOUNT_DELETED || result == ACCOUNT_SIGNED_OUT) return SAR_UI_TONE_INFO;
    return SAR_UI_TONE_OK;
}

// The form: the UI thread's.
enum { CONFIRM_NONE, CONFIRM_DELETE, CONFIRM_SIGN_OUT };
enum { LOCAL_NONE, LOCAL_NAME_RULE, LOCAL_PIN_RULE, LOCAL_BUSY };
static const char *const kLocal[] = {"", "3-16 letters, digits, - or _ (no spaces)", "A PIN has 6 digits.", "Wait for the server's answer."};

static struct {
    char name[SEATAPI_NAME_MAX + 1];    // the gamertag being typed
    char pin[SEATAPI_PIN_LEN + 1];      // the PIN being typed
    int have_pin;                       // "I already have a PIN for this gamertag"
    int editing;                        // "Use Another Gamertag": the entry form over an account that still exists
    int confirm;                        // CONFIRM_*
    int local;                          // LOCAL_*: a message of the form's own
    uint32_t seen;                      // acct.seq whose effects the form has taken
    uint32_t quiet;                     // acct.seq whose message is no longer shown (+1; 0: none)
} F;

static void form_clear(void) {
    memset(F.name, 0, sizeof F.name);
    memset(F.pin, 0, sizeof F.pin);
    F.have_pin = F.editing = F.confirm = F.local = 0;
}

static int same_name(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}

// An action was asked for: its message replaces whatever the page said; 0 queued means another one runs.
static void sent(int queued) { F.local = queued ? LOCAL_NONE : LOCAL_BUSY; }

// Whether this run of the game plays with the profile on screen (seat.c).
static void run_line(const SarUiBuilder *b, const char *name, const char *server) {
    char base[256], seated[SEATAPI_NAME_MAX + 1], line[200];
    if (g_cfg.mode != SFMP_ONLINE) {
        b->text(b, SAR_UI_TONE_DIM, "Online play is off: choose a server (StarFoxMP > Servers), then start the game again.");
        return;
    }
    int state = seat_status(base, sizeof base, seated, sizeof seated);
    int mine = state != SEAT_NONE && same_name(seated, name) && servers_same(base, server);
    if (!mine) {
        b->text(b, SAR_UI_TONE_DIM, kNextStart);
    } else if (state == SEAT_SEATED) {
        b->text(b, SAR_UI_TONE_OK, "This game is signed in with it.");
    } else if (state == SEAT_WAITING) {
        snprintf(line, sizeof line, "Signing in as %s...", seated);
        b->busy(b, line);
    } else {
        b->text(b, SAR_UI_TONE_ERROR, "The server did not let this game in with it. Check the sign-in below.");
    }
}

void ui_profile_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static const SarUiTextRule name_rule = {.size = sizeof name_rule, .flags = SAR_INPUT_NAME, .min_chars = 3,
                                            .max_chars = SEATAPI_NAME_MAX, .rule = "3 to 16 letters, digits, _ and -"};
    static const SarUiTextRule pin_rule = {.size = sizeof pin_rule, .flags = SAR_INPUT_PASSWORD | SAR_INPUT_DIGITS,
                                           .min_chars = SEATAPI_PIN_LEN, .max_chars = SEATAPI_PIN_LEN, .rule = "6 digits"};
    OnlineSnapshot s;
    online_core_snapshot(&s);
    const OnlineAccount *a = &s.acct;

    // the page shown anew: an empty form, and what the last action said is old news
    if (b->opened) {
        form_clear();
        F.seen = a->seq, F.quiet = a->seq + 1;
    }
    if (a->seq != F.seen) {   // an action ended since the last build (or the core started again: nothing is hushed)
        if (a->seq < F.seen) F.quiet = 0;
        F.seen = a->seq;
        F.confirm = 0, F.local = 0;
        if (!account_failed(a->result)) form_clear();
    }

    char host[200], text[400];
    account_server_host(s.server, host, sizeof host);
    int has_account = seatapi_name_ok(s.name) && s.has_pin;
    int busy = a->busy != 0;
    int said = a->seq && F.quiet != a->seq + 1 && result_text(a->result, a->op)[0];
    int minutes = a->retry_after > 0 ? (a->retry_after + 59) / 60 : 1;

    b->section(b, "Profile");
    if (!s.running) {
        b->text(b, SAR_UI_TONE_WARN, "The mod's worker does not run: the profile cannot be read.");
        return;
    }
    if (!s.account_read) {
        b->busy(b, "Reading your profile...");
        return;
    }
    const OnlineProvider *provider = providers_chosen();
    if (provider && providers_count() > 1) textf(b, SAR_UI_TONE_DIM, "Provider: %s", provider->name);

    if (has_account && !F.editing) {
        snprintf(text, sizeof text, a->checked ? "Registered on %s" : "On %s. The PIN has not been checked with the server yet.", host);
        SarUiIcon who = {SAR_UI_ICON_AVATAR, 0, s.name};   // a disc with the gamertag's first letter
        b->card(b, "profile.card", s.name, text, &who, a->checked ? SAR_UI_TONE_OK : SAR_UI_TONE_NORMAL);
        // one line about the profile, one about this run of the game
        if (F.local) b->text(b, SAR_UI_TONE_ERROR, kLocal[F.local]);
        else if (said) {
            fill(text, sizeof text, result_text(a->result, a->op), a->about, host, minutes, a->detail[0] ? a->detail : "-");
            b->text(b, result_tone(a->result), text);
        } else b->text(b, SAR_UI_TONE_DIM, "Its PIN is the key to this gamertag on another device.");
        if (busy) b->busy(b, "Asking the server...");
        else run_line(b, s.name, s.server);

        // the PIN, once: right after the registration, until the player has it
        char pin[SEATAPI_PIN_LEN + 1];
        if (a->pin_new && account_pin(pin)) {
            textf(b, SAR_UI_TONE_OK, "Your PIN: %s", pin);
            b->text(b, SAR_UI_TONE_WARN, "Write it down. It is the only key to this gamertag on another device, and the server keeps "
                                         "only a hash of it. It is not shown again.");
            if (b->button(b, "profile.pin_ok", "I Wrote It Down", SAR_UI_BUTTON_PRIMARY)) account_pin_seen();
        }
        memset(pin, 0, sizeof pin);

        disabled(b, busy);
        if (b->row_action(b, "profile.check", "Check Sign-In", a->checked ? "The server took this PIN" : "Not checked yet",
                          "Asks the server whether this gamertag and its PIN still hold. A profile the server removed after a month "
                          "unused is registered again with your PIN."))
            sent(account_check());
        int consent = s.consent;
        if (b->row_toggle(b, "profile.consent", "Accept the server's privacy policy",
                          "Friends need it: the server keeps your gamertag and your friends list.", &consent))
            sent(account_set_consent(consent, NULL));

        if (F.confirm == CONFIRM_DELETE || F.confirm == CONFIRM_SIGN_OUT) {
            int del = F.confirm == CONFIRM_DELETE;
            snprintf(text, sizeof text,
                     del ? "\"%s\" and its PIN will be removed from %s. Anyone can then register this gamertag there."
                         : "\"%s\" and its PIN will be forgotten on this device. The profile stays on %s: only its PIN brings it "
                           "back, so write the PIN down first.",
                     s.name, host);
            int r = confirm(b, del ? "profile.delete_yes" : "profile.sign_out_yes",
                            del ? "Delete your profile from the server?" : "Sign out on this device?", text, del ? "Delete" : "Sign Out");
            if (r == 1) sent(del ? account_delete() : account_sign_out());
            if (r) F.confirm = CONFIRM_NONE;
        } else {
            if (b->row_action(b, "profile.change", "Use Another Gamertag", NULL,
                              "A PIN belongs to one gamertag. Registering another gamertag replaces this one on this device.")) {
                form_clear();
                F.editing = 1;
                F.quiet = a->seq + 1;   // the entry form starts with its own words
            }
            if (b->button(b, "profile.sign_out", "Sign Out on This Device", SAR_UI_BUTTON_NORMAL)) F.confirm = CONFIRM_SIGN_OUT;
            b->section(b, "Delete");
            b->text(b, SAR_UI_TONE_DIM, "Removes the gamertag and its PIN from this server. Anyone can then register it.");
            if (b->button(b, "profile.delete", "Delete My Profile on This Server", SAR_UI_BUTTON_DANGER)) F.confirm = CONFIRM_DELETE;
        }
        disabled(b, 0);
        return;
    }

    // ---- no account yet, or another gamertag over the one there is
    // the server said the typed name is someone's (or its PIN was not that one): if it is the player's, its PIN goes here
    int taken = said && (a->result == ACCOUNT_E_NAME_TAKEN || a->result == ACCOUNT_E_NAME_RESERVED ||
                         a->result == ACCOUNT_E_PIN_WRONG || a->result == ACCOUNT_E_PIN_INVALID) &&
                F.name[0] && same_name(a->about, F.name);
    if (F.local) b->text(b, SAR_UI_TONE_ERROR, kLocal[F.local]);
    else if (said) {
        fill(text, sizeof text, result_text(a->result, a->op), a->about, host, minutes, a->detail[0] ? a->detail : "-");
        b->text(b, result_tone(a->result), text);
    } else if (!s.server[0]) b->text(b, SAR_UI_TONE_WARN, "Choose a server first (StarFoxMP > Servers).");
    else b->text(b, SAR_UI_TONE_NORMAL, "Register a gamertag to play. You'll get a 6-digit PIN.");
    if (s.server[0]) textf(b, SAR_UI_TONE_DIM, "It will be registered on %s.", host);
    if (busy) b->busy(b, "Asking the server...");

    disabled(b, busy);
    char typed[SEATAPI_NAME_MAX + 1];
    snprintf(typed, sizeof typed, "%s", F.name);
    if (row_text(b, "profile.name", "Gamertag", "3 to 16 letters, digits, _ or -", typed, (int)sizeof typed, &name_rule)) {
        size_t k = 0;   // no spaces; the cap keeps it at 16
        for (size_t i = 0; typed[i] && k < SEATAPI_NAME_MAX; i++)
            if (typed[i] != ' ' && typed[i] != '\t') F.name[k++] = typed[i];
        F.name[k] = 0;
        memset(F.pin, 0, sizeof F.pin);   // a PIN belongs to one name
        F.quiet = a->seq + 1;             // what was said was about the name before
        F.local = F.name[0] && !seatapi_name_ok(F.name) ? LOCAL_NAME_RULE : LOCAL_NONE;
        taken = 0;
    }
    if (taken || F.have_pin) {
        char digits[SEATAPI_PIN_LEN + 1];
        snprintf(digits, sizeof digits, "%s", F.pin);
        if (row_text(b, "profile.pin_entry", "PIN", "PIN (6 digits)", digits, (int)sizeof digits, &pin_rule)) {
            size_t k = 0;
            for (size_t i = 0; digits[i] && k < SEATAPI_PIN_LEN; i++)
                if (digits[i] >= '0' && digits[i] <= '9') F.pin[k++] = digits[i];
            F.pin[k] = 0;
            if (F.local == LOCAL_PIN_RULE) F.local = LOCAL_NONE;
        }
        memset(digits, 0, sizeof digits);
        if (b->button(b, "profile.use", "Use", SAR_UI_BUTTON_PRIMARY)) {
            if (!seatapi_name_ok(F.name)) F.local = LOCAL_NAME_RULE;
            else if (!seatapi_pin_ok(F.pin)) F.local = LOCAL_PIN_RULE;
            else {
                sent(account_use_pin(F.name, F.pin));
                memset(F.pin, 0, sizeof F.pin);
            }
        }
    } else if (b->button(b, "profile.register", "Register", SAR_UI_BUTTON_PRIMARY)) {
        if (!seatapi_name_ok(F.name)) F.local = LOCAL_NAME_RULE;
        else sent(account_register(F.name));
    }
    if (taken) b->text(b, SAR_UI_TONE_DIM, "Not yours? Type another name above.");
    else if (b->row_action(b, "profile.have_pin", F.have_pin ? "I have no PIN yet" : "I already have a PIN for this gamertag", NULL,
                           "A gamertag you registered before, here or on another device, comes back with its PIN.")) {
        F.have_pin = !F.have_pin;
        memset(F.pin, 0, sizeof F.pin);
    }
    if (has_account) {   // F.editing: the account is still there
        b->text(b, SAR_UI_TONE_DIM, "Nothing changes until you press Register or Use.");
        if (b->button(b, "profile.keep", "Keep My Gamertag", SAR_UI_BUTTON_NORMAL)) form_clear();
    }
    disabled(b, 0);
}

void ui_online_reset(void) {
    memset(&P, 0, sizeof P);
    P.limit = SERVERS_PAGE_SIZE;
    memset(&F, 0, sizeof F);
}
