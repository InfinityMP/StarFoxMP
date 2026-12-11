// SpaceAnimalsMP: the two screens of a game invitation (invite.c carries it), which on a console are the system's.
//
//   The friends picker   INVITE FRIENDS in the game's lobby opens a centred popup (a POPUP page of the runtime's "ui"
//                        extension) listing the player's friends, those in the game first, then online, then offline.
//                        Pressing a friend sends them the invitation; Done, Back or a click outside closes it.
//   The notification     an invitation that arrives shows at the top right (a toast) with who invites: the OK button
//                        held for about a second accepts it, a ring filling meanwhile, and only then does the game
//                        get the invitation. Back declines; after 20 s it goes by itself. The runtime's toast does
//                        all of it (SarUiToast.hold_button, dismiss_button: it takes the two buttons from the game
//                        while the card shows, draws their glyphs and the ring, and calls the mod back).
//
// A runtime from before those toasts: the pad is read in the runtime's input_filter; while the notification shows, A
// and B are the notification's and the game does not see them (a button already down when it appears stays the game's
// until released, so nobody accepts by accident), and the toast says "Hold A to accept" with a bar and, as its icon, a
// texture of the mod's (the button's letter in a ring that fills clockwise). Without input_filter the toast asks to
// open the menu, where a question (Accept / Decline) waits; without the "ui" extension the runtime's notice line says
// the same as the toast.
#include "sfmp.h"

#include "sar_ui.h"
#include "ui_online.h"
#include "ui_text.h"

#include "plat.h"

#include <stdio.h>
#include <string.h>

#define PAGE "invite"
#define TOAST "invite"
#define ASK "invite"

enum { SHOW_MS = 20000, ASK_MS = 60000, RING = 64, RING_STEPS = 24, CELLS = 12 };
enum { MODE_NONE, MODE_HOLD, MODE_ASK, MODE_RING };   // RING: the runtime's toast takes the answer; HOLD: the mod's own

static const SarUiApi *g_ui;
static int g_mode, g_picker;
static PlatLock g_lock = PLAT_LOCK_INIT;
static struct {
    int active;
    char from[INVITE_NAME_MAX + 1];
    uint64_t shown;
    InviteHold hold;
    int step;          // 0..RING_STEPS of the hold, as last drawn
    uintptr_t gen;     // which notification this is: what a toast of an earlier one calls back is not about it
} g_n;
static int g_swallow;  // the hold ended with the buttons down: they stay the notification's until released
static unsigned g_frame;
static uint32_t g_ring_tex;
static uint8_t g_ring[RING * RING * 4];

// ---- the hold -----------------------------------------------------------------------------------------------------
// One frame (60 Hz) of the notification's buttons. Nothing counts until both were seen released.
int invite_hold_step(InviteHold *h, int a, int b) {
    if (!h->armed) {
        if (!a && !b) h->armed = 1;
        return INVITE_HOLD_IDLE;
    }
    if (b) return INVITE_HOLD_DECLINE;
    if (!a) {
        h->frames = 0;
        return INVITE_HOLD_IDLE;
    }
    return ++h->frames >= INVITE_HOLD_FRAMES ? INVITE_HOLD_ACCEPT : INVITE_HOLD_IDLE;
}

// ---- the ring -----------------------------------------------------------------------------------------------------
// Where (dx, dy) is around the centre: 0 at twelve o'clock, clockwise to 1.
static float turn_of(float dx, float dy) {
    float x = -dy, y = dx, ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    float hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax;
    if (hi <= 0) return 0;
    float a = lo / hi, s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;   // atan, 0..1
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    if (y < 0) r = -r;
    r /= 6.28318548f;
    return r < 0 ? r + 1 : r;
}

