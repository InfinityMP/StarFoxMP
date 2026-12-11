// The Discord welcome: SpaceAnimalsMP's invitation, shown once: when ONLINE BATTLE is chosen by a player not set up yet,
// before the setup (online.c), or on the first visit to the ONLINE tab's Connection page, after a setup made there (never at the game's start, never over the setup, never with every overlay). The setting discord_shown records it.
//
// On a runtime with SarUiApi.popup it is the page "welcome" as a popup, in two columns (SarUiBuilder.column, which
// makes a popup 1280 units wide): on the left the art with a dark card over it, the logo, "SpaceAnimalsMP" and Join the
// Discord; on the right the message, Not now and the address. On a runtime from before popups, or one that refuses
// the popup, it is the question it was (SarUiApi.ask).
//
// The pictures are two files of the mod's folder, read and decoded on the online core's worker (a file and a decode
// are no work for the UI thread):
//   assets/community-bg.jpg     the art under the left column, cut to the column's shape whatever its size;
//   assets/community-logo.png   the logo on the card, and the icon of the popup, of Community's card and of its entry.
// The welcome is whole without them: a plain dark ground until the art is there, or when a file is missing.
#include "sfmp.h"

#include "sar_ui.h"
#include "ui_online.h"
#include "ui_text.h"

#include "online/core.h"
#include "plat.h"

#define STBI_NO_STDIO
#include "stb_image.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE "welcome"
#define SEEN "discord_shown"

static const SfmpText kTitle = {K("sfmp.welcome.title", "Welcome to SpaceAnimalsMP")};
static const SfmpText kText = {K("sfmp.welcome.text", "Players, help and news are on SpaceAnimalsMP's Discord. The invitation stays "
                                                      "under ONLINE > Community.")};
static const SfmpText kJoin = {K("sfmp.welcome.join", "Join the Discord")};

enum { FILE_MAX = 4 << 20, SIDE_MAX = 4096 };   // a picture's file, and its side (the runtime's own limit for a texture)
enum { PIC_LOGO = 1, PIC_BG = 2 };

static int32_t g_page;         // the popup's page is registered: this runtime has popups
static int32_t g_seen;         // the welcome was shown (the setting, read once per opening of the UI)
static int32_t g_gen;          // counts the UI's openings: a picture decoded for an earlier one is not kept
static int32_t g_asked;        // PIC_*: asked of the worker (again after the UI closed)
static uint32_t g_bg, g_logo;  // their textures, 0 while there are none
static uint32_t g_white;       // white texels, for plain colour (every draw command names a texture)
static int32_t g_bg_w = 1280, g_bg_h = 720;

uint32_t ui_welcome_logo(void) { return plat_load(&g_logo); }

// ---- the pictures ---------------------------------------------------------------------------------------------------
static void page_put(const SarUiApi *ui);

static uint32_t load_texture(const SarUiApi *ui, const char *name, int32_t *w_out, int32_t *h_out) {
    char path[1100];
    const char *mod = g_api->mod_dir;
    if (!mod || !mod[0] || snprintf(path, sizeof path, "%s/assets/%s", mod, name) >= (int)sizeof path) return 0;
    uint8_t *bytes = malloc(FILE_MAX);
    if (!bytes) return 0;
    long n = plat_read_file(path, bytes, FILE_MAX);
    int w = 0, h = 0, comp = 0;
    uint8_t *rgba = NULL;
    if (n > 0 && n < FILE_MAX && stbi_info_from_memory(bytes, (int)n, &w, &h, &comp) && w > 0 && h > 0 && w <= SIDE_MAX &&
        h <= SIDE_MAX)
        rgba = stbi_load_from_memory(bytes, (int)n, &w, &h, &comp, 4);
    free(bytes);
    if (!rgba) {
        sfmp_log("welcome: %s is not shown (missing, not a JPEG or PNG, or over %d pixels a side)", path, SIDE_MAX);
        return 0;
    }
    uint32_t tex = ui->texture_create(ui->ctx, w, h, rgba, w * 4, 0);
    stbi_image_free(rgba);
    if (tex && w_out) *w_out = w, *h_out = h;
    return tex;
}

// 1 kept; 0 when the UI closed (or opened again) while the picture was decoded: the texture is given back.
static int keep(const SarUiApi *ui, int gen, uint32_t *slot, uint32_t tex) {
    if (gen == plat_load(&g_gen) && ui_api() == ui) {
        plat_store(slot, tex);
        return 1;
    }
    if (ui->texture_destroy) ui->texture_destroy(ui->ctx, tex);
    return 0;
}

