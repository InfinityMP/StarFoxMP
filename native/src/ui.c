// StarFoxMP's page in SpaceAnimalsRecomp's menu (extension "ui", sar_ui.h): what features.c and seat.c do from
// settings, shown and driven from the game. In the game: F1 (Insert; on a controller Guide, or Back and Start
// together) opens the runtime's menu; the page is the tab "StarFoxMP" after Mods, and Mods > StarFoxMP > Options.
//
//   Online      the account's state, online play, the gamertag and its PIN, the server browser (the directory's list,
//               or an address typed), friends by gamertag
//   Debug mode  the setting debug: the whole trace in starfoxmp.log, at once
//   Report a bug  the zip of logs (common/online/bugreport.c) and the issue page it goes with
//   Updates     the version, the channel, a check, the updater
//   Community   the Discord invitation
//
// The page only reads copies (servers_view, update_view, seat_status) and queues work on the online core's worker: a
// build never waits. On a runtime without the extension (an older table, or one that has no "ui") nothing is
// registered and the mod runs from its settings as before.
#include "sfmp.h"

#include "sar_ui.h"

#include "common/online/bugreport.h"
#include "common/online/core.h"
#include "common/online/servers.h"
#include "common/online/update.h"
#include "common/seatapi.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define PAGE "options"   // the id the runtime's Mods tab opens

static const SarUiApi *g_ui;

typedef struct Note {
    uint32_t tone;
    char text[400];
} Note;

