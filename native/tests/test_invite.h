// invite.c and invite_ui.c: the friends picker and the notification held to accept, against the fake "ui" extension
// and a fake input_filter. Part of test_plugin.c (included after its fake runtime and fake UI).
#include "seatapi.h"

void invite_friends_set(const SeatApiFriends *f);
size_t invite_post_body(char *json, size_t cap, const char *game);
void invite_posted(int ok);
void invite_deliver(const char *from, const unsigned char *data, size_t len);
void invite_reset(void);

static SarPadFn g_pad_fn;
static SarUiBuildFn g_inv_build;
static uint32_t g_inv_present;
static int g_popups, g_popup_closed, g_toasts, g_toast_removed, g_ask_removed, g_tex_made, g_tex_updates;
static char g_toast_title[128], g_toast_text[256];
static float g_toast_seconds;
static uint32_t g_toast_icon;

static int fk_input_filter(SarPadFn f, void *user) { (void)user; g_pad_fn = f; return 1; }
static int fi_page(void *ctx, const SarUiPage *p) {
    (void)ctx;
    g_inv_build = p->build;
    g_inv_present = p->present;
    return !strcmp(p->id, "invite") && p->layout == SAR_UI_LAYOUT_CONTENT && p->title != NULL;
}
static int fi_popup(void *ctx, const char *id) {
    (void)ctx;
    if (id) g_popups += !strcmp(id, "invite");
    else g_popup_closed++;
    return 1;
}
static int g_holds_want;   // the next invite_runtime is one whose toasts are answered during play
static int fi_toast(void *ctx, const SarUiToast *t) {
    (void)ctx;
    int asked;
    if (toast_asked(t, &asked)) return asked;
    toast_keep(t);
    g_toasts++;
    snprintf(g_toast_title, sizeof g_toast_title, "%s", t->title);
    snprintf(g_toast_text, sizeof g_toast_text, "%s", t->text);
    g_toast_seconds = t->seconds;
    g_toast_icon = t->icon.kind == SAR_UI_ICON_TEXTURE ? t->icon.texture : 0;
    return t->id && !strcmp(t->id, "invite");
}
static int fi_remove(void *ctx, uint32_t kind, const char *id) {
    (void)ctx;
    if (id && !strcmp(id, "sfmp.probe")) return 1;   // the mod's question about the toasts, taken back
    g_toast_removed += kind == SAR_UI_TOAST;
    g_ask_removed += kind == SAR_UI_ASK;
    return 1;
}
static uint32_t fi_texture_create(void *ctx, int w, int h, const uint8_t *rgba, int row, int flags) {
    (void)ctx; (void)flags;
    g_tex_made += w == 64 && h == 64 && row == 256 && rgba != NULL;
    return 7;
}
static int fi_texture_update(void *ctx, uint32_t tex, const uint8_t *rgba, int row) {
    (void)ctx; (void)rgba; (void)row;
    g_tex_updates += tex == 7;
    return 1;
}

// A runtime with the picker's popup, toasts, textures and the pad's filter; the mod's invitation screens started on it.
static void invite_runtime(int popup, int filter, int ui) {
    ui_reset();
    g_holds = g_holds_want;
    g_ui_fake.open_entry = g_holds ? fu_open_entry : NULL;   // the marker of the runtime with hold toasts
    g_ui_on = ui;
    g_ui_fake.page = fi_page; g_ui_fake.toast = fi_toast; g_ui_fake.remove = fi_remove; g_ui_fake.popup = fi_popup;
    g_ui_fake.texture_create = fi_texture_create; g_ui_fake.texture_update = fi_texture_update;
    if (!popup) g_ui_fake.size = offsetof(SarUiApi, popup);
    g_api_fake.input_filter = filter ? fk_input_filter : NULL;
    g_api = &g_api_fake;
    g_pad_fn = NULL; g_inv_build = NULL;
    g_popups = g_popup_closed = g_toasts = g_toast_removed = g_ask_removed = g_tex_made = g_tex_updates = 0;
    g_toast_title[0] = g_toast_text[0] = 0;
    invite_reset();
    invite_ui_start();
}