static void job_pictures(void *arg) {
    int which = (int)((intptr_t)arg & 3), gen = (int)((intptr_t)arg >> 2);
    const SarUiApi *ui = ui_api();
    if (!ui || gen != plat_load(&g_gen)) return;
    if (which & PIC_LOGO) {
        uint32_t t = load_texture(ui, "community-logo.png", NULL, NULL);
        if (t && keep(ui, gen, &g_logo, t)) {   // the logo is also the popup's icon and Community's
            page_put(ui);
            ui_nav_icons();
        }
    }
    if (which & PIC_BG) {
        int32_t w = 0, h = 0;
        uint32_t t = load_texture(ui, "community-bg.jpg", &w, &h);
        if (t) {
            plat_store(&g_bg_w, w), plat_store(&g_bg_h, h);
            keep(ui, gen, &g_bg, t);
        }
    }
    ui_invalidate();
}

// Asks the worker for the pictures not asked for yet. The logo is small and shows in the sidebar, so it is read
// early (ui_nav_sync); the art only once the welcome is to be shown. Any thread.
static void pictures(int which) {
    const SarUiApi *ui = ui_api();
    if (!ui || !ui->texture_create) return;
    int32_t asked = plat_load(&g_asked), want = which & ~asked;
    if (!want || !__atomic_compare_exchange_n(&g_asked, &asked, asked | want, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
    if (!online_core_post(job_pictures, (void *)(intptr_t)(want | plat_load(&g_gen) << 2)))
        __atomic_and_fetch(&g_asked, ~want, __ATOMIC_SEQ_CST);   // the worker does not run yet: asked again later
}

void ui_welcome_pictures(void) { pictures(PIC_LOGO); }

// ---- the left column's ground: the art over the column's whole box, cut to its shape, and a dark card over it inside
// the column's inset, where the column's descriptors (the dark palette: SAR_UI_COLUMN_DARK) sit
enum { CARD_INSET = 40, CARD_MARGIN = 22, LOGO_SIDE = 112 };   // units: the column's inset; the card's edge inside the box
#define RGBA(r, g, b, a) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))

typedef struct Quads {
    SarDrawVert vtx[2 * 4];
    uint16_t idx[2 * 6];
    SarDrawCmd cmd[2];
    uint32_t n;
} Quads;

static void quad(Quads *q, uint32_t texture, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                 uint32_t col, float w, float h) {
    if (!texture || q->n >= 2) return;   // (a command without a texture of the mod's is left out by the runtime anyway)
    uint16_t base = (uint16_t)(q->n * 4);
    SarDrawVert *v = &q->vtx[base];
    uint16_t *i = &q->idx[q->n * 6];
    v[0] = (SarDrawVert){x0, y0, u0, v0, col};
    v[1] = (SarDrawVert){x1, y0, u1, v0, col};
    v[2] = (SarDrawVert){x1, y1, u1, v1, col};
    v[3] = (SarDrawVert){x0, y1, u0, v1, col};
    i[0] = base, i[1] = (uint16_t)(base + 1), i[2] = (uint16_t)(base + 2);
    i[3] = base, i[4] = (uint16_t)(base + 2), i[5] = (uint16_t)(base + 3);
    q->cmd[q->n] = (SarDrawCmd){.clip = {0, 0, w, h}, .texture = texture, .idx_offset = q->n * 6, .idx_count = 6};
    q->n++;
}

// The part of a picture pw x ph that covers a box w x h without bending it: its middle band, or its middle column.
void ui_welcome_cover(float w, float h, float pw, float ph, float uv[4]) {
    float box = w / h, pic = pw / ph;
    uv[0] = 0, uv[1] = 0, uv[2] = 1, uv[3] = 1;
    if (box > pic) uv[1] = (1 - pic / box) / 2, uv[3] = 1 - uv[1];   // wider than the picture
    else uv[0] = (1 - box / pic) / 2, uv[2] = 1 - uv[0];
}

static void draw_card(const SarUiCanvas *c, void *user) {
    (void)user;
    Quads q = {.n = 0};
    const float W = c->width, H = c->height;
    const uint32_t white = plat_load(&g_white), bg = plat_load(&g_bg);
    const int32_t pw = plat_load(&g_bg_w), ph = plat_load(&g_bg_h);
    if (!c->triangles || !(W > 0) || !(H > 0)) return;
    if (bg && pw > 0 && ph > 0) {
        float uv[4];
        ui_welcome_cover(W, H, (float)pw, (float)ph, uv);
        quad(&q, bg, 0, 0, W, H, uv[0], uv[1], uv[2], uv[3], RGBA(255, 255, 255, 255), W, H);
    } else {
        quad(&q, white, 0, 0, W, H, 0, 0, 1, 1, RGBA(8, 10, 32, 255), W, H);
    }
    // no card over the art: the picture is dark in the middle, where the logo, the texts and Join sit
    if (!q.n) return;
    SarDrawList list = {.vtx = q.vtx, .idx = q.idx, .cmd = q.cmd, .n_vtx = q.n * 4, .n_idx = q.n * 6, .n_cmd = q.n};
    c->triangles(c, &list, 1);
}

static uint32_t white_texture(void) {   // the UI thread's (a build)
    uint32_t tex = plat_load(&g_white);
    const SarUiApi *ui = ui_api();
    if (!tex && ui && ui->texture_create) {
        uint8_t px[2 * 2 * 4];
        memset(px, 255, sizeof px);
        tex = ui->texture_create(ui->ctx, 2, 2, px, 2 * 4, 0);
        plat_store(&g_white, tex);
    }
    return tex;
}

// ---- the popup ------------------------------------------------------------------------------------------------------
// The welcome is done (Join or Not now): the popup closes, and the runtime takes down the overlay it brought up for it.
static void done(void) {
    const SarUiApi *ui = ui_api();
    if (ui && SAR_UI_HAS(ui, SarUiApi, popup) && ui->popup) ui->popup(ui->ctx, NULL);
    if (online_sign_in_held()) ui_open_online();   // ONLINE BATTLE brought it up: the setup is next
}

static const char *address(const char *url) {   // as a player reads it: discord.gg/...
    return !strncmp(url, "https://", 8) ? url + 8 : url;
}

static void build_columns(const SarUiBuilder *b, const char *url) {
    const uint32_t logo = plat_load(&g_logo), white = white_texture();
    // without a texture nothing would be drawn under the column: it then keeps the player's theme
    const int ground = white || plat_load(&g_bg);
    b->column(b, &(SarUiColumn){.size = sizeof(SarUiColumn), .weight = 1.1f, .align = SAR_UI_ALIGN_CENTER, .inset = CARD_INSET,
                                .background = ground ? draw_card : NULL, .flags = ground ? SAR_UI_COLUMN_DARK : 0});
    b->spacer(b, 28);
    if (logo) b->image(b, logo, LOGO_SIDE, LOGO_SIDE);
    b->spacer(b, 14);
    b->text(b, SAR_UI_TONE_NORMAL, T(K("sfmp.welcome.invited", "You're invited")));
    b->heading(b, "SpaceAnimalsMP");   // the mod's name: never translated
    b->spacer(b, 22);
    if (b->button(b, "welcome.join", sfmp_tr(b, kJoin.key, kJoin.en), SAR_UI_BUTTON_PRIMARY)) {
        ui_open_url(url);
        done();
    }
    b->spacer(b, 28);
    b->column(b, &(SarUiColumn){.size = sizeof(SarUiColumn), .weight = 1, .align = SAR_UI_ALIGN_START});
    b->section(b, T(K("sfmp.welcome.heading", "SpaceAnimalsMP on Discord")));
    b->text(b, SAR_UI_TONE_NORMAL, sfmp_tr(b, kText.key, kText.en));
    b->spacer(b, 16);
    if (b->button(b, "welcome.later", T(K("sfmp.welcome.later", "Not now")), SAR_UI_BUTTON_NORMAL)) done();
    b->spacer(b, 8);
    b->text(b, SAR_UI_TONE_DIM, address(url));
    b->columns_end(b);
}

static int has_columns(const SarUiBuilder *b) {
    return SAR_UI_HAS(b, SarUiBuilder, heading) && b->column && b->columns_end && b->heading && b->spacer && b->image;
}

static void build(const SarUiBuilder *b, void *user) {
    (void)user;
    const char *url = features_discord();
    ui_shown(UI_SEEN_WELCOME);
    pictures(PIC_LOGO | PIC_BG);
    if (has_columns(b)) {
        build_columns(b, url);
        return;
    }
    b->section(b, T(K("sfmp.welcome.heading", "SpaceAnimalsMP on Discord")));   // a popup without columns: one under another
    b->text(b, SAR_UI_TONE_NORMAL, sfmp_tr(b, kText.key, kText.en));
    if (b->button(b, "welcome.join", sfmp_tr(b, kJoin.key, kJoin.en), SAR_UI_BUTTON_PRIMARY)) {
        ui_open_url(url);
        done();
    }
    if (b->button(b, "welcome.later", T(K("sfmp.welcome.later", "Not now")), SAR_UI_BUTTON_NORMAL)) done();
    b->text(b, SAR_UI_TONE_DIM, address(url));
}

static void page_put(const SarUiApi *ui) {
    const uint32_t logo = plat_load(&g_logo);
    SarUiPage page = {.size = sizeof page, .layout = SAR_UI_LAYOUT_CONTENT, .id = PAGE, .title = kTitle.en, .build = build,
                      .title_key = kTitle.key, .present = SAR_UI_PRESENT_POPUP,
                      .icon = {.kind = logo ? SAR_UI_ICON_TEXTURE : SAR_UI_ICON_NONE, .texture = logo}};
    plat_store(&g_page, ui->page(ui->ctx, &page) != 0);
}

// ---- the question, where the runtime has no popup -------------------------------------------------------------------
static void answered(void *user, const char *id, int32_t answer) {
    (void)user, (void)id;
    if (answer == 0) ui_open_url(features_discord());
}

// A question is worded when it is sent: in the menu language of that moment.
static int ask(const SarUiApi *ui) {
    const char *const answers[] = {sfmp_tr(NULL, kJoin.key, kJoin.en)};
    if (!SAR_UI_HAS(ui, SarUiApi, ask) || !ui->ask) return 0;
    SarUiAsk q = {.size = sizeof q, .style = SAR_UI_BUTTON_PRIMARY, .id = "discord", .title = sfmp_tr(NULL, kTitle.key, kTitle.en),
                  .text = sfmp_tr(NULL, kText.key, kText.en), .answers = answers, .n_answers = 1, .answer = answered};
    return ui->ask(ui->ctx, &q);
}

// ---- once -----------------------------------------------------------------------------------------------------------
static int unseen(const SarUiApi *ui) {
    const char *url = features_discord();
    char v[8] = "";
    if (!ui || !url || !url[0] || plat_load(&g_seen)) return 0;
    if (!g_api->setting_get || !g_api->setting_get(SEEN, v, sizeof v) || strcmp(v, "1")) return 1;
    plat_store(&g_seen, 1);
    return 0;
}
static void seen(void) {
    plat_store(&g_seen, 1);
    if (g_api->setting_set) g_api->setting_set(SEEN, "1");
}
// Called by the build of the ONLINE tab's start entry once connected (Connection): the UI thread.
void ui_discord_first_visit(void) {
    const SarUiApi *ui = ui_api();
    if (ui_welcome_show() || !unseen(ui) || !ask(ui)) return;
    seen();
}
// ONLINE BATTLE of a player not set up yet: the popup first (online.c). Any thread.
int ui_welcome_show(void) {
    const SarUiApi *ui = ui_api();
    if (!unseen(ui) || !plat_load(&g_page)) return 0;
    pictures(PIC_LOGO | PIC_BG);
    if (!ui->popup(ui->ctx, PAGE)) return 0;   // refused (the runtime's classic menu shows no mod's page)
    seen();
    return 1;
}

// ---- start ----------------------------------------------------------------------------------------------------------
static void forget(void) {
    __atomic_add_fetch(&g_gen, 1, __ATOMIC_SEQ_CST);
    plat_store(&g_page, 0);
    plat_store(&g_asked, 0);
    plat_store(&g_bg, 0);
    plat_store(&g_logo, 0);
    plat_store(&g_white, 0);
    plat_store(&g_seen, 0);
}

// The runtime closed the mod's UI: its textures went with the registrations.
void ui_welcome_closed(void) { forget(); }

int ui_welcome_register(const SarUiApi *ui) {
    forget();
    if (SAR_UI_HAS(ui, SarUiApi, popup) && ui->popup) page_put(ui);
    return plat_load(&g_page);
}