// The confirm button in its progress ring, size x size RGBA (straight alpha): a dark disc with the letter A, a faint
// track around it and, over the track, the part of the ring held so far (fraction 0 to 1, clockwise from the top).
void invite_ring_draw(uint8_t *rgba, int size, float fraction) {
    static const uint8_t kA[7] = {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11};   // 5 x 7, bit 4 the left column
    const float c = (float)size / 2, outer = c * 0.97f, inner = c * 0.74f, cell = (float)size / 16;
    const float lx = c - cell * 2.5f, ly = c - cell * 3.5f;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int disc = 0, track = 0, fill = 0, letter = 0;
            for (int s = 0; s < 9; s++) {   // 3 x 3 samples a pixel
                float px = (float)x + ((float)(s % 3) + 0.5f) / 3, py = (float)y + ((float)(s / 3) + 0.5f) / 3;
                float dx = px - c, dy = py - c, d2 = dx * dx + dy * dy;
                if (d2 > outer * outer) continue;
                if (d2 >= inner * inner) {
                    if (fraction > 0 && turn_of(dx, dy) <= fraction) fill++;
                    else track++;
                    continue;
                }
                int col = (int)((px - lx) / cell), row = (int)((py - ly) / cell);
                if (px >= lx && py >= ly && col < 5 && row < 7 && (kA[row] >> (4 - col) & 1)) letter++;
                else disc++;
            }
            int n = disc + track + fill + letter;
            uint8_t *p = rgba + ((size_t)y * (size_t)size + (size_t)x) * 4;
            if (!n) { p[0] = p[1] = p[2] = p[3] = 0; continue; }
            // disc 24 28 38 / 235, track 255 255 255 / 70, fill 90 212 110 / 255, letter 255 255 255 / 255
            int alpha = disc * 235 + track * 70 + fill * 255 + letter * 255;
            p[0] = (uint8_t)((disc * 235 * 24 + track * 70 * 255 + fill * 255 * 90 + letter * 255 * 255) / alpha);
            p[1] = (uint8_t)((disc * 235 * 28 + track * 70 * 255 + fill * 255 * 212 + letter * 255 * 255) / alpha);
            p[2] = (uint8_t)((disc * 235 * 38 + track * 70 * 255 + fill * 255 * 110 + letter * 255 * 255) / alpha);
            p[3] = (uint8_t)(alpha / 9);
        }
}

// ---- the notification (everything below runs with g_lock held) --------------------------------------------------------
// A toast and a question are worded when they are sent, in the menu language of that moment (sfmp_tr with no builder).
static const char *who(void) { return g_n.from[0] ? g_n.from : sfmp_tr(NULL, K("sfmp.invite.a_friend", "A friend")); }

static void ring_show(const SarUiApi *ui) {
    if (!ui || !ui->texture_create || !ui->texture_update) return;
    invite_ring_draw(g_ring, RING, (float)g_n.step / RING_STEPS);
    if (!g_ring_tex) g_ring_tex = ui->texture_create(ui->ctx, RING, RING, g_ring, RING * 4, 0);
    else ui->texture_update(ui->ctx, g_ring_tex, g_ring, RING * 4);
}

static void ring_pressed(void *user);
static void ring_gone(void *user);

static void show(uint64_t now) {
    const SarUiApi *ui = g_ui;
    char title[128], text[256], bar[CELLS + 1];
    if (g_mode == MODE_RING && ui) {   // the runtime's: its glyphs, its words, its ring
        sfmp_trf(NULL, title, sizeof title, K("sfmp.invite.from", "{name} invites you"), "name", who(), NULL);
        SarUiToast t = {.size = sizeof t, .tone = SAR_UI_TONE_INFO, .id = TOAST, .title = title,
                        .text = sfmp_tr(NULL, K("sfmp.invite.join_now", "Join their game now?")),
                        .icon = {.kind = SAR_UI_ICON_AVATAR, .name = g_n.from}, .seconds = (float)SHOW_MS / 1000,
                        .activate = ring_pressed, .user = (void *)g_n.gen, .hold_button = SAR_UI_BUTTON_A,
                        .hold_seconds = (float)INVITE_HOLD_FRAMES / 60, .dismiss_button = SAR_UI_BUTTON_B, .dismissed = ring_gone};
        ui->toast(ui->ctx, &t);
        return;
    }
    int cells = g_n.step * CELLS / RING_STEPS;
    for (int i = 0; i < CELLS; i++) bar[i] = i < cells ? '#' : '-';
    bar[CELLS] = 0;
    sfmp_trf(NULL, title, sizeof title, K("sfmp.invite.from", "{name} invites you"), "name", who(), NULL);
    if (g_mode == MODE_HOLD)
        sfmp_trf(NULL, text, sizeof text, K("sfmp.invite.hold", "Hold A to accept  [{bar}]  B: decline"), "bar", bar, NULL);
    else snprintf(text, sizeof text, "%s", sfmp_tr(NULL, K("sfmp.invite.open_menu", "Open the menu (F1) to answer.")));
    uint64_t life = g_mode == MODE_HOLD ? SHOW_MS : ASK_MS, age = now - g_n.shown;
    if (ui && ui->toast) {
        ring_show(ui);
        SarUiToast t = {.size = sizeof t, .tone = SAR_UI_TONE_INFO, .id = TOAST, .title = title, .text = text,
                        .icon = {.kind = g_ring_tex ? SAR_UI_ICON_TEXTURE : SAR_UI_ICON_AVATAR, .texture = g_ring_tex, .name = g_n.from},
                        .seconds = (float)(age < life ? life - age : 0) / 1000 + 0.5f};
        ui->toast(ui->ctx, &t);
    } else if (g_api->notice) {
        char line[400];
        snprintf(line, sizeof line, "%s: %s", title, text);
        g_api->notice(line, (int)((age < life ? life - age : 0) / 1000) + 1);
    }
}