// One build of the picker; what the player pressed is used up by it.
static void picker(void) {
    SarUiBuilder b = {0};
    b.size = sizeof b; b.host = SAR_UI_HOST_GAME; b.scale = 1; b.language = "en";
    b.section = fb_section; b.text = fb_text; b.busy = fb_busy; b.button = fb_button;
    b.list_begin = fb_list_begin; b.list_item = fb_list_item; b.list_item2 = fb_list_item2; b.list_end = fb_list_end;
    memset(&g_built, 0, sizeof g_built);
    g_text[0] = 0;
    CHECK(g_inv_build != NULL);
    if (g_inv_build) g_inv_build(&b, NULL);
    g_press = NULL;
}

// n frames of player 1's pad with these buttons; what the game would read of the last one.
static uint64_t pad_frames(uint64_t buttons, int n) {
    SarPad p = {.size = sizeof p};
    for (int i = 0; i < n && g_pad_fn; i++) {
        p.buttons = buttons;
        g_pad_fn(&p, NULL);
    }
    return p.buttons;
}

static void add_friend(SeatApiFriends *f, const char *name, const char *state) {
    snprintf(f->friends[f->nfriends].name, sizeof f->friends[0].name, "%s", name);
    snprintf(f->friends[f->nfriends++].state, sizeof f->friends[0].state, "%s", state);
}

