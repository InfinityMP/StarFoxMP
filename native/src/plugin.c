// SpaceAnimalsMP's entry point: sar_plugin_init, called by SpaceAnimalsRecomp before the game code loads.
#include "sfmp.h"

#include <stdio.h>
#include <string.h>

const SarPluginApi *g_api;

// The fields of version 1 this plugin cannot do without.
#define HAS(f) (api->size >= offsetof(SarPluginApi, f) + sizeof api->f && api->f)

uint64_t sfmp_sym(const char *name) { return g_api && g_api->guest_symbol ? g_api->guest_symbol(name) : 0; }

static void on_loaded(void *user) {
    (void)user;
    sfmp_log("game loaded: main %#llx, sdk %#llx", (unsigned long long)g_api->module_base("main"),
             (unsigned long long)g_api->module_base("sdk"));
}

static void on_exit_cb(void *user) {
    (void)user;
    sfmp_log("game exiting");
    if (g_cfg.mode == SFMP_ONLINE) { invite_stop(); seat_stop(); }   // the seat given back
    if (g_cfg.mode != SFMP_OFF) features_exit();
    sfmp_log_close();
}

SAR_PLUGIN_EXPORT int sar_plugin_init(const SarPluginApi *api, uint32_t api_version, const char **message) {
    static char why[256];
    if (!api || api_version < 1 || !HAS(log) || !HAS(override_symbol) || !HAS(call_original) || !HAS(on_game_loaded) ||
        !HAS(call) || !HAS(guest_symbol)) {
        snprintf(why, sizeof why, "SpaceAnimalsMP " SFMP_VERSION " needs SpaceAnimalsRecomp's plugin API version 1 or newer.");
        if (message) *message = why;
        return 1;
    }
    g_api = api;
    sfmp_log_open();
    sfmp_config_load();
    i18n_start();   // the notices below are in the player's language where the runtime has the mod's catalogs
    sfmp_log("SpaceAnimalsMP %s on SpaceAnimalsRecomp %s, game %s (build %s), mode %s", SFMP_VERSION,
             api->port_version ? api->port_version : "?", api->game_version ? api->game_version : "?",
             api->game_id ? api->game_id : "?", sfmp_mode_name(g_cfg.mode));
    if (api->game_version && strcmp(api->game_version, SFMP_GAME_VERSION) != 0 && g_cfg.mode != SFMP_OFF) {
        // The name overrides would still apply, but the lobby speaks to 2.0.0 games only: stay out of the way.
        sfmp_log("game %s is not %s: SpaceAnimalsMP stays off", api->game_version, SFMP_GAME_VERSION);
        g_cfg.mode = SFMP_OFF;
    }
    if (g_cfg.mode == SFMP_OFF) return 0;
    if (g_cfg.mode == SFMP_ONLINE && online_install() < 0) {
        g_cfg.mode = SFMP_TRACE;   // offline, but still watching: the log says why
        sfmp_notice(8, K("sfmp.notice.not_set_up", "SpaceAnimalsMP: not set up for online play (see mods/starfoxmp/starfoxmp.log)"), NULL);
    }
    // The runtime has no network and translates no crypto instruction: both are the mod's (netsock.c, sdkcrypto.c),
    // with the SDK's SwitchToFiber(0) that the NPLN client needs (fiber.c). Trace mode takes the network with net = 1.
    sdkcrypto_install();
    if (g_cfg.mode == SFMP_ONLINE || (g_cfg.mode == SFMP_TRACE && g_cfg.net)) {
        if (netsock_install() < 0)
            sfmp_notice(8, K("sfmp.notice.no_network", "SpaceAnimalsMP: no network (see mods/starfoxmp/starfoxmp.log)"), NULL);
        fiber_install();
    }
    if (g_cfg.mode == SFMP_ONLINE) chat_install();   // GameChat: there, and the player in no chat (chat.c)
    nettrace_install();
    api->on_game_loaded(on_loaded, NULL);
    if (HAS(on_exit)) api->on_exit(on_exit_cb, NULL);
    ui_start();         // the page in the runtime's menu, where the runtime has the "ui" extension
    features_start();
    if (g_cfg.mode == SFMP_ONLINE && seat_start()) { invite_ui_start(); invite_start(); }   // the gamertag's seat: the ticket the game signs in with
    autopilot_install();
    return 0;
}