// The notification ends: how 1 accepted, 0 declined, -1 nobody answered in time.
static void finish(int how, int from_answer) {
    const SarUiApi *ui = g_ui;
    char line[160];
    invite_answer(how == 1);
    g_n.active = 0;
    g_swallow = g_mode == MODE_HOLD && g_n.hold.armed;
    if (how == 1) sfmp_trf(NULL, line, sizeof line, K("sfmp.invite.joining", "Joining {name}"), "name", who(), NULL);
    else if (how) sfmp_trf(NULL, line, sizeof line, K("sfmp.invite.ran_out", "{name}'s invitation ran out"), "name", who(), NULL);
    else sfmp_trf(NULL, line, sizeof line, K("sfmp.invite.declined", "{name}'s invitation declined"), "name", who(), NULL);
    if (ui && ui->toast) {
        if (how == 1) {
            SarUiToast t = {.size = sizeof t, .tone = SAR_UI_TONE_OK, .id = TOAST, .title = line,
                            .text = sfmp_tr(NULL, K("sfmp.invite.taken", "The game takes the invitation.")), .seconds = 4};
            ui->toast(ui->ctx, &t);
        } else if (ui->remove && !(g_mode == MODE_RING && from_answer)) {   // (a toast that called back is gone already)
            ui->remove(ui->ctx, SAR_UI_TOAST, TOAST);
        }
        if (g_mode == MODE_ASK && !from_answer && ui->remove) ui->remove(ui->ctx, SAR_UI_ASK, ASK);
    } else if (g_api->notice) {
        g_api->notice(line, 3);
    }
}

static void asked(void *user, const char *id, int32_t answer) {
    (void)user, (void)id;
    plat_lock(&g_lock);
    if (g_n.active && g_mode == MODE_ASK) finish(answer == 0 ? 1 : 0, 1);
    plat_unlock(&g_lock);
}

// The runtime's toast was held to the end (the host's thread): accepted.
static void ring_pressed(void *user) {
    plat_lock(&g_lock);
    if (g_n.active && g_mode == MODE_RING && (uintptr_t)user == g_n.gen) finish(1, 1);
    plat_unlock(&g_lock);
}
// It went without that: dismissed with Back, or its time ran out.
static void ring_gone(void *user) {
    plat_lock(&g_lock);
    if (g_n.active && g_mode == MODE_RING && (uintptr_t)user == g_n.gen) finish(plat_ms() - g_n.shown + 500 >= SHOW_MS ? -1 : 0, 1);
    plat_unlock(&g_lock);
}

static void tick(uint64_t now) {
    if (g_mode == MODE_NONE) return;
    if (g_n.active) {
        // (RING: the toast's own time ends it; should the runtime never say so, this does a little later)
        uint64_t life = g_mode == MODE_HOLD ? SHOW_MS : g_mode == MODE_RING ? SHOW_MS + 3000 : ASK_MS;
        if (now - g_n.shown >= life) finish(-1, 0);
        return;
    }
    if (!invite_incoming(g_n.from, sizeof g_n.from)) return;
    g_n.active = 1;
    g_n.gen++;
    g_n.shown = now;
    g_n.hold = (InviteHold){0};
    g_n.step = 0;
    show(now);
    const SarUiApi *ui = g_ui;
    if (g_mode == MODE_ASK && ui) {
        const char *const answers[] = {sfmp_tr(NULL, K("sfmp.invite.accept", "Accept")),
                                       sfmp_tr(NULL, K("sfmp.invite.decline", "Decline"))};
        char title[128];
        sfmp_trf(NULL, title, sizeof title, K("sfmp.invite.from", "{name} invites you"), "name", who(), NULL);
        SarUiAsk q = {.size = sizeof q, .style = SAR_UI_BUTTON_PRIMARY, .id = ASK, .title = title,
                      .text = sfmp_tr(NULL, K("sfmp.invite.join_now", "Join their game now?")), .answers = answers, .n_answers = 2,
                      .answer = asked};
        ui->ask(ui->ctx, &q);
    }
}

void invite_ui_tick(uint64_t now_ms) {
    plat_lock(&g_lock);
    tick(now_ms);
    plat_unlock(&g_lock);
}

