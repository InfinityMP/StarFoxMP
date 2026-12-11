// The player-facing features (adapted from MKWMP's). Each is driven by a setting in mod-settings/starfoxmp.ini and
// answers with a notice and a line in starfoxmp.log; where SpaceAnimalsRecomp offers extension("ui", 1), ui.c shows
// the same on a page.
//
//   debug = 1          debug mode: every traced call in the log (verbose), online or not
//   server = auto      the server browser picks the nearest listed SpaceAnimalsMP server (else: host[:port], as before)
//   beholder = URL     the directory the browser reads (none otherwise: the provider has none yet)
//   SFMP_DIRECTORY     (environment, the dev loop: tools/dev/dev_directory.py) the provider's directory in this run; none: no directory
//   provider = id      who runs the servers (kProviders below; the mod core's online/providers.h)
//   seat, pin_name, pin, consent18   the account (the mod core's online/account.h; seat.c plays with it)
//   update = check     (default) look for a newer release at start and say so; install: install it when the game
//                      closes; off: never look
//   update_channel = alpha   release candidates too
//   bug_report = 1     at the next close, save the bug report zip (logs, settings, no secrets) and log the issue link;
//                      the setting is cleared once done
//   Discord: the welcome is shown once, on the first visit to ONLINE > Connection (ui_welcome.c, setting discord_shown).
#include "sfmp.h"

#include "online/account.h"
#include "online/bugreport.h"
#include "online/core.h"
#include "online/friends.h"
#include "online/providers.h"
#include "online/servers.h"
#include "online/update.h"
#include "ui_online.h"

#include "plat.h"
#include "seatapi.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

// SpaceAnimalsMP's own Discord invitation (from INFINITY-INFRA); "" shows none
#define DISCORD_INVITE "https://discord.gg/CE4yubxBR4"
#define ISSUE_HINT "https://github.com/InfinityMP/SpaceAnimalsMP/issues/new"

static int g_core, g_updates;

static int set_get(const char *key, char *out, size_t cap) {
    return g_api->setting_get && g_api->setting_get(key, out, cap);
}
static int is(const char *key, const char *value) {
    char v[64];
    return set_get(key, v, sizeof v) && !strcmp(v, value);
}

// ---- the online core's host: the runtime's settings and the mod's log
static void host_log(void *ctx, const char *line) { (void)ctx; sfmp_trace("%s", line); }
static int host_get(void *ctx, const char *key, char *out, size_t cap) { (void)ctx; return set_get(key, out, cap); }
static int host_set(void *ctx, const char *key, const char *value) {
    (void)ctx;
    return g_api->setting_set && g_api->setting_set(key, value ? value : "");   // (the core's NULL: the key removed)
}

static void host_invalidate(void *ctx) { (void)ctx; ui_invalidate(); }

// ---- who runs the servers (online/providers.h). One today; another network would be a second line. Its servers
// are listed by the directory every Infinity game shares, each under its own id; `beholder` names another one.
static const OnlineProvider kProviders[] = {
    // about: the page shows the catalogs' text of sfmp.provider.<id> (ui_online.c)
    {"starfoxmp", "Infinity", K_EN("sfmp.provider.starfoxmp", "Community servers: you play with a gamertag and its PIN."),
     "https://beholder.anarqz.dev"},
};
// What providers_set keeps: kProviders, with SFMP_DIRECTORY as each one's directory when the environment names one
// ("none": no directory at all).
static OnlineProvider g_providers[sizeof kProviders / sizeof kProviders[0]];
static char g_dev_directory[256];

static void providers_setup(void) {
    memcpy(g_providers, kProviders, sizeof g_providers);
    if (plat_getenv("SFMP_DIRECTORY", g_dev_directory, sizeof g_dev_directory) && g_dev_directory[0]) {
        if (!strcmp(g_dev_directory, "none")) g_dev_directory[0] = 0;
        for (size_t i = 0; i < sizeof g_providers / sizeof g_providers[0]; i++) g_providers[i].directory = g_dev_directory;
        sfmp_log("features: the providers' directory is %s (SFMP_DIRECTORY)", g_dev_directory[0] ? g_dev_directory : "none");
    }
    providers_set(g_providers, (int)(sizeof g_providers / sizeof g_providers[0]));
}