static void test_invite_ui(void) {
    const uint64_t A = 1ull << SAR_PAD_A, B = 1ull << SAR_PAD_B, X = 1ull << SAR_PAD_X;
    static const unsigned char data[4] = {0x0a, 0x0b, 0x0c, 0x0d};
    unsigned char out[8];
    char json[4096], from[32];
    static InviteFriend list[8];
    static SeatApiFriends f;
    int status;

    // the hold: a button already down does not count, a second of A accepts, letting go starts over, B declines
    InviteHold h = {0};
    for (int i = 0; i < 200; i++) CHECK(invite_hold_step(&h, 1, 0) == INVITE_HOLD_IDLE);
    CHECK(invite_hold_step(&h, 0, 0) == INVITE_HOLD_IDLE && h.armed);
    for (int i = 0; i < INVITE_HOLD_FRAMES - 1; i++) CHECK(invite_hold_step(&h, 1, 0) == INVITE_HOLD_IDLE);
    CHECK(invite_hold_step(&h, 0, 0) == INVITE_HOLD_IDLE && h.frames == 0);
    for (int i = 0; i < INVITE_HOLD_FRAMES - 1; i++) CHECK(invite_hold_step(&h, 1, 0) == INVITE_HOLD_IDLE);
    CHECK(invite_hold_step(&h, 1, 0) == INVITE_HOLD_ACCEPT);
    h = (InviteHold){.armed = 1};
    CHECK(invite_hold_step(&h, 1, 1) == INVITE_HOLD_DECLINE);

    // the ring: nothing outside it, the letter in the middle, and half a hold fills its right half
    static uint8_t px[64 * 64 * 4];
    invite_ring_draw(px, 64, 0.5f);
    #define PX(x, y) (px + ((y) * 64 + (x)) * 4)
    CHECK(PX(0, 0)[3] == 0 && PX(63, 63)[3] == 0);
    CHECK(PX(59, 32)[1] == 212 && PX(59, 32)[3] == 255);                 // three o'clock: filled
    CHECK(PX(4, 32)[0] == 255 && PX(4, 32)[3] == 70);                    // nine o'clock: the track
    CHECK(PX(32, 30)[0] == 255 && PX(32, 30)[3] == 255);                 // the A's bar
    CHECK(PX(32, 34)[0] == 24 && PX(32, 34)[3] == 235);                  // between its legs: the disc
    invite_ring_draw(px, 64, 0);
    CHECK(PX(59, 32)[3] == 70 && PX(34, 3)[3] == 70);
    invite_ring_draw(px, 64, 1);
    CHECK(PX(4, 32)[1] == 212 && PX(30, 3)[1] == 212);
    #undef PX

    // the picker: INVITE FRIENDS holds the invitation and opens the popup; nothing is sent until a friend is chosen
    invite_runtime(1, 1, 1);
    CHECK(g_inv_build != NULL && g_inv_present == SAR_UI_PRESENT_POPUP && g_pad_fn != NULL && invite_ui_can_ask());
    invite_begin(data, 3);
    CHECK(g_popups == 1 && invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);
    picker();
    CHECK(g_built.busy == 1 && g_built.items == 0);                      // the list is on its way
    add_friend(&f, "zoe", "offline");
    add_friend(&f, "Bia", "online");
    add_friend(&f, "cid", "playing");
    add_friend(&f, "dan", "online");
    add_friend(&f, "Ana", "playing");
    invite_friends_set(&f);
    CHECK(invite_friends(list, 8, &status) == 5 && status == INVITE_FRIENDS_READY);
    CHECK(!strcmp(list[0].name, "Ana") && !strcmp(list[1].name, "cid") && list[1].state == INVITE_FRIEND_PLAYING);
    CHECK(!strcmp(list[2].name, "Bia") && !strcmp(list[3].name, "dan") && list[3].state == INVITE_FRIEND_ONLINE);
    CHECK(!strcmp(list[4].name, "zoe") && list[4].state == INVITE_FRIEND_OFFLINE);
    picker();
    CHECK(g_built.items == 5 && g_built.busy == 0 && strstr(g_text, "2 of your 5 friends are in the game") != NULL);
    const char *ana = strstr(g_text, "Ana\n"), *cid = strstr(g_text, "cid\n"), *bia = strstr(g_text, "Bia\n"), *zoe = strstr(g_text, "zoe\n");
    CHECK(ana && cid && bia && zoe && ana < cid && cid < bia && bia < zoe);
    CHECK(strstr(g_text, "Cancel") != NULL && invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);
    // an Identity Provider says the game: who plays another one is not in this one, and gets no invitation to it
    static SeatApiFriends g;
    g = f;
    for (int i = 0; i < g.nfriends; i++) {
        int ana_ = !strcmp(g.friends[i].name, "Ana"), cid_ = !strcmp(g.friends[i].name, "cid");
        if (ana_) strcpy(g.friends[i].game, "spaceanimalsmp"), strcpy(g.friends[i].game_name, "SpaceAnimalsMP");
        if (cid_) strcpy(g.friends[i].game, "mkwmp"), strcpy(g.friends[i].game_name, "MKW");
    }
    invite_friends_set(&g);
    CHECK(invite_friends(list, 8, &status) == 5 && !strcmp(list[3].name, "cid") && list[3].state == INVITE_FRIEND_ELSEWHERE);
    CHECK(!strcmp(list[0].name, "Ana") && list[0].state == INVITE_FRIEND_PLAYING);
    for (int i = 0; i < g.nfriends; i++)   // a mod up to 0.3.0 names this game by its old id
        if (!strcmp(g.friends[i].name, "Ana")) strcpy(g.friends[i].game, "starfoxmp");
    invite_friends_set(&g);
    CHECK(invite_friends(list, 8, &status) == 5 && !strcmp(list[0].name, "Ana") && list[0].state == INVITE_FRIEND_PLAYING);
    g_press = "f:cid";
    picker();
    CHECK(strstr(g_text, "1 of your 5 friends is in the game") && strstr(g_text, "Playing SpaceAnimalsMP") && strstr(g_text, "Playing MKW"));
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);
    for (int i = 0; i < g.nfriends; i++) g.friends[i].game_name[0] = 0;
    invite_friends_set(&g);
    picker();
    CHECK(strstr(g_text, "In the game") && strstr(g_text, "Playing another game"));
    invite_friends_set(&f);
    g_press = "f:cid";
    picker();
    g_press = "f:zoe";
    picker();
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") > 0 && !strcmp(json, "{\"to\":[\"cid\",\"zoe\"],\"game\":\"spaceanimalsmp\",\"data\":\"0a0b0c\"}"));
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);                     // on its way: not sent twice
    invite_posted(1);
    invite_friends(list, 8, &status);
    CHECK(list[1].sent == INVITE_SENT && list[4].sent == INVITE_SENT && list[0].sent == INVITE_NOT_SENT);
    g_press = "f:cid";                                                   // invited already: nothing more goes
    picker();
    CHECK(strstr(g_text, "Done") != NULL && invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);
    g_press = "f:Bia";                                                   // a refusal of the server's can be tried again
    picker();
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") > 0 && strstr(json, "[\"Bia\"]") != NULL);
    invite_posted(0);
    picker();
    CHECK(strstr(g_text, "did not take an invitation") != NULL);
    g_press = "f:Bia";
    picker();
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") > 0);
    invite_posted(-1);                                                   // the token lapsed: the same friend again
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") > 0 && strstr(json, "[\"Bia\"]") != NULL);
    invite_posted(1);
    g_press = "invite.done";
    picker();
    CHECK(g_popup_closed == 1);
    // a new invitation: nobody has it yet, and closing the picker without a choice sends nothing
    invite_begin(data, 4);
    CHECK(g_popups == 2 && invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);
    invite_friends(list, 8, &status);
    CHECK(list[1].sent == INVITE_NOT_SENT && list[2].sent == INVITE_NOT_SENT);
    CHECK(invite_send_to("nobody") == 0 && invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);

    // a runtime without popups: every friend, as before
    invite_runtime(0, 1, 1);
    CHECK(g_inv_build == NULL);
    invite_begin(data, 2);
    CHECK(g_popups == 0 && invite_post_body(json, sizeof json, "spaceanimalsmp") > 0 && !strcmp(json, "{\"to\":[],\"game\":\"spaceanimalsmp\",\"data\":\"0a0b\"}"));
    invite_posted(1);
    CHECK(invite_post_body(json, sizeof json, "spaceanimalsmp") == 0);

    // the notification: an invitation waits for the player; A held a second hands it to the game
    invite_runtime(1, 1, 1);
    uint64_t now = plat_ms();
    pad_frames(A, 1);                                                    // A is down when the invitation comes
    invite_deliver("FoxMcCloud", data, 4);
    CHECK(!invite_pending() && invite_incoming(from, sizeof from) && !strcmp(from, "FoxMcCloud"));
    invite_ui_tick(now);
    CHECK(g_toasts == 1 && strstr(g_toast_title, "FoxMcCloud invites you") != NULL);
    CHECK(strstr(g_toast_text, "Hold A to accept  [------------]") != NULL && strstr(g_toast_text, "B: decline") != NULL);
    CHECK(g_tex_made == 1 && g_toast_icon == 7 && g_toast_seconds > 19 && g_toast_seconds < 21);
    CHECK(pad_frames(A | X, 120) == (A | X) && !invite_pending());       // still the game's A: no accident
    CHECK(pad_frames(X, 1) == X);
    CHECK(pad_frames(A | X, 30) == X && !invite_pending());              // now the notification's
    CHECK(strstr(g_toast_text, "[######------]") != NULL && g_tex_updates >= 10);
    pad_frames(0, 1);
    CHECK(pad_frames(A, 1) == 0 && strstr(g_toast_text, "[------------]") != NULL);
    pad_frames(A, INVITE_HOLD_FRAMES - 2);
    CHECK(!invite_pending() && strstr(g_toast_text, "[###########-]") != NULL);
    pad_frames(A, 1);
    CHECK(invite_pending() && !invite_incoming(from, sizeof from) && strstr(g_toast_title, "Joining FoxMcCloud") != NULL);
    CHECK(invite_pop(out, sizeof out) == 4 && !memcmp(out, data, 4) && !invite_pending());
    CHECK(pad_frames(A | X, 5) == X);                                    // the hold's end is not the game's either
    pad_frames(0, 1);
    CHECK(pad_frames(A | B, 1) == (A | B));

    // B declines; two invitations show one after the other, a friend's newer one in place of its older one
    invite_deliver("Falco", data, 2);
    invite_deliver("Slippy", data, 3);
    invite_deliver("Falco", data, 4);
    invite_ui_tick(now);
    CHECK(strstr(g_toast_title, "Falco") != NULL);
    pad_frames(0, 1);
    CHECK(pad_frames(B, 1) == 0 && g_toast_removed == 1 && !invite_pending());
    pad_frames(0, 1);
    invite_ui_tick(now);
    CHECK(strstr(g_toast_title, "Slippy") != NULL);
    pad_frames(0, 1);
    pad_frames(A, INVITE_HOLD_FRAMES);
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 3);
    invite_ui_tick(now);
    CHECK(!invite_incoming(from, sizeof from));

    // not answered: it goes after 20 s and the game never hears of it
    pad_frames(0, 1);
    invite_deliver("Peppy", data, 4);
    invite_ui_tick(now);
    invite_ui_tick(now + 19000);
    CHECK(invite_incoming(from, sizeof from) && g_toast_removed == 1);
    invite_ui_tick(now + 20000);
    CHECK(!invite_incoming(from, sizeof from) && !invite_pending() && g_toast_removed == 2);

    // a runtime whose toasts are answered during play: its ring and its buttons; the mod filters no pad, draws no bar
    g_holds_want = 1;
    invite_runtime(1, 1, 1);
    g_holds_want = 0;
    CHECK(g_pad_fn == NULL && invite_ui_can_ask());
    invite_deliver("FoxMcCloud", data, 4);
    invite_ui_tick(now);
    CHECK(g_toasts == 1 && strstr(g_toast_title, "FoxMcCloud invites you") != NULL && strstr(g_toast_text, "Hold A") == NULL);
    CHECK(g_tex_made == 0 && g_toast_seconds > 19 && g_toast_seconds < 21 && !invite_pending());
    CHECK(g_toast_hold == SAR_UI_BUTTON_A && g_toast_dismiss == SAR_UI_BUTTON_B && g_toast_hold_cb != NULL && g_toast_gone_cb != NULL);
    if (g_toast_hold_cb) g_toast_hold_cb(g_toast_user);                  // held to the end: the game gets it
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 4 && strstr(g_toast_title, "Joining FoxMcCloud") != NULL);
    invite_deliver("Falco", data, 2);
    invite_ui_tick(now);
    CHECK(strstr(g_toast_title, "Falco") != NULL);
    void *falco = g_toast_user;
    if (g_toast_gone_cb) g_toast_gone_cb(falco);                         // Back: declined, and nothing of the mod's to remove
    CHECK(!invite_pending() && !invite_incoming(from, sizeof from) && g_toast_removed == 0);
    invite_deliver("Slippy", data, 3);
    invite_ui_tick(now);
    if (g_toast_gone_cb) g_toast_gone_cb(falco);                         // an earlier toast's word is not about this one
    CHECK(invite_incoming(from, sizeof from) && !strcmp(from, "Slippy"));
    if (g_toast_hold_cb) g_toast_hold_cb(g_toast_user);
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 3);
    invite_deliver("Peppy", data, 4);                                    // the runtime never says: it still ends
    invite_ui_tick(now);
    invite_ui_tick(now + 24000);
    CHECK(!invite_incoming(from, sizeof from) && !invite_pending());

    // a runtime without input_filter: the toast points at the menu, where a question takes the answer
    invite_runtime(1, 0, 1);
    CHECK(invite_ui_can_ask());
    g_nasked = 0;
    invite_deliver("FoxMcCloud", data, 4);
    invite_ui_tick(now);
    CHECK(g_nasked == 1 && !strcmp(g_ask_id, "invite") && strstr(g_toast_text, "Open the menu") != NULL && !invite_pending());
    if (g_ask_cb) g_ask_cb(NULL, "invite", 0);
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 4);
    invite_deliver("FoxMcCloud", data, 4);
    invite_ui_tick(now);
    if (g_ask_cb) g_ask_cb(NULL, "invite", -1);
    CHECK(!invite_pending() && !invite_incoming(from, sizeof from));
    invite_deliver("FoxMcCloud", data, 4);
    invite_ui_tick(now);
    invite_ui_tick(now + 60000);
    CHECK(!invite_pending() && !invite_incoming(from, sizeof from) && g_ask_removed == 1);

    // no "ui" extension, but the pad: the runtime's notice line says the same, and the hold still decides
    invite_runtime(1, 1, 0);
    CHECK(invite_ui_can_ask());
    invite_deliver("FoxMcCloud", data, 4);
    invite_ui_tick(now);
    CHECK(strstr(g_notice, "FoxMcCloud invites you: Hold A to accept") != NULL && !invite_pending());
    pad_frames(0, 1);
    pad_frames(A, INVITE_HOLD_FRAMES);
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 4 && strstr(g_notice, "Joining FoxMcCloud") != NULL);
    pad_frames(0, 1);

    // neither: the invitation goes to the game at once, as before there was a notification
    invite_runtime(1, 0, 0);
    CHECK(!invite_ui_can_ask());
    invite_deliver("FoxMcCloud", data, 4);
    CHECK(invite_pending() && invite_pop(out, sizeof out) == 4);
    invite_reset();
}