static void note(Note *n, uint32_t tone, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void note(Note *n, uint32_t tone, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(n->text, sizeof n->text, fmt, ap);
    va_end(ap);
    n->tone = tone;
}
static void note_show(const SarUiBuilder *b, const Note *n) {
    if (n->text[0]) b->text(b, n->tone, n->text);
}
static void textf(const SarUiBuilder *b, uint32_t tone, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void textf(const SarUiBuilder *b, uint32_t tone, const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    b->text(b, tone, line);
}

static int get(const char *key, char *out, size_t cap) {
    out[0] = 0;
    return g_api->setting_get && g_api->setting_get(key, out, cap) && out[0];
}
static int is(const char *key, const char *value) {
    char v[64];
    return get(key, v, sizeof v) && !strcmp(v, value);
}
static void put(const char *key, const char *value) {
    if (g_api->setting_set) g_api->setting_set(key, value);
}

// An address in the player's browser; where the runtime cannot, the address is at least in the log and a notice.
static int open_link(const char *url) {
    const SarUiApi *ui = g_ui;
    if (ui && SAR_UI_HAS(ui, SarUiApi, open_url) && ui->open_url) return ui->open_url(ui->ctx, url);
    sfmp_log("ui: open %s", url);
    if (g_api->notice) g_api->notice(url, 10);
    return 0;
}
static int copy_text(const char *text) {
    const SarUiApi *ui = g_ui;
    return ui && SAR_UI_HAS(ui, SarUiApi, clipboard_set) && ui->clipboard_set && ui->clipboard_set(ui->ctx, text);
}

// A list's item with a second line where the runtime has list_item2; the same return values.
static int item(const SarUiBuilder *b, const char *id, const char *title, const char *subtitle, const char *detail,
                uint32_t tone, const char *const *actions, int n_actions) {
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        SarUiListItem it = {.size = sizeof it, .id = id, .title = title, .detail = detail, .subtitle = subtitle,
                            .tone = tone, .actions = actions, .n_actions = n_actions};
        return b->list_item2(b, &it);
    }
    return b->list_item(b, id, title, detail, NULL, SAR_UI_BADGE_NONE, actions, n_actions);
}

// ---- Online ---------------------------------------------------------------------------------------------------------
static char g_tag[SEATAPI_NAME_MAX + 1], g_pin[SEATAPI_PIN_LEN + 1], g_addr[256], g_dir[256], g_friend[SEATAPI_NAME_MAX + 1];
static Note g_account_note, g_servers_note, g_friend_note;
static ServersView g_view;   // some tens of kilobytes: not on the UI thread's stack

// servers.c calls this on the worker right before it stores `server`: the seat server is the address the browser
// lists, so the account (seat.c) follows the choice. "" when the player disconnected.
static void server_selected(const char *base) { put("seat", base); }

static void server_use(int rc, const char *name) {
    if (rc == SERVERS_OK)
        note(&g_servers_note, SAR_UI_TONE_OK, "%s is selected: the game signs in there at the next start.", name);
    else if (rc == SERVERS_LOCKED)
        note(&g_servers_note, SAR_UI_TONE_WARN, "The server cannot change now (the game is online, or the mod's worker does not run).");
    else
        note(&g_servers_note, SAR_UI_TONE_WARN, "That server is not in the list any more.");
}

static void online_account(const SarUiBuilder *b) {
    char base[256], name[SEATAPI_NAME_MAX + 1], line[512];
    b->section(b, "Online");
    switch (seat_status(base, sizeof base, name, sizeof name)) {
    case SEAT_SEATED:
        textf(b, SAR_UI_TONE_OK, "Seated as %s on %s. Lobby: %s:%u.", name, base, g_cfg.server, (unsigned)g_cfg.port);
        break;
    case SEAT_WAITING:
        snprintf(line, sizeof line, "Signing in as %s on %s...", name, base);
        b->busy(b, line);
        break;
    case SEAT_REFUSED:
        textf(b, SAR_UI_TONE_ERROR, "%s did not take the gamertag %s or its PIN (mods/starfoxmp/starfoxmp.log says why).", base, name);
        break;
    default:
        if (g_cfg.mode != SFMP_ONLINE)
            b->text(b, SAR_UI_TONE_DIM, "Online play is off: the game runs offline.");
        else
            textf(b, SAR_UI_TONE_WARN, "No account: the game uses a development token on the lobby %s:%u. Pick a server and a gamertag below.",
                  g_cfg.server, (unsigned)g_cfg.port);
    }
    int online = is("mode", "online");
    if (b->row_toggle(b, "online.mode", "Online play",
                      "The game's online services go to a StarFoxMP server. Takes effect at the next start.", &online))
        put("mode", online ? "online" : "trace");

    static const SarUiTextRule tag_rule = {.size = sizeof tag_rule, .flags = SAR_INPUT_NAME, .min_chars = 3,
                                           .max_chars = SEATAPI_NAME_MAX, .rule = "3 to 16 letters, digits, _ and -"};
    static const SarUiTextRule pin_rule = {.size = sizeof pin_rule, .flags = SAR_INPUT_PASSWORD | SAR_INPUT_DIGITS,
                                           .max_chars = SEATAPI_PIN_LEN, .rule = "6 digits"};
    int has2 = SAR_UI_HAS(b, SarUiBuilder, row_text2) && b->row_text2;
    if (has2 ? b->row_text2(b, "online.tag", "Gamertag", "3 to 16 letters, digits, _ or -", g_tag, sizeof g_tag, &tag_rule)
             : b->row_text(b, "online.tag", "Gamertag", "3 to 16 letters, digits, _ or -", g_tag, sizeof g_tag, SAR_INPUT_NAME)) {
        char old[SEATAPI_NAME_MAX + 1];
        get("pin_name", old, sizeof old);
        if (!seatapi_name_ok(g_tag)) {
            note(&g_account_note, SAR_UI_TONE_WARN, "A gamertag is 3 to 16 letters, digits, _ or -.");
        } else if (strcmp(old, g_tag)) {
            put("pin_name", g_tag);
            put("pin", "");   // the stored PIN was the other gamertag's
            g_pin[0] = 0;
            note(&g_account_note, SAR_UI_TONE_INFO,
                 "%s is registered at the next start and its PIN shown once. A gamertag you already own: enter its PIN.", g_tag);
        }
    }
    if (has2 ? b->row_text2(b, "online.pin", "PIN", "6 digits; empty for a new gamertag", g_pin, sizeof g_pin, &pin_rule)
             : b->row_text(b, "online.pin", "PIN", "6 digits; empty for a new gamertag", g_pin, sizeof g_pin,
                           SAR_INPUT_PASSWORD | SAR_INPUT_DIGITS)) {
        if (g_pin[0] && !seatapi_pin_ok(g_pin)) {
            note(&g_account_note, SAR_UI_TONE_WARN, "A PIN is 6 digits.");
        } else {
            put("pin", g_pin);
            note(&g_account_note, SAR_UI_TONE_INFO, "The PIN is used at the next start.");
        }
    }
    int consent = is("consent18", "1");
    if (b->row_toggle(b, "online.consent", "Accept the server's privacy policy",
                      "Friends need it: the seat server keeps your gamertag and your friends list.", &consent))
        put("consent18", consent ? "1" : "0");
    note_show(b, &g_account_note);
}

static void online_servers(const SarUiBuilder *b) {
    static const char *const use[] = {"Use"};
    char seat[256], base[256], name[SEATAPI_NAME_MAX + 1], line[512];
    ServersView *v = &g_view;
    servers_view(v, 20);
    if (!get("seat", seat, sizeof seat)) {
        seat_status(base, sizeof base, name, sizeof name);
        snprintf(seat, sizeof seat, "%s", base);
    }
    b->section(b, "Servers");
    if (!v->beholder_ok)
        b->text(b, SAR_UI_TONE_WARN, "The directory's address may not be asked (https, or http on this PC or a private network).");
    else
        textf(b, SAR_UI_TONE_DIM, "Directory: %s", v->beholder[0] ? v->beholder : SERVERS_DEFAULT_BEHOLDER " (the default)");
    if (b->button(b, "servers.refresh", "Refresh the list", SAR_UI_BUTTON_NORMAL)) {
        g_servers_note.text[0] = 0;
        if (!servers_refresh()) note(&g_servers_note, SAR_UI_TONE_WARN, "The list cannot be read now (the mod's worker does not run).");
    }
    if (v->busy) b->busy(b, "Asking the directory and its servers...");
    if (v->state == SERVERS_FAILED)
        textf(b, SAR_UI_TONE_WARN, "The directory did not answer%s%s.", v->note_detail[0] ? ": " : "", v->note_detail);
    else if (v->state == SERVERS_CACHED)
        b->text(b, SAR_UI_TONE_DIM, "The directory did not answer: this is the last list it gave.");
    b->list_begin(b, "servers", "No server listed. Refresh the list, or type a server's address below.");
    for (int i = 0; i < v->nrows; i++) {
        const ServerRow *r = &v->rows[i];
        char detail[48] = "";
        int mine = r->in_use || (seat[0] && servers_same(seat, r->host));
        if (mine) snprintf(detail, sizeof detail, "Selected");
        else if (r->latency_ms >= 0) snprintf(detail, sizeof detail, "%d ms", r->latency_ms);
        else if (r->online == 0) snprintf(detail, sizeof detail, "No answer");
        snprintf(line, sizeof line, "%s%s%s, %d of %d playing", r->host, r->region[0] ? ", " : "", r->region, r->seated, r->capacity);
        int pressed = item(b, r->id, r->name[0] ? r->name : r->host, line, detail,
                           mine ? SAR_UI_TONE_OK : r->online == 0 ? SAR_UI_TONE_WARN : SAR_UI_TONE_DIM, use, 1);
        if (pressed) server_use(servers_use(r->id), r->name[0] ? r->name : r->host);
    }
    b->list_end(b);

    b->row_text(b, "servers.addr", "Server address", "http://127.0.0.1:7000", g_addr, sizeof g_addr, 0);
    if (b->button(b, "servers.check", "Check this server", SAR_UI_BUTTON_NORMAL)) {
        g_servers_note.text[0] = 0;
        if (g_addr[0]) servers_check(g_addr);   // the answer is the view's typed_state, below
        else note(&g_servers_note, SAR_UI_TONE_WARN, "Type a server's address first: http(s)://host:port.");
    }
    switch (v->typed_state) {
    case SERVERS_TYPED_CHECKING:
        b->busy(b, "Asking the server...");
        break;
    case SERVERS_TYPED_OK:
        textf(b, SAR_UI_TONE_OK, "%s answers at %s: %d of %d seats taken.", v->typed_name[0] ? v->typed_name : "A StarFoxMP server",
              v->typed, v->typed_seated, v->typed_seats);
        if (b->button(b, "servers.use", "Use this server", SAR_UI_BUTTON_PRIMARY))
            server_use(servers_use_address(v->typed), v->typed_name[0] ? v->typed_name : v->typed);
        break;
    case SERVERS_TYPED_INVALID:
        b->text(b, SAR_UI_TONE_WARN, "That is no server address: http(s)://host:port.");
        break;
    case SERVERS_TYPED_UNREACHABLE:
        textf(b, SAR_UI_TONE_WARN, "%s did not answer.", v->typed);
        break;
    case SERVERS_TYPED_NOT_SFMP:
        textf(b, SAR_UI_TONE_WARN, "%s is no StarFoxMP server.", v->typed);
        break;
    case SERVERS_TYPED_TOO_OLD:
        textf(b, SAR_UI_TONE_WARN, "%s is a server too old for this mod.", v->typed);
        break;
    default:
        break;
    }
    if (b->row_text(b, "servers.dir", "Directory", SERVERS_DEFAULT_BEHOLDER, g_dir, sizeof g_dir, 0)) {
        if (servers_set_beholder(g_dir) != SERVERS_OK)
            note(&g_servers_note, SAR_UI_TONE_WARN, "That directory may not be asked (https, or http on this PC or a private network).");
        else if (g_dir[0])
            servers_refresh();
    }
    note_show(b, &g_servers_note);
}

static void online_friends(const SarUiBuilder *b) {
    char line[256];
    b->section(b, "Friends");
    b->row_text(b, "friend.name", "A friend's gamertag", "3 to 16 letters, digits, _ or -", g_friend, sizeof g_friend, SAR_INPUT_NAME);
    if (b->button(b, "friend.add", "Add friend", SAR_UI_BUTTON_NORMAL)) {
        if (!seatapi_name_ok(g_friend)) {
            note(&g_friend_note, SAR_UI_TONE_WARN, "A gamertag is 3 to 16 letters, digits, _ or -.");
        } else if (seat_friend_add(g_friend)) {
            note(&g_friend_note, SAR_UI_TONE_INFO, "Asking %s (a request of theirs is accepted)...", g_friend);
            g_friend[0] = 0;
        } else {
            note(&g_friend_note, SAR_UI_TONE_WARN, "Friends need an account signed in on a server (above).");
        }
    }
    if (seat_friend_result(line, sizeof line)) b->text(b, SAR_UI_TONE_NORMAL, line);
    else note_show(b, &g_friend_note);
}

static void online_build(const SarUiBuilder *b, void *user) {
    (void)user;
    if (b->opened) {
        get("pin_name", g_tag, sizeof g_tag);
        get("pin", g_pin, sizeof g_pin);
        get("beholder", g_dir, sizeof g_dir);
        // The list is the file's until the player asks (Refresh): only a directory they named is read by itself.
        if (g_dir[0]) servers_refresh();
        else servers_load();
    }
    online_account(b);
    online_servers(b);
    online_friends(b);
}

// ---- Debug mode -----------------------------------------------------------------------------------------------------
static void debug_build(const SarUiBuilder *b, void *user) {
    (void)user;
    int on = features_debug_mode();
    b->section(b, "Debug mode");
    if (b->row_toggle(b, "debug.on", "Debug mode",
                      "Every traced call of the game's network code goes to mods/starfoxmp/starfoxmp.log.", &on))
        features_debug_set(on);
    b->text(b, SAR_UI_TONE_DIM,
            on ? "On: the whole trace is written to mods/starfoxmp/starfoxmp.log. It took effect at once and stays on at the next start."
               : "Off: the log keeps the first calls of each kind only. Turning it on takes effect at once, no restart.");
    if (g_cfg.verbose && !on) b->text(b, SAR_UI_TONE_DIM, "The setting verbose (or SFMP_VERBOSE) keeps the whole trace on.");
}

// ---- Report a bug ---------------------------------------------------------------------------------------------------
enum { BUG_IDLE, BUG_RUNNING, BUG_DONE };
static atomic_int g_bug;
static BugReportOut g_bug_out;   // the worker's while RUNNING, the page's once DONE

static void bug_job(void *arg) {
    (void)arg;
    features_bug_report(&g_bug_out);
    atomic_store(&g_bug, BUG_DONE);
    const SarUiApi *ui = g_ui;
    if (ui) ui->invalidate(ui->ctx);
}

static void bug_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static Note said;
    b->section(b, "Report a bug");
    b->text(b, SAR_UI_TONE_NORMAL,
            "Saves one zip with this session's logs and settings (the PIN and the ticket are overwritten) on the Desktop, "
            "for a GitHub issue. Nothing is sent: you attach the zip yourself.");
    int state = atomic_load(&g_bug);
    if (state == BUG_RUNNING) {
        b->busy(b, "Collecting the logs...");
        return;
    }
    if (b->button(b, "bug.make", state == BUG_DONE ? "Create another report" : "Create the bug report", SAR_UI_BUTTON_PRIMARY)) {
        said.text[0] = 0;
        atomic_store(&g_bug, BUG_RUNNING);
        if (!online_core_post(bug_job, NULL)) {
            atomic_store(&g_bug, state);
            note(&said, SAR_UI_TONE_ERROR, "The report could not start (the mod's worker does not run).");
        }
        return;
    }
    note_show(b, &said);
    if (state != BUG_DONE) return;
    const BugReportOut *o = &g_bug_out;
    if (o->ok) {
        const char *s = strrchr(o->zip, '/'), *w = strrchr(o->zip, '\\'), *file = s > w ? s : w;
        textf(b, SAR_UI_TONE_OK, "Saved %s (%d files%s).", file ? file + 1 : o->zip, o->files, o->on_desktop ? ", on the Desktop" : "");
        b->text(b, SAR_UI_TONE_DIM, o->zip);
        if (b->row_action(b, "bug.copy", "Copy the zip's path", NULL, "Puts the file's path on the clipboard.")) copy_text(o->zip);
    } else {
        textf(b, SAR_UI_TONE_ERROR, "The zip was not saved: %s.", o->why[0] ? o->why : "no reason given");
    }
    if (b->row_action(b, "bug.issue", "Open the issue page", "GitHub",
                      "The new-issue form, with the versions filled in: say what happened and attach the zip."))
        open_link(o->url);
}