// ---- the account (online/account.h) and the seat that plays with it (seat.c)
static void job_seat_apply(void *arg) {
    (void)arg;
    seat_apply();
}
// servers.c, on the worker, right before it stores the server the player picked: the account follows it (the setting
// `seat`, and the PIN kept for that server), and so does this run's seat while the game has not signed in.
static void server_selected(const char *base, const char *identity) {
    account_server_selected(base, identity);
    seat_apply();
}
// After every change of the core's state: an account action that ended well changed who the player is.
static void account_changed(void) {
    static atomic_uint seen;
    OnlineSnapshot s;
    online_core_snapshot(&s);
    if (atomic_exchange(&seen, s.acct.seq) == s.acct.seq || account_failed(s.acct.result)) return;
    if (s.acct.op == ACCOUNT_OP_CONSENT && s.consent) seat_consent_given();
    if (s.acct.op == ACCOUNT_OP_CHECK || s.acct.op == ACCOUNT_OP_CONSENT || s.acct.op == ACCOUNT_OP_NONE) return;
    online_core_post(job_seat_apply, NULL);
}
// After every change of the core's state: the menu's sidebar follows the setup, and the friends service the account.
static void online_changed(void) {
    static atomic_uint seen;
    static atomic_int was = -2;
    OnlineSnapshot s;
    online_core_snapshot(&s);
    int step = ui_online_step();
    if (atomic_exchange(&seen, s.acct.seq) != s.acct.seq || atomic_exchange(&was, step) != step) friends_wake();
    ui_nav_sync();
}

// ---- friends (online/friends.h): one list for the friends drawer and the invitation picker (invite.c), which the
// service keeps current while the list is the account's the game plays with.
void invite_friends_set(const SeatApiFriends *f);   // invite.c: the friends, as the server lists them
static void friends_changed(void) {
    static FriendsView v;                       // the service's thread or the worker: one at a time
    static PlatLock one = PLAT_LOCK_INIT;
    static const SeatApiFriends none;
    char mine[SEATAPI_NAME_MAX + 1];
    plat_lock(&one);
    friends_view(&v);
    static int had;                             // a list that went (signed out, another account) empties the picker's
    if (v.loaded || had) invite_friends_set(v.loaded ? &v.list : &none);
    had = v.loaded;
    invite_friends_served(v.loaded && (!seat_gamertag(mine, sizeof mine) || !strcmp(mine, v.name)));
    ui_friends_changed();                       // what is worth a toast
    plat_unlock(&one);
    ui_nav_sync();                              // the requests waiting: the badge
    ui_invalidate();
}

// ---- server browser
static void servers_changed(void) {
    ServersView v;
    servers_view(&v, 1);
    if (v.state != SERVERS_READY && v.state != SERVERS_CACHED) {
        if (v.state == SERVERS_FAILED) sfmp_log("servers: the directory could not be read; the lobby stays %s", g_cfg.server);
        return;
    }
    if (!v.total || !v.rows[0].host[0]) {
        sfmp_log("servers: no SpaceAnimalsMP server is listed; the lobby stays %s", g_cfg.server);
        return;
    }
    const ServerRow *r = &v.rows[0];
    // the row's host is the server's seat endpoint (host:port); its lobby is on the same host, at the lobby port
    char host[96];
    snprintf(host, sizeof host, "%s", r->host);
    char *colon = strrchr(host, ':');
    if (colon && strchr(host, ':') == colon) *colon = 0;   // host:port, not a bare IPv6 address
    static char shown[96];
    if (!strcmp(shown, host)) return;                        // the list refreshes often: say it once per choice
    if (online_set_lobby(host, 0)) {
        snprintf(shown, sizeof shown, "%s", host);
        sfmp_log("servers: nearest is \"%s\" (%s, %d ms): lobby %s:%u", r->name, r->region[0] ? r->region : "?",
                 r->latency_ms, host, (unsigned)g_cfg.port);
    }
}

// ---- updates
static void update_found(const char *latest) {
    if (is("update", "install"))
        sfmp_notice(8, K("sfmp.update.found_install", "SpaceAnimalsMP {version} is available: it installs when the game closes."), "version",
                    latest, NULL);
    else
        sfmp_notice(8, K("sfmp.update.found", "SpaceAnimalsMP {version} is available (set update = install in mod-settings/starfoxmp.ini)."), "version", latest,
                    NULL);
}

int features_debug_mode(void) { return is("debug", "1"); }
// The trace reads g_cfg.verbose at every call, so the page's toggle counts at once; off goes back to `verbose`.
void features_debug_set(int on) {
    host_set(NULL, "debug", on ? "1" : "0");
    g_cfg.verbose = on || is("verbose", "1");
    sfmp_log("debug mode %s", on ? "on" : "off");
}
const char *features_discord(void) { return DISCORD_INVITE; }

void features_updates_begin(void) {
    if (g_updates || !g_core) return;
    g_updates = 1;
    update_set_quit(g_api->quit);
    update_on_found(update_found);
    update_start(SFMP_VERSION, g_api->mod_dir, ONLINE_HOST_GAME);
}

