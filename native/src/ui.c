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
#include "ui_text.h"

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

// A line the page keeps showing, worded when it is set (ui_text.h's SAY, kept).
#define NOTE(n, tone_, ...) (sfmp_trf(b, (n)->text, sizeof (n)->text, __VA_ARGS__, NULL), (void)((n)->tone = (tone_)))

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
    char base[256], name[SEATAPI_NAME_MAX + 1], line[512], lobby[300];
    snprintf(lobby, sizeof lobby, "%s:%u", g_cfg.server, (unsigned)g_cfg.port);
    b->section(b, T(K("sfmp.nav.online", "Online")));
    switch (seat_status(base, sizeof base, name, sizeof name)) {
    case SEAT_SEATED:
        SAY(SAR_UI_TONE_OK, K("sfmp.online.seated", "Seated as {name} on {server}. Lobby: {lobby}."), "name", name, "server", base,
            "lobby", lobby);
        break;
    case SEAT_WAITING:
        sfmp_trf(b, line, sizeof line, K("sfmp.online.signing_in", "Signing in as {name} on {server}..."), "name", name, "server", base,
                 NULL);
        b->busy(b, line);
        break;
    case SEAT_REFUSED:
        SAY(SAR_UI_TONE_ERROR, K("sfmp.online.refused", "{server} did not take the gamertag {name} or its PIN: check the sign-in under Profile."),
            "server", base, "name", name);
        break;
    default:
        if (g_cfg.mode != SFMP_ONLINE)
            b->text(b, SAR_UI_TONE_DIM,
                    T(K("sfmp.online.off", "Online play is off: the game runs offline. Choosing a server (Servers) turns it on.")));
        else
            SAY(SAR_UI_TONE_WARN, K("sfmp.online.no_account", "No account: the game uses a development token on the lobby {lobby}. Choose a "
                                                              "server (Servers) and register a gamertag (Profile)."),
                "lobby", lobby);
    }
    int online = is("mode", "online");
    if (b->row_toggle(b, "online.mode", T(K("sfmp.online.play", "Online play")),
                      T(K("sfmp.online.play_desc", "The game's online services go to a StarFoxMP server. Takes effect at the next start.")),
                      &online))
        put("mode", online ? "online" : "trace");
}