// ---- Updates --------------------------------------------------------------------------------------------------------
static void updates_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static const char *const channels[] = {"Stable", "Alpha (release candidates too)"};
    static const char *const modes[] = {"Off", "Tell me", "Install when the game closes"};
    static const char *const mode_values[] = {"off", "check", "install"};
    static const char *const install[] = {"Install and close the game"};
    static int asking;
    static UpdateView v;
    if (b->opened) features_updates_begin(), asking = 0;
    update_view(&v);
    b->section(b, "Updates");
    textf(b, SAR_UI_TONE_NORMAL, "StarFoxMP %s", v.current[0] ? v.current : SFMP_VERSION);
    int mode = is("update", "off") ? 0 : is("update", "install") ? 2 : 1;
    if (b->row_choice(b, "update.mode", "At each start", "Whether the mod looks for a newer release when the game starts.", modes, 3, &mode) &&
        mode >= 0 && mode < 3)
        put("update", mode_values[mode]);
    int channel = v.alpha != 0;
    if (b->row_choice(b, "update.channel", "Channel", "Alpha also takes release candidates.", channels, 2, &channel))
        update_set_alpha(channel == 1);
    if (b->button(b, "update.check", "Check now", SAR_UI_BUTTON_NORMAL)) update_check();
    if (v.checking) {
        b->busy(b, "Asking for the releases...");
        return;
    }
    switch (v.state) {
    case UPDATE_DEV:
        b->text(b, SAR_UI_TONE_DIM, "A development build: no release to compare it with.");
        break;
    case UPDATE_CURRENT:
        b->text(b, SAR_UI_TONE_OK, "Up to date.");
        break;
    case UPDATE_AVAILABLE:
        textf(b, SAR_UI_TONE_INFO, "StarFoxMP %s is available.", v.latest);
        if (v.notes[0]) b->text(b, SAR_UI_TONE_DIM, v.notes);
        if (!v.can_install) {
            b->text(b, SAR_UI_TONE_DIM, v.has_package ? "The updater is not in the mod's folder: install the release by hand."
                                                      : "That release has no package the updater takes: install it by hand.");
        } else if (b->button(b, "update.install", "Install", SAR_UI_BUTTON_PRIMARY)) {
            if (SAR_UI_HAS(b, SarUiBuilder, ask) && b->ask) asking = 1;
            else update_install();
        }
        break;
    case UPDATE_FAILED:
        textf(b, SAR_UI_TONE_WARN, "The releases could not be read: %s.", v.error[0] ? v.error : "no answer");
        break;
    case UPDATE_STARTED:
        textf(b, SAR_UI_TONE_INFO, "The updater runs: %s is installed when the game has closed.", v.latest);
        break;
    case UPDATE_INSTALLED:
        textf(b, SAR_UI_TONE_OK, "%s is installed: the next start runs it.", v.latest);
        break;
    default:
        b->text(b, SAR_UI_TONE_DIM, "Not checked yet.");
    }
    if (v.error[0] && v.state != UPDATE_FAILED) b->text(b, SAR_UI_TONE_WARN, v.error);
    if (v.checked_at) {
        long long ago = ((long long)time(NULL) - (long long)v.checked_at) / 60;
        if (ago < 1) b->text(b, SAR_UI_TONE_DIM, "Checked just now.");
        else textf(b, SAR_UI_TONE_DIM, "Checked %lld min ago.", ago);
    }
    if (v.online_blocked)
        textf(b, SAR_UI_TONE_WARN, "%s lets only StarFoxMP %s or newer online.", v.min_server, v.min_version);
    if (asking && v.state == UPDATE_AVAILABLE) {
        char text[200];
        snprintf(text, sizeof text, "The game closes now, StarFoxMP %s is installed, and the game starts again.", v.latest);
        int r = b->ask(b, "update.confirm", "Install the update?", text, install, 1, SAR_UI_BUTTON_PRIMARY);
        if (r) asking = 0;
        if (r == 1) update_install();
    }
}