// Player 1's pad, 60 times a second, before the game reads it.
static void filter(SarPad *pad, void *user) {
    (void)user;
    if (pad->player != 0) return;
    const uint64_t ab = 1ull << SAR_PAD_A | 1ull << SAR_PAD_B;
    int a = (pad->buttons >> SAR_PAD_A & 1) != 0, b = (pad->buttons >> SAR_PAD_B & 1) != 0;
    plat_lock(&g_lock);
    if (++g_frame % 6 == 0) tick(plat_ms());
    if (g_n.active && g_mode == MODE_HOLD) {
        int ev = invite_hold_step(&g_n.hold, a, b);
        if (g_n.hold.armed) pad->buttons &= ~ab;
        if (ev != INVITE_HOLD_IDLE) {
            finish(ev == INVITE_HOLD_ACCEPT, 0);
        } else {
            int step = g_n.hold.frames * RING_STEPS / INVITE_HOLD_FRAMES;
            if (step != g_n.step) {
                int cells = g_n.step * CELLS / RING_STEPS;
                g_n.step = step;
                if (step * CELLS / RING_STEPS != cells) show(plat_ms());   // the bar moved: the toast again
                else ring_show(g_ui);
            }
        }
    } else if (g_swallow) {
        if (!a && !b) g_swallow = 0;
        else pad->buttons &= ~ab;
    }
    plat_unlock(&g_lock);
}

int invite_ui_can_ask(void) { return g_mode != MODE_NONE; }

// ---- the friends picker -------------------------------------------------------------------------------------------
// What a friend does, as the picker and the friends drawer say it. Uses out for a text with the game's name.
const char *invite_state_text(const SarUiBuilder *b, const InviteFriend *f, char *out, size_t cap) {
    if (f->state == INVITE_FRIEND_ONLINE) return T(K("sfmp.invite.online", "Online"));
    if (f->state != INVITE_FRIEND_PLAYING && f->state != INVITE_FRIEND_ELSEWHERE) return T(K("sfmp.invite.offline", "Offline"));
    if (f->game[0]) return sfmp_trf(b, out, cap, K("sfmp.friends.playing_game", "Playing {game}"), "game", f->game, NULL), out;
    return f->state == INVITE_FRIEND_PLAYING ? T(K("sfmp.invite.in_game", "In the game")) : T(K("sfmp.friends.playing_other", "Playing another game"));
}

static void picker_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static const uint32_t kTone[] = {SAR_UI_TONE_OK, SAR_UI_TONE_INFO, SAR_UI_TONE_INFO, SAR_UI_TONE_DIM};
    const char *const act[] = {T(K("sfmp.invite.invite", "Invite"))};
    static InviteFriend list[100];   // the UI thread's
    int status = INVITE_FRIENDS_NONE, playing = 0, sent = 0, failed = 0;
    int n = invite_friends(list, (int)(sizeof list / sizeof list[0]), &status);
    for (int i = 0; i < n; i++) {
        playing += list[i].state == INVITE_FRIEND_PLAYING;
        sent += list[i].sent != INVITE_NOT_SENT && list[i].sent != INVITE_FAILED;
        failed += list[i].sent == INVITE_FAILED;
    }
    if (n) {
        char in_game[16], all[16];   // a plural is two keys and the mod's choice between them
        sfmp_num(in_game, sizeof in_game, playing), sfmp_num(all, sizeof all, n);
        if (playing == 1)
            SAY(SAR_UI_TONE_DIM, K("sfmp.invite.count_one", "{playing} of your {n} friends is in the game. Choose who gets the invitation."),
                "playing", in_game, "n", all);
        else
            SAY(SAR_UI_TONE_DIM, K("sfmp.invite.count_other", "{playing} of your {n} friends are in the game. Choose who gets the "
                                                              "invitation."),
                "playing", in_game, "n", all);
    } else if (status == INVITE_FRIENDS_FAILED) {
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.invite.list_failed", "The server did not give your friends list. It is asked again.")));
    } else if (status != INVITE_FRIENDS_READY) {
        b->busy(b, T(K("sfmp.invite.asking", "Asking who is around...")));
    }
    if (n || status == INVITE_FRIENDS_READY) {
        b->list_begin(b, "invite.friends", T(K("sfmp.invite.no_friends", "No friends yet: add them by gamertag in Friends (Y in the menu).")));
        for (int i = 0; i < n; i++) {
            const InviteFriend *f = &list[i];
            char id[INVITE_NAME_MAX + 4], said[200];
            const char *does = invite_state_text(b, f, said, sizeof said);
            snprintf(id, sizeof id, "f:%s", f->name);
            int state = f->state <= INVITE_FRIEND_OFFLINE ? f->state : INVITE_FRIEND_OFFLINE;
            int elsewhere = f->state == INVITE_FRIEND_ELSEWHERE;
            int going = f->sent == INVITE_SENDING || f->sent == INVITE_POSTING;
            const char *mark = f->sent == INVITE_SENT ? T(K("sfmp.invite.invited", "Invited"))
                               : going ? T(K("sfmp.invite.inviting", "Inviting..."))
                               : f->sent == INVITE_FAILED ? T(K("sfmp.invite.not_sent", "Not sent")) : NULL;
            int pressed;
            if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
                SarUiListItem it = {.size = sizeof it, .flags = going ? SAR_UI_BUSY : 0, .id = id, .title = f->name,
                                    .detail = mark ? mark : does, .subtitle = mark ? does : NULL,
                                    .icon = {.kind = SAR_UI_ICON_AVATAR, .name = f->name},
                                    .tone = f->sent == INVITE_FAILED ? SAR_UI_TONE_WARN : kTone[state],
                                    .actions = act, .n_actions = f->sent == INVITE_SENT || going || elsewhere ? 0 : 1};
                pressed = b->list_item2(b, &it);
            } else {
                pressed = b->list_item(b, id, f->name, mark ? mark : does, NULL, SAR_UI_BADGE_NONE, act, elsewhere ? 0 : 1);
            }
            if (pressed && !elsewhere) invite_send_to(f->name);
        }
        b->list_end(b);
    }
    if (failed)
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.invite.failed", "The server did not take an invitation (too many in an hour, or no "
                                                               "connection). Press the friend to try again.")));
    if (b->button(b, "invite.done", sent ? T(K("sfmp.common.done", "Done")) : T(K("sfmp.common.cancel", "Cancel")), SAR_UI_BUTTON_NORMAL)) {
        const SarUiApi *ui = g_ui;
        if (ui && g_picker) ui->popup(ui->ctx, NULL);
    }
}