void features_start(void) {
    OnlineHost host = {0};
    host.where = ONLINE_HOST_GAME;
    host.log = host_log;
    host.setting_get = host_get;
    host.setting_set = host_set;
    host.invalidate = host_invalidate;
    online_core_set_server_key("seat");   // `server` is the lobby's host here: the account's server is `seat`
    providers_setup();
    g_core = online_core_start(&host);
    sfmp_log("features: online core %s", g_core ? "started" : "not started");

    servers_set_dir(g_api->mod_dir);
    servers_on_selected = server_selected;
    online_core_on_change(account_changed);
    online_core_on_change(online_changed);
    providers_load();
    account_sync();
    if (g_core) {
        friends_on_changed(friends_changed);
        friends_start();   // signs in only with an account and the consent; stopped by the core's stop
        servers_follow();  // the server may name an Identity Provider the settings do not have yet
        account_consent_sync(0);   // after it: a privacy policy changed since the player accepted it is asked about again
    }
    if (g_cfg.mode == SFMP_ONLINE && g_cfg.server_auto && g_core) {
        online_core_on_change(servers_changed);
        servers_refresh();
    }

    g_updates = 0;
    if (!is("update", "off")) {
        features_updates_begin();   // reads update_channel
        update_check_once();
    }

    // The Discord welcome is asked once the player is set up, on Connection (ui_discord_first_visit), never at
    // the start: here only the log names the invitation.
    if (DISCORD_INVITE[0]) sfmp_log("community: SpaceAnimalsMP's Discord is %s", DISCORD_INVITE);
}

// The runtime's log of this run (cfg RECOMP_LOG_PATH: honours --log, so instance 2's own file) goes first; the
// default names (recomp_run.log in the game folder) otherwise.
static void report_runtime(void) {
    static char dir[512], name[160];
    static const char *logs[2], *const old_logs[] = {"recomp_run_precedent.log", "preparation.log", NULL};
    static const char *const game_files[] = {"recomp.ini", NULL};
    static const char *const default_logs[] = {"recomp_run.log", NULL};
    static BugReportRuntime rt;
    rt = (BugReportRuntime){.logs = default_logs, .old_logs = old_logs, .game_files = game_files, .settings = "recomp.ini"};
    bugreport_set_runtime(&rt);
    const char *p = g_api->cfg_get ? g_api->cfg_get("RECOMP_LOG_PATH") : NULL;
    if (!p || !*p || strlen(p) >= sizeof dir) return;
    snprintf(dir, sizeof dir, "%s", p);
    char *s = strrchr(dir, '/'), *b = strrchr(dir, '\\'), *cut = s > b ? s : b;
    if (!cut) return;
    snprintf(name, sizeof name, "%s", cut + 1);
    *cut = 0;
    logs[0] = name;
    rt.log_dir = dir;
    rt.logs = logs;
    rt.old_logs = old_logs;
    rt.game_files = game_files;
    rt.settings = "recomp.ini";
    rt.perf_log = 0;
    bugreport_set_runtime(&rt);
}

void features_bug_report(void *result) {
    BugReportOut *out = result;
    memset(out, 0, sizeof *out);
    report_runtime();
    const char *game = g_api->cfg_get ? g_api->cfg_get("RECOMP_GAME_DIR") : NULL;
    char gamedir[512];
    snprintf(gamedir, sizeof gamedir, "%s", game && *game ? game : g_api->mod_dir);
    if (!(game && *game)) {   // mods/<mod> is two levels under the game folder
        for (int i = 0; i < 2; i++) {
            char *s = strrchr(gamedir, '/'), *b = strrchr(gamedir, '\\');
            char *cut = s > b ? s : b;
            if (cut) *cut = 0;
        }
    }
    char network[300] = "";
    if (g_cfg.mode == SFMP_ONLINE) snprintf(network, sizeof network, "SpaceAnimalsMP server %s", g_cfg.server);
    BugReportIn in = {0};
    in.mod_dir = g_api->mod_dir;
    in.mod_version = SFMP_VERSION;
    in.recomp_version = g_api->port_version;
    in.network = network;
    char pin[16] = "";
    set_get("pin", pin, sizeof pin);
    int ns = 0;
    if (g_cfg.ticket[0]) in.secrets[ns++] = g_cfg.ticket;
    if (pin[0]) in.secrets[ns++] = pin;
    in.debug_mode = features_debug_mode();
    in.in_game = 1;
    bugreport_make(&in, gamedir, out);
    if (!out->url[0]) snprintf(out->url, sizeof out->url, "%s", ISSUE_HINT);
    if (out->ok) sfmp_log("bug report: saved %s (%d files); open %s and attach it", out->zip, out->files, out->url);
    else sfmp_log("bug report: not saved (%s); open %s", out->why, out->url);
}

static void bug_report(void) {
    static BugReportOut out;
    features_bug_report(&out);
    host_set(NULL, "bug_report", "0");
}

void features_exit(void) {
    if (is("bug_report", "1")) bug_report();
    if (!is("update", "off") && is("update", "install")) {
        UpdateView v;
        update_view(&v);
        // the player is closing the game: nothing to quit, and the updater must not start it again. Without a quit
        // update.c (Windows) installs at once, with no window and no restart: the next start loads the new files.
        update_set_quit(NULL);
        if (v.state == UPDATE_AVAILABLE && v.can_install) sfmp_log("update: installing %s: %s", v.latest,
                                                                     update_install() ? "the updater runs" : "failed");
    }
    if (g_core) online_core_stop();
}