// ---- Community ------------------------------------------------------------------------------------------------------
static void community_build(const SarUiBuilder *b, void *user) {
    (void)user;
    const char *invite = features_discord();
    b->section(b, "Community");
    if (!invite[0]) {
        b->text(b, SAR_UI_TONE_DIM, "No invitation in this build.");
        return;
    }
    if (b->card(b, "community.discord", "Join StarFoxMP's Discord",
                "Find players, ask for help and follow the releases. Opens the invitation in your browser.", NULL, SAR_UI_TONE_INFO))
        open_link(invite);
    b->text(b, SAR_UI_TONE_DIM, invite);
    if (b->row_action(b, "community.copy", "Copy the invitation", NULL, "Puts the address on the clipboard.")) copy_text(invite);
}

// ---- the first start's question -------------------------------------------------------------------------------------
static void discord_answer(void *user, const char *id, int32_t answer) {
    (void)user, (void)id;
    if (answer == 0) open_link(features_discord());
}

int ui_discord_ask(const char *url) {
    static const char *const answers[] = {"Join the Discord"};
    const SarUiApi *ui = g_ui;
    if (!ui || !url || !url[0] || !SAR_UI_HAS(ui, SarUiApi, ask) || !ui->ask) return 0;
    SarUiAsk q = {.size = sizeof q, .style = SAR_UI_BUTTON_PRIMARY, .id = "discord", .title = "Welcome to StarFoxMP",
                  .text = "Players, help and news are on StarFoxMP's Discord. The invitation stays under StarFoxMP > Community.",
                  .answers = answers, .n_answers = 1, .answer = discord_answer};
    return ui->ask(ui->ctx, &q);
}

