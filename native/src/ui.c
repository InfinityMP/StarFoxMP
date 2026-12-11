// SpaceAnimalsMP's pages in SpaceAnimalsRecomp's menu (extension "ui", sar_ui.h). In the game: F1 (Insert; on a controller
// Guide, or Back and Start together) opens the runtime's menu; the pages are the tab ONLINE after the runtime's own,
// and Mods > SpaceAnimalsMP > Options. The sidebar shows what can be reached now:
//
//   until the player is connected (a server, a gamertag on it, its privacy policy accepted)
//     Get connected  the setup, one step at a time (ui_online.c)
//   once connected
//     Connection     the server in use and this run's sign-in (ui_online.c)
//     Servers        the server browser (ui_online.c)
//     Profile        the gamertag and its PIN on that server (ui_online.c)
//     Friends        who is around, and the friends drawer (ui_friends.c): only on a runtime without shortcuts
//   always
//     Updates        the version, the channel, a check, the updater
//     Report a bug   the zip of logs (the mod core's online/bugreport.c) and the issue page it goes with
//     Community      the Discord invitation
// and, once, the Discord welcome over the tab (ui_welcome.c).
//     Debug mode     the setting debug: the whole trace in starfoxmp.log, at once
//
// The friends drawer opens with the shortcut (Y) FRIENDS, which the game's menu and the start screen show in their
// hint bar once the player is connected, the friend requests waiting as its badge.
//
// The pages only read copies (update_view, seat_status, the online core's snapshot) and queue work on the online
// core's worker: a build never waits. On a runtime without the extension (an older table, or one that has no "ui")
// nothing is registered and the mod runs from its settings as before.
#include "sfmp.h"

#include "sar_ui.h"
#include "ui_online.h"
#include "ui_text.h"

