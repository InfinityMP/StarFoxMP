// Settings: the mod's ini (the runtime's setting_get, mod-settings/starfoxmp.ini), then SFMP_* environment variables
// over it for development (as MKWMP's MKWMP_* ones). Read once, at init.
#include "sfmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

SfmpConfig g_cfg;

static int get(const char *key, const char *env, char *out, size_t cap) {
    const char *e = getenv(env);
    if (e) {
        snprintf(out, cap, "%s", e);
        return 1;
    }
    return g_api && g_api->setting_get && g_api->setting_get(key, out, cap);
}

const char *sfmp_mode_name(SfmpMode m) {
    return m == SFMP_TRACE ? "trace" : m == SFMP_ONLINE ? "online" : "off";
}

void sfmp_config_load(void) {
    char v[1024];
    memset(&g_cfg, 0, sizeof g_cfg);
    // Online whenever the game runs: whether it plays online is whether a server is chosen (seat.c starts the seat the
    // moment there is one, in this run). The settings' `mode` only turns the mod off; SFMP_MODE (the dev loop) may also
    // ask for trace, the debug hook alone. (`mode = trace` in the settings was the old "Online play" switch: ignored.)
    g_cfg.mode = SFMP_ONLINE;
    const char *env_mode = getenv("SFMP_MODE");
    if (env_mode && *env_mode) snprintf(v, sizeof v, "%s", env_mode);
    else if (!(g_api && g_api->setting_get && g_api->setting_get("mode", v, sizeof v))) v[0] = 0;
    if (!strcmp(v, "off")) g_cfg.mode = SFMP_OFF;
    else if (env_mode && !strcmp(v, "trace")) g_cfg.mode = SFMP_TRACE;
    if (get("net", "SFMP_NET", v, sizeof v)) g_cfg.net = atoi(v) != 0;
    if (get("verbose", "SFMP_VERBOSE", v, sizeof v)) g_cfg.verbose = atoi(v) != 0;
    if (get("debug", "SFMP_DEBUG", v, sizeof v) && atoi(v)) g_cfg.verbose = 1;   // debug mode: the whole trace
    snprintf(g_cfg.server, sizeof g_cfg.server, "127.0.0.1");
    g_cfg.port = 8905;
    g_cfg.server_auto = 0;
    int have_server = get("server", "SFMP_SERVER", v, sizeof v) && v[0];
    const char *env_server = getenv("SFMP_SERVER");
    g_cfg.server_set = env_server && *env_server;   // the dev loop's lobby (the pages write `server` too: not this)
    if (have_server && !strcmp(v, "auto")) g_cfg.server_auto = 1;   // the browser picks; 127.0.0.1 until it does
    else if (have_server) {
        // host or host:port; or what the server browser stores (ui.c), the seat server's address "http://host:7000":
        // the lobby is then on that host at the lobby's own port (the seat's ticket names it anyway)
        char *host = v, *scheme = strstr(v, "://");
        if (scheme) {
            host = scheme + 3;
            host[strcspn(host, "/")] = 0;
        }
        char *colon = strrchr(host, ':');
        if (colon && strchr(host, ':') == colon) {
            *colon = 0;
            int p = atoi(colon + 1);
            if (!scheme && p > 0 && p < 65536) g_cfg.port = (uint16_t)p;
        }
        snprintf(g_cfg.server, sizeof g_cfg.server, "%s", host);
    }
    if (!get("name", "SFMP_NAME", g_cfg.name, sizeof g_cfg.name) || !g_cfg.name[0]) g_cfg.name[0] = 0;
    g_cfg.slot = 1;
    const char *instance = g_api && g_api->cfg_get ? g_api->cfg_get("RECOMP_INSTANCE") : NULL;
    if (get("slot", "SFMP_PLAYER", v, sizeof v)) g_cfg.slot = atoi(v) == 2 ? 2 : 1;
    else if (instance) g_cfg.slot = atoi(instance) == 2 ? 2 : 1;
    if (!get("ticket", "SFMP_TICKET", g_cfg.ticket, sizeof g_cfg.ticket)) g_cfg.ticket[0] = 0;
    if (!get("ca", "SFMP_CA", g_cfg.ca_file, sizeof g_cfg.ca_file) || !g_cfg.ca_file[0])
        snprintf(g_cfg.ca_file, sizeof g_cfg.ca_file, "%s/lobby-ca.pem", g_api && g_api->mod_dir ? g_api->mod_dir : ".");
}