// ---- registration ---------------------------------------------------------------------------------------------------
static void on_close(void *user) {
    (void)user;
    g_ui = NULL;   // the registrations are gone; a job that ends later tells nobody
}

// The entries of the first runtime with the header: a table that ends before them, or lacks one, is not used.
static int table_ok(const SarUiApi *ui) {
    return ui && ui->version >= SAR_UI_VERSION && ui->size >= offsetof(SarUiApi, on_close) + sizeof ui->on_close && ui->page &&
           ui->nav_item && ui->tab && ui->invalidate && ui->on_close;
}

int ui_start(void) {
    static const struct {
        const char *id, *label;
        SarUiBuildFn build;
    } entries[] = {
        {"online", "Online", online_build},       {"debug", "Debug mode", debug_build}, {"bug", "Report a bug", bug_build},
        {"updates", "Updates", updates_build},    {"community", "Community", community_build},
    };
    g_ui = NULL;
    const SarUiApi *ui = sar_ui_get(g_api);
    if (!table_ok(ui)) {
        sfmp_log("ui: this runtime has no \"ui\" extension: StarFoxMP runs from its settings (mod-settings/starfoxmp.ini)");
        return 0;
    }
    SarUiPage page = {.size = sizeof page, .layout = SAR_UI_LAYOUT_SIDEBAR_CONTENT, .id = PAGE, .title = "StarFoxMP",
                      .start_entry = "online"};
    if (!ui->page(ui->ctx, &page)) {
        sfmp_log("ui: the runtime refused StarFoxMP's page");
        return 0;
    }
    int n = 0;
    for (size_t i = 0; i < sizeof entries / sizeof entries[0]; i++) {
        SarUiNavItem e = {.size = sizeof e, .page = PAGE, .id = entries[i].id, .label = entries[i].label, .order = (int32_t)i,
                          .build = entries[i].build};
        n += ui->nav_item(ui->ctx, &e) != 0;
    }
    SarUiTab tab = {.size = sizeof tab, .where = SAR_UI_TAB_OVERLAY, .id = "starfoxmp", .title = "StarFoxMP", .page = PAGE};
    int tabbed = ui->tab(ui->ctx, &tab);
    if (ui->home_item) {   // the start screen's dock, once it loads plugins; the game's menu shows none
        SarUiHomeItem home = {.size = sizeof home, .kind = SAR_UI_HOME_DOCK, .id = "starfoxmp", .title = "StarFoxMP",
                              .subtitle = "Online play, servers, friends", .page = PAGE};
        ui->home_item(ui->ctx, &home);
    }
    g_account_note.text[0] = g_servers_note.text[0] = g_friend_note.text[0] = 0;
    servers_on_selected = server_selected;
    ui->on_close(ui->ctx, on_close, NULL);
    g_ui = ui;
    sfmp_log("ui: StarFoxMP's page is in the menu (F1): %d sections, %s", n, tabbed ? "its own tab and Mods > StarFoxMP > Options"
                                                                                  : "Mods > StarFoxMP > Options");
    return 1;
}