#include "online/bugreport.h"
#include "online/core.h"
#include "online/update.h"
#include "plat.h"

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
const SarUiApi *ui_api(void) { return g_ui; }
int ui_open_url(const char *url);
static int open_link(const char *url) { return ui_open_url(url); }
int ui_open_url(const char *url) {
    const SarUiApi *ui = g_ui;
    if (ui && SAR_UI_HAS(ui, SarUiApi, open_url) && ui->open_url) return ui->open_url(ui->ctx, url);
    sfmp_log("ui: open %s", url);
    if (g_api->notice) g_api->notice(url, 10);
    return 0;
}
// A page of the mod's over what is on screen (NULL: closed, back to what was under it).
static atomic_ullong g_shown_at;
static atomic_int g_shown_page;
void ui_shown(int page) {
    atomic_store(&g_shown_page, page);
    atomic_store(&g_shown_at, plat_ms());
}
uint64_t ui_seen(int *page) {
    *page = atomic_load(&g_shown_page);
    return atomic_load(&g_shown_at);
}
int ui_open(const char *page) {
    const SarUiApi *ui = g_ui;
    if (!page && online_sign_in_held()) return ui_open_online();   // the window has no page under it: the setup again
    return ui && SAR_UI_HAS(ui, SarUiApi, open) && ui->open && ui->open(ui->ctx, page);
}
// An entry of the ONLINE tab's sidebar, the tab opened on it; 0 on a runtime without open_entry or when the entry is
// not shown now (the caller then opens a page of its own).
int ui_open_entry(const char *entry) {
    const SarUiApi *ui = g_ui;
    return ui && SAR_UI_HAS(ui, SarUiApi, open_entry) && ui->open_entry && ui->open_entry(ui->ctx, PAGE, entry);
}
void ui_close(void) {
    const SarUiApi *ui = g_ui;
    if (ui && SAR_UI_HAS(ui, SarUiApi, popup) && ui->popup) ui->popup(ui->ctx, NULL);
}
int ui_open_online(void) { return ui_open_entry("setup") || ui_open_entry("connection") || ui_open(PAGE); }
// Whether the runtime reads a toast's hold_button and dismiss_button: sar_ui.h names open_entry as the marker of the
// runtime that came with them (with the overlay's shortcuts and a progress without text).
int ui_toast_holds(const SarUiApi *ui, int again) {
    (void)again;
    return ui && SAR_UI_HAS(ui, SarUiApi, toast) && ui->toast && SAR_UI_HAS(ui, SarUiApi, open_entry) && ui->open_entry;
}
static int copy_text(const char *text) {
    const SarUiApi *ui = g_ui;
    return ui && SAR_UI_HAS(ui, SarUiApi, clipboard_set) && ui->clipboard_set && ui->clipboard_set(ui->ctx, text);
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
    textf(b, SAR_UI_TONE_NORMAL, "SpaceAnimalsMP %s", v.current[0] ? v.current : SFMP_VERSION);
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
        SAY(SAR_UI_TONE_INFO, K("sfmp.update.available", "SpaceAnimalsMP {version} is available."), "version", v.latest);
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
        SAY(SAR_UI_TONE_WARN, K("sfmp.update.min", "{server} lets only SpaceAnimalsMP {version} or newer online."), "server", v.min_server,
            "version", v.min_version);
    if (asking && v.state == UPDATE_AVAILABLE) {
        char text[512];
        sfmp_trf(b, text, sizeof text,
                 K("sfmp.update.confirm_text", "The game closes now, SpaceAnimalsMP {version} is installed, and the game starts again."),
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
    const uint32_t logo = ui_welcome_logo();   // (0 until the worker decoded it, or without the file)
    const SarUiIcon icon = {.kind = SAR_UI_ICON_TEXTURE, .texture = logo};
    if (b->card(b, "community.discord", T(K("sfmp.community.join", "Join SpaceAnimalsMP's Discord")),
                T(K("sfmp.community.join_desc", "Find players, ask for help and follow the releases. Opens the invitation in your "
                                                "browser.")),
                logo ? &icon : NULL, SAR_UI_TONE_INFO))
        open_link(invite);
    b->text(b, SAR_UI_TONE_DIM, invite);
    if (b->row_action(b, "community.copy", T(K("sfmp.community.copy", "Copy the invitation")), NULL,
                      T(K("sfmp.community.copy_desc", "Puts the address on the clipboard."))))
        copy_text(invite);
}

// ---- registration ---------------------------------------------------------------------------------------------------
enum { SHOW_ALWAYS, SHOW_SETUP, SHOW_CONNECTED };
static const struct Entry {
    const char *id;
    SfmpText label;   // the runtime reads the key again in the menu language of each frame
    SarUiBuildFn build;
    int show;
} kEntries[] = {
    {"setup", {K("sfmp.nav.setup", "Get connected")}, ui_setup_build, SHOW_SETUP},              // ui_online.c
    {"connection", {K("sfmp.nav.connection", "Connection")}, ui_connection_build, SHOW_CONNECTED},
    {"servers", {K("sfmp.nav.servers", "Servers")}, ui_servers_build, SHOW_CONNECTED},
    {"profile", {K("sfmp.nav.profile", "Profile")}, ui_profile_build, SHOW_CONNECTED},
    {"friends", {K("sfmp.friends.title", "Friends")}, ui_friends_entry_build, SHOW_CONNECTED},   // ui_friends.c
    {"updates", {K("sfmp.nav.updates", "Updates")}, updates_build, SHOW_ALWAYS},
    {"bug", {K("sfmp.nav.bug", "Report a bug")}, bug_build, SHOW_ALWAYS},
    {"community", {K("sfmp.nav.community", "Community")}, community_build, SHOW_ALWAYS},
    {"debug", {K("sfmp.nav.debug", "Debug mode")}, debug_build, SHOW_ALWAYS},
};

static PlatLock g_nav_lock = PLAT_LOCK_INIT;   // builds, the online core's worker and the friends service come here
static int g_nav_done = -1, g_nav_requests = -1;   // what the sidebar shows now (-1: nothing registered yet)

static int page_put(const SarUiApi *ui, int done) {
    SarUiPage page = {.size = sizeof page, .layout = SAR_UI_LAYOUT_SIDEBAR_CONTENT, .id = PAGE, .title = "SpaceAnimalsMP",
                      .start_entry = done ? "connection" : "setup"};
    return ui->page(ui->ctx, &page) != 0;
}

// The home shortcut to the friends drawer and the sidebar's entries, as the setup stands (an entry registered again
// with its id takes the new flags and badge; when the selected one goes, the runtime selects the page's start entry).
static int nav_put(const SarUiApi *ui, int done, int requests) {
    static const SfmpText friends = {K("sfmp.home.friends", "FRIENDS")};
    int n = 0, y = 0;
    const uint32_t logo = ui_welcome_logo();   // Community's icon, once it is decoded
    if (ui->home_item) {   // (Y) FRIENDS: the hint bar of the start screen and of the game's menu, the requests as its badge
        SarUiHomeItem item = {.size = sizeof item, .kind = SAR_UI_HOME_SHORTCUT, .id = "starfoxmp.friends", .title = friends.en,
                              .badge = requests, .order = 1, .flags = done ? 0 : SAR_UI_HIDDEN, .tone = SAR_UI_TONE_INFO,
                              .page = UI_FRIENDS_PAGE, .title_key = friends.key, .button = SAR_UI_BUTTON_Y};
        y = ui->home_item(ui->ctx, &item) != 0;
    }
    for (size_t i = 0; i < sizeof kEntries / sizeof kEntries[0]; i++) {
        const struct Entry *x = &kEntries[i];
        int shown = x->show == SHOW_ALWAYS || (x->show == SHOW_CONNECTED) == done;
        if (y && !strcmp(x->id, "friends")) shown = 0;   // the entry is the way in only where the runtime has no shortcuts
        int pictured = logo && !strcmp(x->id, "community");
        SarUiNavItem e = {.size = sizeof e, .flags = shown ? 0 : SAR_UI_HIDDEN, .page = PAGE, .id = x->id, .label = x->label.en,
                          .icon = {.kind = pictured ? SAR_UI_ICON_TEXTURE : SAR_UI_ICON_NONE, .texture = pictured ? logo : 0},
                          .badge = !strcmp(x->id, "friends") ? requests : 0, .order = (int32_t)i, .build = x->build,
                          .label_key = x->label.key};
        n += ui->nav_item(ui->ctx, &e) != 0;
    }
    return n;
}

void ui_invalidate(void) {
    const SarUiApi *ui = g_ui;
    if (ui) ui->invalidate(ui->ctx);
}

// The sidebar's entries again as they stand, with the icons there are now (the logo was decoded). Any thread.
void ui_nav_icons(void) {
    const SarUiApi *ui = g_ui;
    if (!ui) return;
    plat_lock(&g_nav_lock);
    if (g_nav_done >= 0) nav_put(ui, g_nav_done, g_nav_requests);
    plat_unlock(&g_nav_lock);
    ui->invalidate(ui->ctx);
}

void ui_nav_sync(void) {
    const SarUiApi *ui = g_ui;
    if (!ui) return;
    ui_welcome_pictures();   // (the worker runs by now: the logo is asked for once)
    int step = ui_online_step();
    if (step == UI_STEP_UNKNOWN) return;   // the settings are not read yet: as it was
    int done = step == UI_STEP_DONE, requests = done ? ui_friends_requests() : 0;
    plat_lock(&g_nav_lock);
    int changed = done != g_nav_done || requests != g_nav_requests;
    if (changed) {
        if (done != g_nav_done) page_put(ui, done);
        nav_put(ui, done, requests);
        g_nav_done = done, g_nav_requests = requests;
    }
    plat_unlock(&g_nav_lock);
    if (changed) ui->invalidate(ui->ctx);
}

static void on_close(void *user) {
    (void)user;
    g_ui = NULL;   // the registrations are gone; a job that ends later tells nobody
    invite_ui_closed();
    ui_welcome_closed();
    i18n_closed();
}

// The entries of the first runtime with the header: a table that ends before them, or lacks one, is not used.
static int table_ok(const SarUiApi *ui) {
    return ui && ui->version >= SAR_UI_VERSION && ui->size >= offsetof(SarUiApi, on_close) + sizeof ui->on_close && ui->page &&
           ui->nav_item && ui->tab && ui->invalidate && ui->on_close;
}

int ui_start(void) {
    static const SfmpText home_subtitle = {K("sfmp.home.subtitle", "Online play, servers, profile, friends")};
    static const SfmpText tab_title = {K("sfmp.tab.online", "ONLINE")};
    g_ui = NULL;
    i18n_start();
    const SarUiApi *ui = sar_ui_get(g_api);
    if (!table_ok(ui)) {
        sfmp_log("ui: this runtime has no \"ui\" extension: SpaceAnimalsMP runs from its settings (mod-settings/starfoxmp.ini)");
        return 0;
    }
    int step = ui_online_step(), done = step == UI_STEP_DONE;   // (unknown this early, mostly: ui_nav_sync follows)
    if (!page_put(ui, done)) {
        sfmp_log("ui: the runtime refused SpaceAnimalsMP's page");
        return 0;
    }
    int pages = ui_online_register(ui) + ui_friends_register(ui) + ui_welcome_register(ui);
    plat_lock(&g_nav_lock);
    int n = nav_put(ui, done, 0);
    g_nav_done = done, g_nav_requests = 0;
    plat_unlock(&g_nav_lock);
    SarUiTab tab = {.size = sizeof tab, .where = SAR_UI_TAB_OVERLAY, .id = "starfoxmp", .title = tab_title.en, .page = PAGE,
                    .title_key = tab_title.key};
    int tabbed = ui->tab(ui->ctx, &tab);
    if (ui->home_item) {   // the start screen's dock, once it loads plugins; the game's menu shows none
        SarUiHomeItem home = {.size = sizeof home, .kind = SAR_UI_HOME_DOCK, .id = "starfoxmp", .title = "SpaceAnimalsMP",
                              .subtitle = home_subtitle.en, .page = PAGE, .subtitle_key = home_subtitle.key};
        ui->home_item(ui->ctx, &home);
    }
    ui_online_reset();
    ui_friends_reset();
    ui_toast_holds(ui, 1);
    ui->on_close(ui->ctx, on_close, NULL);
    g_ui = ui;
    sfmp_log("ui: SpaceAnimalsMP's pages are in the menu (F1): %d entries, %d pages over them, %s", n, pages,
             tabbed ? "the tab ONLINE and Mods > SpaceAnimalsMP > Options" : "Mods > SpaceAnimalsMP > Options");
    return 1;
}