static void online_friends(const SarUiBuilder *b) {
    char line[256];
    b->section(b, T(K("sfmp.friends.title", "Friends")));
    b->row_text(b, "friend.name", T(K("sfmp.friends.tag", "A friend's gamertag")),
                T(K("sfmp.tag.hint", "3 to 16 letters, digits, _ or -")), g_friend, sizeof g_friend, SAR_INPUT_NAME);
    if (b->button(b, "friend.add", T(K("sfmp.friends.add", "Add friend")), SAR_UI_BUTTON_NORMAL)) {
        if (!seatapi_name_ok(g_friend)) {
            NOTE(&g_friend_note, SAR_UI_TONE_WARN, K("sfmp.tag.rule", "A gamertag is 3 to 16 letters, digits, _ or -."));
        } else if (seat_friend_add(g_friend)) {
            NOTE(&g_friend_note, SAR_UI_TONE_INFO, K("sfmp.friends.asking", "Asking {name} (a request of theirs is accepted)..."), "name",
                 g_friend);
            g_friend[0] = 0;
        } else {
            NOTE(&g_friend_note, SAR_UI_TONE_WARN,
                 K("sfmp.friends.need_account", "Friends need an account signed in on a server (Servers, then Profile)."));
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
    b->section(b, T(K("sfmp.nav.debug", "Debug mode")));
    if (b->row_toggle(b, "debug.on", T(K("sfmp.nav.debug", "Debug mode")),
                      T(K("sfmp.debug.desc", "Every traced call of the game's network code goes to mods/starfoxmp/starfoxmp.log.")), &on))
        features_debug_set(on);
    b->text(b, SAR_UI_TONE_DIM,
            on ? T(K("sfmp.debug.on", "On: the whole trace is written to mods/starfoxmp/starfoxmp.log. It took effect at once and stays "
                                      "on at the next start."))
               : T(K("sfmp.debug.off", "Off: the log keeps the first calls of each kind only. Turning it on takes effect at once, no "
                                       "restart.")));
    if (g_cfg.verbose && !on)
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.debug.verbose", "The setting verbose (or SFMP_VERBOSE) keeps the whole trace on.")));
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
    b->section(b, T(K("sfmp.nav.bug", "Report a bug")));
    b->text(b, SAR_UI_TONE_NORMAL,
            T(K("sfmp.bug.about", "Saves one zip with this session's logs and settings (the PIN and the ticket are overwritten) on the "
                                  "Desktop, for a GitHub issue. Nothing is sent: you attach the zip yourself.")));
    int state = atomic_load(&g_bug);
    if (state == BUG_RUNNING) {
        b->busy(b, T(K("sfmp.bug.collecting", "Collecting the logs...")));
        return;
    }
    if (b->button(b, "bug.make", state == BUG_DONE ? T(K("sfmp.bug.again", "Create another report"))
                                                   : T(K("sfmp.bug.create", "Create the bug report")),
                  SAR_UI_BUTTON_PRIMARY)) {
        said.text[0] = 0;
        atomic_store(&g_bug, BUG_RUNNING);
        if (!online_core_post(bug_job, NULL)) {
            atomic_store(&g_bug, state);
            NOTE(&said, SAR_UI_TONE_ERROR, K("sfmp.bug.no_worker", "The report could not start (the mod's worker does not run)."));
        }
        return;
    }
    note_show(b, &said);
    if (state != BUG_DONE) return;
    const BugReportOut *o = &g_bug_out;
    if (o->ok) {
        const char *s = strrchr(o->zip, '/'), *w = strrchr(o->zip, '\\'), *file = s > w ? s : w;
        char files[16];
        file = file ? file + 1 : o->zip;
        sfmp_num(files, sizeof files, o->files);
        if (o->on_desktop)
            SAY(SAR_UI_TONE_OK, K("sfmp.bug.saved_desktop", "Saved {file} ({n} files, on the Desktop)."), "file", file, "n", files);
        else
            SAY(SAR_UI_TONE_OK, K("sfmp.bug.saved", "Saved {file} ({n} files)."), "file", file, "n", files);
        b->text(b, SAR_UI_TONE_DIM, o->zip);
        if (b->row_action(b, "bug.copy", T(K("sfmp.bug.copy", "Copy the zip's path")), NULL,
                          T(K("sfmp.bug.copy_desc", "Puts the file's path on the clipboard."))))
            copy_text(o->zip);
    } else {
        SAY(SAR_UI_TONE_ERROR, K("sfmp.bug.not_saved", "The zip was not saved: {why}."), "why",
            o->why[0] ? o->why : T(K("sfmp.bug.no_reason", "no reason given")));
    }
    if (b->row_action(b, "bug.issue", T(K("sfmp.bug.issue", "Open the issue page")), "GitHub",
                      T(K("sfmp.bug.issue_desc", "The new-issue form, with the versions filled in: say what happened and attach the zip."))))
        open_link(o->url);
}

// ---- Updates --------------------------------------------------------------------------------------------------------
static void updates_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static const char *const mode_values[] = {"off", "check", "install"};
    const char *const channels[] = {T(K("sfmp.update.stable", "Stable")), T(K("sfmp.update.alpha", "Alpha (release candidates too)"))};
    const char *const modes[] = {T(K("sfmp.update.mode_off", "Off")), T(K("sfmp.update.mode_tell", "Tell me")),
                                 T(K("sfmp.update.mode_install", "Install when the game closes"))};
    const char *const install[] = {T(K("sfmp.update.install_close", "Install and close the game"))};
    static int asking;
    static UpdateView v;
    if (b->opened) features_updates_begin(), asking = 0;
    update_view(&v);
    b->section(b, T(K("sfmp.nav.updates", "Updates")));
    textf(b, SAR_UI_TONE_NORMAL, "StarFoxMP %s", v.current[0] ? v.current : SFMP_VERSION);
    int mode = is("update", "off") ? 0 : is("update", "install") ? 2 : 1;
    if (b->row_choice(b, "update.mode", T(K("sfmp.update.at_start", "At each start")),
                      T(K("sfmp.update.at_start_desc", "Whether the mod looks for a newer release when the game starts.")), modes, 3,
                      &mode) &&
        mode >= 0 && mode < 3)
        put("update", mode_values[mode]);
    int channel = v.alpha != 0;
    if (b->row_choice(b, "update.channel", T(K("sfmp.update.channel", "Channel")),
                      T(K("sfmp.update.channel_desc", "Alpha also takes release candidates.")), channels, 2, &channel))
        update_set_alpha(channel == 1);
    if (b->button(b, "update.check", T(K("sfmp.update.check", "Check now")), SAR_UI_BUTTON_NORMAL)) update_check();
    if (v.checking) {
        b->busy(b, T(K("sfmp.update.asking", "Asking for the releases...")));
        return;
    }
    switch (v.state) {
    case UPDATE_DEV:
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.update.dev", "A development build: no release to compare it with.")));
        break;
    case UPDATE_CURRENT:
        b->text(b, SAR_UI_TONE_OK, T(K("sfmp.update.current", "Up to date.")));
        break;
    case UPDATE_AVAILABLE:
        SAY(SAR_UI_TONE_INFO, K("sfmp.update.available", "StarFoxMP {version} is available."), "version", v.latest);
        if (v.notes[0]) b->text(b, SAR_UI_TONE_DIM, v.notes);
        if (!v.can_install) {
            b->text(b, SAR_UI_TONE_DIM,
                    v.has_package ? T(K("sfmp.update.no_updater", "The updater is not in the mod's folder: install the release by hand."))
                                  : T(K("sfmp.update.no_package", "That release has no package the updater takes: install it by hand.")));
        } else if (b->button(b, "update.install", T(K("sfmp.update.install", "Install")), SAR_UI_BUTTON_PRIMARY)) {
            if (SAR_UI_HAS(b, SarUiBuilder, ask) && b->ask) asking = 1;
            else update_install();
        }
        break;
    case UPDATE_FAILED:
        SAY(SAR_UI_TONE_WARN, K("sfmp.update.failed", "The releases could not be read: {why}."), "why",
            v.error[0] ? v.error : T(K("sfmp.update.no_answer", "no answer")));
        break;
    case UPDATE_STARTED:
        SAY(SAR_UI_TONE_INFO, K("sfmp.update.started", "The updater runs: {version} is installed when the game has closed."), "version",
            v.latest);
        break;
    case UPDATE_INSTALLED:
        SAY(SAR_UI_TONE_OK, K("sfmp.update.installed", "{version} is installed: the next start runs it."), "version", v.latest);
        break;
    default:
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.update.not_checked", "Not checked yet.")));
    }
    if (v.error[0] && v.state != UPDATE_FAILED) b->text(b, SAR_UI_TONE_WARN, v.error);
    if (v.checked_at) {
        long long ago = ((long long)time(NULL) - (long long)v.checked_at) / 60;
        char minutes[24];
        if (ago < 1) b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.update.checked_now", "Checked just now.")));
        else SAY(SAR_UI_TONE_DIM, K("sfmp.update.checked_ago", "Checked {n} min ago."), "n", sfmp_num(minutes, sizeof minutes, ago));
    }
    if (v.online_blocked)
        SAY(SAR_UI_TONE_WARN, K("sfmp.update.min", "{server} lets only StarFoxMP {version} or newer online."), "server", v.min_server,
            "version", v.min_version);
    if (asking && v.state == UPDATE_AVAILABLE) {
        char text[512];
        sfmp_trf(b, text, sizeof text,
                 K("sfmp.update.confirm_text", "The game closes now, StarFoxMP {version} is installed, and the game starts again."),
                 "version", v.latest, NULL);
        int r = b->ask(b, "update.confirm", T(K("sfmp.update.confirm", "Install the update?")), text, install, 1, SAR_UI_BUTTON_PRIMARY);
        if (r) asking = 0;
        if (r == 1) update_install();
    }
}

// ---- Community ------------------------------------------------------------------------------------------------------
static void community_build(const SarUiBuilder *b, void *user) {
    (void)user;
    const char *invite = features_discord();
    b->section(b, T(K("sfmp.nav.community", "Community")));
    if (!invite[0]) {
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.community.none", "No invitation in this build.")));
        return;
    }
    if (b->card(b, "community.discord", T(K("sfmp.community.join", "Join StarFoxMP's Discord")),
                T(K("sfmp.community.join_desc", "Find players, ask for help and follow the releases. Opens the invitation in your "
                                                "browser.")),
                NULL, SAR_UI_TONE_INFO))
        open_link(invite);
    b->text(b, SAR_UI_TONE_DIM, invite);
    if (b->row_action(b, "community.copy", T(K("sfmp.community.copy", "Copy the invitation")), NULL,
                      T(K("sfmp.community.copy_desc", "Puts the address on the clipboard."))))
        copy_text(invite);
}

// ---- the first start's question -------------------------------------------------------------------------------------
static void discord_answer(void *user, const char *id, int32_t answer) {
    (void)user, (void)id;
    if (answer == 0) open_link(features_discord());
}

// A question is worded when it is sent: in the menu language of that moment.
int ui_discord_ask(const char *url) {
    const char *const answers[] = {sfmp_tr(NULL, K("sfmp.welcome.join", "Join the Discord"))};
    const SarUiApi *ui = g_ui;
    if (!ui || !url || !url[0] || !SAR_UI_HAS(ui, SarUiApi, ask) || !ui->ask) return 0;
    SarUiAsk q = {.size = sizeof q, .style = SAR_UI_BUTTON_PRIMARY, .id = "discord",
                  .title = sfmp_tr(NULL, K("sfmp.welcome.title", "Welcome to StarFoxMP")),
                  .text = sfmp_tr(NULL, K("sfmp.welcome.text", "Players, help and news are on StarFoxMP's Discord. The invitation stays "
                                                               "under StarFoxMP > Community.")),
                  .answers = answers, .n_answers = 1, .answer = discord_answer};
    return ui->ask(ui->ctx, &q);
}

// ---- registration ---------------------------------------------------------------------------------------------------
static void on_close(void *user) {
    (void)user;
    g_ui = NULL;   // the registrations are gone; a job that ends later tells nobody
    invite_ui_closed();
    i18n_closed();
}

// The entries of the first runtime with the header: a table that ends before them, or lacks one, is not used.
static int table_ok(const SarUiApi *ui) {
    return ui && ui->version >= SAR_UI_VERSION && ui->size >= offsetof(SarUiApi, on_close) + sizeof ui->on_close && ui->page &&
           ui->nav_item && ui->tab && ui->invalidate && ui->on_close;
}

int ui_start(void) {
    static const struct {
        const char *id;
        SfmpText label;   // the runtime reads the key again in the menu language of each frame
        SarUiBuildFn build;
    } entries[] = {
        {"online", {K("sfmp.nav.online", "Online")}, online_build},
        {"servers", {K("sfmp.nav.servers", "Servers")}, ui_servers_build},   // ui_online.c
        {"profile", {K("sfmp.nav.profile", "Profile")}, ui_profile_build},   // ui_online.c
        {"debug", {K("sfmp.nav.debug", "Debug mode")}, debug_build},
        {"bug", {K("sfmp.nav.bug", "Report a bug")}, bug_build},
        {"updates", {K("sfmp.nav.updates", "Updates")}, updates_build},
        {"community", {K("sfmp.nav.community", "Community")}, community_build},
    };
    static const SfmpText home_subtitle = {K("sfmp.home.subtitle", "Online play, servers, profile, friends")};
    g_ui = NULL;
    i18n_start();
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
        SarUiNavItem e = {.size = sizeof e, .page = PAGE, .id = entries[i].id, .label = entries[i].label.en, .order = (int32_t)i,
                          .build = entries[i].build, .label_key = entries[i].label.key};
        n += ui->nav_item(ui->ctx, &e) != 0;
    }
    SarUiTab tab = {.size = sizeof tab, .where = SAR_UI_TAB_OVERLAY, .id = "starfoxmp", .title = "StarFoxMP", .page = PAGE};
    int tabbed = ui->tab(ui->ctx, &tab);
    if (ui->home_item) {   // the start screen's dock, once it loads plugins; the game's menu shows none
        SarUiHomeItem home = {.size = sizeof home, .kind = SAR_UI_HOME_DOCK, .id = "starfoxmp", .title = "StarFoxMP",
                              .subtitle = home_subtitle.en, .page = PAGE, .subtitle_key = home_subtitle.key};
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