int invite_ui_pick(void) {
    const SarUiApi *ui = g_ui;
    return ui && g_picker && ui->popup(ui->ctx, PAGE);
}

// ---- start --------------------------------------------------------------------------------------------------------
void invite_ui_closed(void) {
    plat_lock(&g_lock);
    g_ui = NULL;
    g_picker = 0;
    g_ring_tex = 0;
    if (g_mode == MODE_ASK) g_mode = MODE_NONE, g_n.active = 0;   // the question went with the UI
    plat_unlock(&g_lock);
}

void invite_ui_start(void) {
    const SarUiApi *ui = sar_ui_get(g_api);
    if (ui && !(ui->version >= SAR_UI_VERSION && ui->size >= offsetof(SarUiApi, on_close) + sizeof ui->on_close && ui->page && ui->toast))
        ui = NULL;
    plat_lock(&g_lock);
    memset(&g_n, 0, sizeof g_n);
    g_swallow = 0;
    g_ring_tex = 0;
    g_ui = ui;
    g_picker = 0;
    if (ui && SAR_UI_HAS(ui, SarUiApi, popup) && ui->popup) {
        static const SfmpText title = {K("sfmp.invite.title", "Invite friends")};
        static const SfmpText subtitle = {K("sfmp.invite.subtitle", "Friends in the game first")};
        SarUiPage page = {.size = sizeof page, .layout = SAR_UI_LAYOUT_CONTENT, .id = PAGE, .title = title.en,
                          .build = picker_build, .title_key = title.key, .present = SAR_UI_PRESENT_POPUP,
                          .subtitle = subtitle.en, .subtitle_key = subtitle.key};
        g_picker = ui->page(ui->ctx, &page) != 0;
    }
    // the runtime's own toast to answer during play, where it has one; else the pad's filter and the mod's bar
    int ring = ui && ui_toast_holds(ui, 1);
    int filtered = !ring && g_api->size >= offsetof(SarPluginApi, input_filter) + sizeof g_api->input_filter && g_api->input_filter &&
                   g_api->input_filter(filter, NULL);
    g_mode = ring ? MODE_RING : filtered ? MODE_HOLD : ui && SAR_UI_HAS(ui, SarUiApi, ask) && ui->ask ? MODE_ASK : MODE_NONE;
    plat_unlock(&g_lock);
    sfmp_log("invite: %s; %s", g_picker ? "INVITE FRIENDS opens the friends picker" : "no picker on this runtime (every friend is invited)",
             g_mode == MODE_RING ? "an invitation is accepted by holding OK on its notification"
             : g_mode == MODE_HOLD ? "an invitation is accepted by holding A" : g_mode == MODE_ASK ? "an invitation is answered in the menu"
                                                                                               : "an invitation is taken at once");
}
