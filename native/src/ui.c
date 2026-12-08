// StarFoxMP's page in SpaceAnimalsRecomp's menu (extension "ui", sar_ui.h): what features.c and seat.c do from
// settings, shown and driven from the game. In the game: F1 (Insert; on a controller Guide, or Back and Start
// together) opens the runtime's menu; the page is the tab "StarFoxMP" after Mods, and Mods > StarFoxMP > Options.
//
//   Online      whether this game is signed in, online play on or off, friends by gamertag
//   Servers     the provider, the server in use, the server browser (ui_online.c)
//   Profile     the gamertag and its PIN on that server (ui_online.c)
//   Debug mode  the setting debug: the whole trace in starfoxmp.log, at once
//   Report a bug  the zip of logs (the mod core's online/bugreport.c) and the issue page it goes with
//   Updates     the version, the channel, a check, the updater
//   Community   the Discord invitation
//
// The page only reads copies (update_view, seat_status) and queues work on the online core's worker: a
// build never waits. On a runtime without the extension (an older table, or one that has no "ui") nothing is
// registered and the mod runs from its settings as before.
#include "sfmp.h"

#include "sar_ui.h"
#include "ui_online.h"

#include "online/bugreport.h"
#include "online/core.h"
#include "online/update.h"
#include "seatapi.h"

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

// ---- Online ---------------------------------------------------------------------------------------------------------
static char g_friend[SEATAPI_NAME_MAX + 1];
static Note g_friend_note;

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
        textf(b, SAR_UI_TONE_ERROR, "%s did not take the gamertag %s or its PIN: check the sign-in under Profile.", base, name);
        break;
    default:
        if (g_cfg.mode != SFMP_ONLINE)
            b->text(b, SAR_UI_TONE_DIM, "Online play is off: the game runs offline. Choosing a server (Servers) turns it on.");
        else
            textf(b, SAR_UI_TONE_WARN, "No account: the game uses a development token on the lobby %s:%u. Choose a server (Servers) "
                                       "and register a gamertag (Profile).", g_cfg.server, (unsigned)g_cfg.port);
    }
    int online = is("mode", "online");
    if (b->row_toggle(b, "online.mode", "Online play",
                      "The game's online services go to a StarFoxMP server. Takes effect at the next start.", &online))
        put("mode", online ? "online" : "trace");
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
            note(&g_friend_note, SAR_UI_TONE_WARN, "Friends need an account signed in on a server (Servers, then Profile).");
        }
    }
    if (seat_friend_result(line, sizeof line)) b->text(b, SAR_UI_TONE_NORMAL, line);
    else note_show(b, &g_friend_note);
}

static void online_build(const SarUiBuilder *b, void *user) {
    (void)user;
    online_account(b);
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
    invite_ui_closed();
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
        {"online", "Online", online_build},
        {"servers", "Servers", ui_servers_build},   // ui_online.c
        {"profile", "Profile", ui_profile_build},   // ui_online.c
        {"debug", "Debug mode", debug_build},
        {"bug", "Report a bug", bug_build},
        {"updates", "Updates", updates_build},
        {"community", "Community", community_build},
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
                              .subtitle = "Online play, servers, profile, friends", .page = PAGE};
        ui->home_item(ui->ctx, &home);
    }
    g_friend_note.text[0] = 0;
    ui_online_reset();
    ui->on_close(ui->ctx, on_close, NULL);
    g_ui = ui;
    sfmp_log("ui: StarFoxMP's page is in the menu (F1): %d sections, %s", n, tabbed ? "its own tab and Mods > StarFoxMP > Options"
                                                                                  : "Mods > StarFoxMP > Options");
    return 1;
}
