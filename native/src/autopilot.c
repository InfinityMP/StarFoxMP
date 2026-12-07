// Development autopilot: drives player 1's pad from a command file, so a test (tools/dev/pilot.ps1) can walk two game
// instances through the menus without anyone at the keyboard and without focusing their windows.
//
// On when the setting `autopilot` (or SFMP_AUTOPILOT) is 1. Commands are appended to <mod_dir>/autopilot-<N>.txt
// (N: RECOMP_INSTANCE, 1 when unset), one per line, read about 10 times a second:
//   A, B, X, Y, L, R, ZL, ZR, PLUS, MINUS, UP, DOWN, LEFT, RIGHT   tap: held 6 frames, then 6 frames released
//   hold <button> <frames>                                         held longer
//   wait <frames>                                                  nothing for that long
// Each command is logged ("autopilot: A"), so the test can tell it was played.
#include "sfmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { QUEUE = 256, TAP = 6 };

typedef struct {
    uint64_t buttons;   // 0: a pause
    int frames;
} Step;

static Step g_q[QUEUE];
static int g_head, g_tail;     // g_q[g_head..g_tail) waits; only the game's input thread touches them
static int g_left, g_gap;      // frames left of the current step, then of its release
static uint64_t g_now;         // buttons the current step holds
static long g_offset;          // bytes of the file already read
static unsigned g_tick;
static char g_path[600];

static const struct { const char *name; int bit; } kButtons[] = {
    {"A", SAR_PAD_A},       {"B", SAR_PAD_B},         {"X", SAR_PAD_X},       {"Y", SAR_PAD_Y},
    {"L", SAR_PAD_L},       {"R", SAR_PAD_R},         {"ZL", SAR_PAD_ZL},     {"ZR", SAR_PAD_ZR},
    {"PLUS", SAR_PAD_PLUS}, {"MINUS", SAR_PAD_MINUS}, {"UP", SAR_PAD_UP},     {"DOWN", SAR_PAD_DOWN},
    {"LEFT", SAR_PAD_LEFT}, {"RIGHT", SAR_PAD_RIGHT},
};

static int button(const char *name, uint64_t *out) {
    for (size_t i = 0; i < sizeof kButtons / sizeof kButtons[0]; i++)
        if (!strcmp(kButtons[i].name, name)) { *out = 1ull << kButtons[i].bit; return 1; }
    return 0;
}

static void push(uint64_t buttons, int frames) {
    int next = (g_tail + 1) % QUEUE;
    if (next == g_head) return;   // full: the test sends too fast; the log shows what was played
    g_q[g_tail] = (Step){buttons, frames};
    g_tail = next;
}

// one command line; 1 understood
int autopilot_parse(const char *line) {
    char word[16] = "", arg[16] = "";
    int n = 0;
    if (sscanf(line, "%15s %15s %d", word, arg, &n) < 1) return 0;
    for (char *p = word; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    for (char *p = arg; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    uint64_t b;
    if (!strcmp(word, "WAIT")) {
        int f = atoi(arg);
        if (f <= 0) return 0;
        push(0, f);
        return 1;
    }
    if (!strcmp(word, "HOLD") && button(arg, &b) && n > 0) { push(b, n); return 1; }
    if (button(word, &b)) { push(b, TAP); return 1; }
    return 0;
}

static void read_file(void) {
    FILE *f = fopen(g_path, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) == 0 && ftell(f) < g_offset) g_offset = 0;   // the test started a new file
    fseek(f, g_offset, SEEK_SET);
    char line[128];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (!n || line[n - 1] != '\n') break;   // a line still being written: read it next time
        g_offset += (long)n;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        sfmp_log("autopilot: %s%s", line, autopilot_parse(line) ? "" : " (not understood)");
    }
    fclose(f);
}

static void filter(SarPad *pad, void *user) {
    (void)user;
    if (pad->player != 0) return;
    if (++g_tick % 6 == 0) read_file();
    if (g_left > 0) {
        g_left--;
        pad->buttons |= g_now;
        return;
    }
    if (g_gap > 0) { g_gap--; return; }
    if (g_head == g_tail) return;
    Step s = g_q[g_head];
    g_head = (g_head + 1) % QUEUE;
    g_now = s.buttons;
    g_left = s.frames;
    g_gap = s.buttons ? TAP : 0;
}

void autopilot_install(void) {
    char v[16];
    const char *env = getenv("SFMP_AUTOPILOT");
    int on = (g_api->setting_get && g_api->setting_get("autopilot", v, sizeof v) && atoi(v)) || (env && atoi(env));
    if (!on) return;
    if (!(g_api->size >= offsetof(SarPluginApi, input_filter) + sizeof g_api->input_filter && g_api->input_filter)) {
        sfmp_log("autopilot: this runtime has no input_filter");
        return;
    }
    const char *inst = g_api->cfg_get ? g_api->cfg_get("RECOMP_INSTANCE") : NULL;
    int n = inst && atoi(inst) > 0 ? atoi(inst) : 1;
    snprintf(g_path, sizeof g_path, "%s/autopilot-%d.txt", g_api->mod_dir, n);
    FILE *f = fopen(g_path, "wb");   // commands of an earlier run are not played again
    if (f) fclose(f);
    g_api->input_filter(filter, NULL);
    sfmp_log("autopilot: on, commands from %s", g_path);
}
