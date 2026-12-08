// StarFoxMP > Servers and StarFoxMP > Profile: how the player sets online play up, in the model of MKWMP's Options >
// Servers and Options > Profile (its ui/page_servers.c and ui/page_profile.c).
//
//   Servers   the provider (who runs the servers: one today, a list), the server in use, an address typed, and the
//             servers the provider's directory lists, with each one's delay and players, nearest first
//   Profile   the gamertag on the server in use: register one (its PIN is shown once, there and then), or bring one
//             back with its PIN; check the sign-in, sign out, delete
//
// A build only copies state (servers_view, the online core's snapshot) and formats text; what the player asks for is
// queued in the mod core (online/servers.c, online/account.c, online/providers.c), whose worker does the rest and has
// the page built again. The PIN is shown by one line, right after a registration, until the player says they have it:
// it is in no log and no other text.
#include "ui_online.h"

#include "sfmp.h"
#include "ui_text.h"

#include "online/account.h"
#include "online/core.h"
#include "online/providers.h"
#include "online/servers.h"
#include "seatapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char *text_of(const SarUiBuilder *b, const SfmpText *t) { return sfmp_tr(b, t->key, t->en); }
static void disabled(const SarUiBuilder *b, int on) {
    if (b->disabled) b->disabled(b, on);
}
static int setting_is(const char *key, const char *value) {
    char v[64] = "";
    return g_api->setting_get && g_api->setting_get(key, v, sizeof v) && !strcmp(v, value);
}
// A text row with the on-screen keyboard's rule where the runtime has row_text2.
static int row_text(const SarUiBuilder *b, const char *id, const char *label, const char *hint, char *buf, int cap,
                    const SarUiTextRule *rule) {
    if (SAR_UI_HAS(b, SarUiBuilder, row_text2) && b->row_text2) return b->row_text2(b, id, label, hint, buf, cap, rule);
    return b->row_text(b, id, label, hint, buf, cap, rule ? rule->flags : 0);
}
// A question with one answer and Cancel: 0 still asked, 1 the answer, -1 not that. On a runtime without questions
// the page turns into it (a line, the answer's button, Cancel).
static int confirm(const SarUiBuilder *b, const char *id, const char *title, const char *text, const char *yes) {
    if (SAR_UI_HAS(b, SarUiBuilder, ask) && b->ask) {
        const char *const answers[] = {yes};
        int r = b->ask(b, id, title, text, answers, 1, SAR_UI_BUTTON_DANGER);
        return r == 1 ? 1 : r ? -1 : 0;
    }
    char cancel[80];
    snprintf(cancel, sizeof cancel, "%s.cancel", id);
    b->section(b, title);
    b->text(b, SAR_UI_TONE_WARN, text);
    if (b->button(b, id, yes, SAR_UI_BUTTON_DANGER)) return 1;
    return b->button(b, cancel, T(K("sfmp.common.cancel", "Cancel")), SAR_UI_BUTTON_NORMAL) ? -1 : 0;
}

// The game takes its account when it signs in: until then a change is this run's (seat.c seat_apply).
static const SfmpText kNextStart = {K("sfmp.profile.next_start", "The game signed in already: this takes effect the next time it starts.")};

// ---- Servers --------------------------------------------------------------------------------------------------------
enum { SAID_NONE, SAID_LOCKED, SAID_NO_SUCH, SAID_BAD, SAID_WORKER, SAID_ONLINE_ON };
static const SfmpText kSaid[] = {
    {"", ""},
    {K("sfmp.srv.said_locked", "Online play started with this setup: start the game again to change it.")},
    {K("sfmp.srv.said_gone", "That server is not in the list any more.")},
    {K("sfmp.srv.said_bad", "That address cannot be used.")},
    {K("sfmp.srv.said_worker", "The mod's worker does not run: nothing can be asked now.")},
    {K("sfmp.srv.said_online_on", "Online play is on from the next start of the game.")},
};

static struct {
    int limit;                 // rows shown now
    int said;                  // SAID_*
    char typed[256];           // the address field
    char directory[256];       // the directory field
    int directory_bad, directory_synced;   // synced: the field holds the setting (read on the worker, so not at once)
} P = {.limit = SERVERS_PAGE_SIZE};

static ServersView V;          // the copy a build works on: some tens of kilobytes, not on the UI thread's stack

static int said_of(int result) {
    return result == SERVERS_LOCKED ? SAID_LOCKED : result == SERVERS_NO_SUCH ? SAID_NO_SUCH
           : result == SERVERS_BAD_ADDRESS ? SAID_BAD : SAID_NONE;
}

// The player took a server: as in MKWMP, that is choosing to play online (no server: offline).
static void took(int result) {
    P.said = said_of(result);
    if (result != SERVERS_OK || setting_is("mode", "online")) return;
    if (g_api->setting_set) g_api->setting_set("mode", "online");
    P.said = SAID_ONLINE_ON;
}

// "In use · 23 ms · Europe · v1.2.0 · 3/16 playing"
static void row_words(const SarUiBuilder *b, const ServerRow *r, int closest, char *out, size_t cap) {
    char parts[5][96], seated[16], capacity[16], queued[16];
    int n = 0;
    out[0] = 0;
    if (closest) {
        if (r->online == 1 && r->latency_ms >= 0) snprintf(parts[n++], sizeof parts[0], "%d ms", r->latency_ms);
        else if (r->online == 0) snprintf(parts[n++], sizeof parts[0], "%s", T(K("sfmp.srv.no_answer", "no answer")));
        else snprintf(parts[n++], sizeof parts[0], "...");
    }
    if (r->region[0]) snprintf(parts[n++], sizeof parts[0], "%s", r->region);
    if (r->version[0]) snprintf(parts[n++], sizeof parts[0], "v%s", r->version);
    if (r->capacity > 0) {
        sfmp_num(seated, sizeof seated, r->seated), sfmp_num(capacity, sizeof capacity, r->capacity);
        if (r->queued > 0)
            sfmp_trf(b, parts[n++], sizeof parts[0], K("sfmp.srv.queue", "{seated}/{capacity}, {queued} in queue"), "seated", seated,
                     "capacity", capacity, "queued", sfmp_num(queued, sizeof queued, r->queued), NULL);
        else
            sfmp_trf(b, parts[n++], sizeof parts[0], K("sfmp.srv.playing", "{seated}/{capacity} playing"), "seated", seated, "capacity",
                     capacity, NULL);
    }
    size_t used = 0;
    for (int i = 0; i < n && used + 1 < cap; i++) {
        int w = snprintf(out + used, cap - used, "%s%s", i ? " \xC2\xB7 " : "", parts[i]);   // " · "
        if (w < 0 || (size_t)w >= cap - used) break;
        used += (size_t)w;
    }
}

static int server_row(const SarUiBuilder *b, const ServerRow *r, int closest) {
    const char *const use[] = {T(K("sfmp.srv.use", "Use"))};
    const char *in_use = T(K("sfmp.srv.in_use", "In use"));
    char words[400];
    row_words(b, r, closest, words, sizeof words);
    const char *title = r->name[0] ? r->name : r->host;
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        char second[520];
        snprintf(second, sizeof second, "%s%s%s", r->host, words[0] ? " \xC2\xB7 " : "", words);
        SarUiListItem it = {.size = sizeof it, .id = r->id, .title = title, .subtitle = second,
                            .detail = r->in_use ? in_use : NULL,
                            .tone = r->in_use ? SAR_UI_TONE_OK : r->online == 0 ? SAR_UI_TONE_WARN : SAR_UI_TONE_DIM,
                            .actions = use, .n_actions = 1};
        return b->list_item2(b, &it);
    }
    char detail[440];
    snprintf(detail, sizeof detail, "%s%s%s", r->in_use ? in_use : "", r->in_use && words[0] ? " \xC2\xB7 " : "", words);
    return b->list_item(b, r->id, title, detail, NULL, SAR_UI_BADGE_NONE, use, 1);
}

// The provider's servers: the one in use, an address typed, the directory's list.
static void servers_content(const SarUiBuilder *b, const OnlineProvider *provider) {
    static const SfmpText kTyped[] = {
        {"", ""},
        {K("sfmp.srv.asking", "Asking the server...")},
        {K("sfmp.srv.typed_ok", "This is a StarFoxMP server.")},
        {K("sfmp.srv.typed_invalid", "That is not a server address.")},
        {K("sfmp.srv.typed_unreachable", "Nothing answered at that address.")},
        {K("sfmp.srv.typed_not_ours", "That address answered, but it is not a StarFoxMP server.")},
        {K("sfmp.srv.typed_too_old", "This StarFoxMP server is too old to play on.")},
    };
    static const SfmpText kNote[] = {
        {"", ""},
        {K("sfmp.srv.note_cached", "The list could not be read right now: the last good list is shown.")},
        {K("sfmp.srv.note_bad", "The directory's answer was not a server list.")},
        {K("sfmp.srv.note_large", "The directory's list is too large.")},
        {K("sfmp.srv.note_save", "The list could not be saved on this device.")},
    };
    char line[512], host[200], seated[16], seats[16], more[16];
    if (b->opened) {
        P.limit = SERVERS_PAGE_SIZE, P.said = SAID_NONE;
        P.typed[0] = 0;
        servers_check("");
        P.directory[0] = 0, P.directory_bad = P.directory_synced = 0;
        servers_refresh();      // the files, then the directory when there is one, then each server's delay
    } else {
        servers_poll();         // the delays again every few seconds while the list is on screen
    }
    servers_view(&V, P.limit);
    if (!P.directory_synced && V.loaded) snprintf(P.directory, sizeof P.directory, "%s", V.beholder), P.directory_synced = 1;

    account_server_host(V.selected, host, sizeof host);
    if (V.selected[0]) SAY(SAR_UI_TONE_NORMAL, K("sfmp.srv.playing_on", "Playing on: {server}"), "server", host[0] ? host : V.selected);
    else
        b->text(b, SAR_UI_TONE_NORMAL, g_cfg.mode == SFMP_ONLINE ? T(K("sfmp.srv.none", "No server chosen."))
                                                                 : T(K("sfmp.srv.none_offline", "No server chosen: you play offline.")));
    if (P.said) b->text(b, P.said == SAID_ONLINE_ON ? SAR_UI_TONE_INFO : SAR_UI_TONE_WARN, text_of(b, &kSaid[P.said]));
    if (V.selected[0] && b->button(b, "srv.disconnect", T(K("sfmp.srv.disconnect", "Disconnect")), SAR_UI_BUTTON_NORMAL))
        P.said = said_of(servers_disconnect());

    int closest = V.closest;
    if (b->row_toggle(b, "srv.closest", T(K("sfmp.srv.closest", "Show closest to me")),
                      T(K("sfmp.srv.closest_desc", "Measures the delay to each server to show the nearest first. Your location is never "
                                                   "used.")),
                      &closest))
        servers_set_closest(closest);

    // an address of a server that is not listed: asked who it is before it can be used
    if (b->row_text(b, "srv.address", T(K("sfmp.srv.address", "Server address")),
                    T(K("sfmp.srv.address_hint", "host:port or https://...")), P.typed, (int)sizeof P.typed, 0)) {
        P.said = servers_check(P.typed) ? SAID_NONE : SAID_WORKER;
        servers_view(&V, P.limit);
    }
    if (V.typed_state > SERVERS_TYPED_NONE && V.typed_state <= SERVERS_TYPED_TOO_OLD) {
        uint32_t tone = V.typed_state == SERVERS_TYPED_OK ? SAR_UI_TONE_OK
                        : V.typed_state == SERVERS_TYPED_CHECKING ? SAR_UI_TONE_DIM : SAR_UI_TONE_WARN;
        if (V.typed_state == SERVERS_TYPED_CHECKING) b->busy(b, text_of(b, &kTyped[V.typed_state]));
        else if (V.typed_state == SERVERS_TYPED_OK && V.typed_name[0])
            SAY(tone, K("sfmp.srv.typed_named", "{name}: This is a StarFoxMP server. {seated}/{seats} playing."), "name", V.typed_name,
                "seated", sfmp_num(seated, sizeof seated, V.typed_seated), "seats", sfmp_num(seats, sizeof seats, V.typed_seats));
        else b->text(b, tone, text_of(b, &kTyped[V.typed_state]));
        if (V.typed_state == SERVERS_TYPED_OK &&
            b->button(b, "srv.use_typed", T(K("sfmp.srv.use_this", "Use this server")), SAR_UI_BUTTON_PRIMARY)) {
            took(servers_use_address(V.typed));
            if (P.said == SAID_NONE || P.said == SAID_ONLINE_ON) {
                P.typed[0] = 0;
                servers_check("");
            }
        }
    }

    // the servers the provider's directory lists
    b->section(b, T(K("sfmp.srv.listed", "Listed servers")));
    if (V.note > SERVERS_NOTE_NONE && V.note <= SERVERS_NOTE_SAVE) {
        snprintf(line, sizeof line, "%s%s%s", text_of(b, &kNote[V.note]), V.note_detail[0] ? " " : "", V.note_detail);
        b->text(b, SAR_UI_TONE_WARN, line);
    }
    const char *looking = T(K("sfmp.srv.looking", "Looking for servers..."));
    if (V.busy) b->busy(b, looking);
    sfmp_trf(b, line, sizeof line,
             K("sfmp.srv.no_directory", "{provider} has no directory of its servers yet: type a server's address above, or a directory's "
                                        "below."),
             "provider", provider->name, NULL);
    const char *empty = V.state == SERVERS_OFF
                            ? (V.beholder[0] ? T(K("sfmp.srv.dir_off", "That directory cannot be asked. Type a server address instead.")) : line)
                        : V.state == SERVERS_LOADING ? looking
                        : T(K("sfmp.srv.empty", "No server is listed right now. Type an address instead."));
    b->list_begin(b, "srv.list", empty);
    for (int i = 0; i < V.nrows; i++) {
        const ServerRow *r = &V.rows[i];
        if (server_row(b, r, V.closest)) took(servers_use(r->id));
    }
    b->list_end(b);
    if (V.total > V.nrows) {
        SAY(SAR_UI_TONE_DIM, K("sfmp.srv.more", "{n} more servers"), "n", sfmp_num(more, sizeof more, V.total - V.nrows));
        if (b->button(b, "srv.more", T(K("sfmp.srv.show_more", "Show more")), SAR_UI_BUTTON_NORMAL)) P.limit += SERVERS_PAGE_SIZE;
    }
    if (V.beholder_ok &&
        b->row_action(b, "srv.refresh", T(K("sfmp.srv.refresh", "Refresh the list")), NULL,
                      T(K("sfmp.srv.refresh_desc", "Reads the directory's list again and measures the servers."))))
        P.said = servers_refresh() ? SAID_NONE : SAID_WORKER;

    // the directory: the provider's, or the player's own
    if (b->row_text(b, "srv.directory", T(K("sfmp.srv.directory", "Directory address")),
                    provider->directory && provider->directory[0] ? T(K("sfmp.srv.directory_hint", "empty: the provider's")) : "https://...",
                    P.directory, (int)sizeof P.directory, 0)) {
        P.directory_bad = servers_set_beholder(P.directory) == SERVERS_BAD_ADDRESS;
        if (!P.directory_bad) servers_refresh();
        servers_view(&V, P.limit);
    }
    if (P.directory_bad || (V.beholder[0] && !V.beholder_ok))
        b->text(b, SAR_UI_TONE_WARN,
                T(K("sfmp.srv.dir_bad", "That address cannot be used: https, or http on this PC or the local network.")));
    else
        SAY(SAR_UI_TONE_DIM, K("sfmp.srv.dir_about", "The small directory {provider} servers announce themselves to. Leave it as it is "
                                                     "unless you run your own."),
            "provider", provider->name);
}

// The provider first (the setting provider; the first of the list when unset), then what belongs to it.
void ui_servers_build(const SarUiBuilder *b, void *user) {
    (void)user;
    const char *names[PROVIDERS_MAX];
    int n = providers_count(), index = providers_current();
    if (n <= 0 || index < 0) {
        b->section(b, T(K("sfmp.nav.servers", "Servers")));
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.srv.no_provider", "This build knows no provider of servers.")));
        return;
    }
    for (int i = 0; i < n; i++) names[i] = providers_at(i)->name;
    const OnlineProvider *provider = providers_at(index);
    // a provider's own words: the catalogs' text of sfmp.provider.<id> (features.c), else as the provider gave them
    char about_key[64];
    snprintf(about_key, sizeof about_key, "sfmp.provider.%s", provider->id ? provider->id : "");
    b->section(b, T(K("sfmp.srv.choose_provider", "Choose your provider")));
    if (b->row_choice(b, "srv.provider", T(K("sfmp.srv.provider", "Provider")),
                      provider->about ? sfmp_tr(b, about_key, provider->about)
                                      : T(K("sfmp.srv.provider_desc", "Who runs the servers the game goes online on.")),
                      names, n, &index)) {
        int r = providers_choose(index);
        P.said = r == PROVIDERS_LOCKED ? SAID_LOCKED : SAID_NONE;
        if (r == PROVIDERS_OK) {
            servers_refresh();   // the other provider's directory
            provider = providers_chosen();
        }
    }
    b->section(b, T(K("sfmp.nav.servers", "Servers")));
    servers_content(b, provider);
}

// ---- Profile --------------------------------------------------------------------------------------------------------
// How an action of the account's ended, as the page says it. {name}, {server}, {n} and {detail} are filled in.
static const SfmpText *result_text(int result, int op) {
    static const SfmpText none = {"", ""};
    switch (result) {
    case ACCOUNT_REGISTERED: {
        static const SfmpText t = {K("sfmp.profile.r_registered", "{name} is registered on {server}: a new gamertag was created.")};
        return &t;
    }
    case ACCOUNT_SIGNED_IN: {
        static const SfmpText t = {K("sfmp.profile.r_signed_in", "Signed in as {name}.")};
        return &t;
    }
    case ACCOUNT_RESTORED: {
        static const SfmpText t = {K("sfmp.profile.r_restored", "{name} had expired on the server: it is registered again with your PIN.")};
        return &t;
    }
    case ACCOUNT_PIN_KEPT: {
        static const SfmpText t = {K("sfmp.profile.r_pin_kept", "The server could not be asked right now. The PIN is kept and tried the next time you go online.")};
        return &t;
    }
    case ACCOUNT_DELETED: {
        static const SfmpText t = {K("sfmp.profile.r_deleted", "Profile deleted. Pick a gamertag to create a new one.")};
        return &t;
    }
    case ACCOUNT_SIGNED_OUT: {
        static const SfmpText t = {K("sfmp.profile.r_signed_out", "Signed out on this device. The profile is still on the server.")};
        return &t;
    }
    case ACCOUNT_CONSENT_STORED: {
        static const SfmpText t = {K("sfmp.profile.r_consent_stored", "Your consent is stored on the server.")};
        return &t;
    }
    case ACCOUNT_CONSENT_HERE: {
        static const SfmpText t = {K("sfmp.profile.r_consent_here", "Your consent is kept on this device.")};
        return &t;
    }
    case ACCOUNT_CONSENT_WITHDRAWN: {
        static const SfmpText t = {K("sfmp.profile.r_consent_withdrawn", "Your consent is withdrawn.")};
        return &t;
    }
    case ACCOUNT_E_NAME_INVALID: {
        static const SfmpText t = {K("sfmp.profile.e_name_invalid", "3-16 letters, digits, - or _ (no spaces)")};
        return &t;
    }
    case ACCOUNT_E_PIN_INVALID: {
        static const SfmpText t = {K("sfmp.profile.e_pin_invalid", "A PIN has 6 digits.")};
        return &t;
    }
    case ACCOUNT_E_NO_SERVER: {
        static const SfmpText t = {K("sfmp.profile.e_no_server", "Choose a server first (StarFoxMP > Servers).")};
        return &t;
    }
    case ACCOUNT_E_NO_ACCOUNT: {
        static const SfmpText t = {K("sfmp.profile.e_no_account", "Register your gamertag, or enter its 6-digit PIN.")};
        return &t;
    }
    case ACCOUNT_E_IN_GAME: {
        static const SfmpText t = {K("sfmp.profile.e_in_game", "Start the game again to change your profile.")};
        return &t;
    }
    case ACCOUNT_E_BUSY: {
        static const SfmpText t = {K("sfmp.profile.e_busy", "Wait for the server's answer.")};
        return &t;
    }
    case ACCOUNT_E_NAME_TAKEN: {
        static const SfmpText t = {K("sfmp.profile.e_name_taken", "That gamertag is registered. If it's yours, enter its PIN.")};
        return &t;
    }
    case ACCOUNT_E_NAME_RESERVED: {
        static const SfmpText t = {K("sfmp.profile.e_name_reserved", "That gamertag is set aside on this server. If it is yours, enter its PIN.")};
        return &t;
    }
    case ACCOUNT_E_EXPIRED_TAKEN: {
        static const SfmpText t = {K("sfmp.profile.e_expired_taken", "{name} expired on the server and someone else registered it: pick another gamertag.")};
        return &t;
    }
    case ACCOUNT_E_PIN_WRONG: {
        static const SfmpText t = {K("sfmp.profile.e_pin_wrong", "Wrong PIN for this gamertag.")};
        return &t;
    }
    case ACCOUNT_E_NOT_REGISTERED: {
        static const SfmpText t = {K("sfmp.profile.e_not_registered", "Register this gamertag first.")};
        return &t;
    }
    case ACCOUNT_E_BANNED: {
        static const SfmpText t = {K("sfmp.profile.e_banned", "This server does not let this gamertag or this connection in (banned).")};
        return &t;
    }
    case ACCOUNT_E_RATE_LIMITED: {
        static const SfmpText t = {K("sfmp.profile.e_rate_limited", "Too many tries. Wait {n} min, then try again.")};
        return &t;
    }
    case ACCOUNT_E_NAME_IN_USE: {
        static const SfmpText t = {K("sfmp.profile.e_name_in_use", "This gamertag is online from somewhere else right now.")};
        return &t;
    }
    case ACCOUNT_E_PRIVACY_REQUIRED: {
        static const SfmpText t = {K("sfmp.profile.e_privacy_required", "This server asks you to accept its privacy policy first (below).")};
        return &t;
    }
    case ACCOUNT_E_PRIVACY_VERSION: {
        static const SfmpText t = {K("sfmp.profile.e_privacy_version", "The privacy policy changed: accept it again.")};
        return &t;
    }
    case ACCOUNT_E_SIGNED_OUT: {
        static const SfmpText t = {K("sfmp.profile.e_signed_out", "The sign-in lapsed: try again.")};
        return &t;
    }
    case ACCOUNT_E_UNREACHABLE: {
        static const SfmpText t = {K("sfmp.profile.e_unreachable", "The server did not answer: try again.")};
        return &t;
    }
    case ACCOUNT_E_BAD_ANSWER: {
        static const SfmpText t = {K("sfmp.profile.e_bad_answer", "The answer was not a StarFoxMP server's: check the server (StarFoxMP > Servers).")};
        return &t;
    }
    case ACCOUNT_E_SERVER: {
        static const SfmpText t = {K("sfmp.profile.e_server", "The server is in trouble right now: try again later.")};
        return &t;
    }
    case ACCOUNT_E_REFUSED: {
        static const SfmpText t = {K("sfmp.profile.e_refused", "The server refused: {detail}")};
        return &t;
    }
    case ACCOUNT_E_NOT_SAVED: {
        static const SfmpText pin = {K("sfmp.profile.e_not_saved_pin", "{name} is registered, but the settings could not be written: write "
                                                                       "this PIN down now.")};
        static const SfmpText nothing = {K("sfmp.profile.e_not_saved", "The settings could not be written: nothing was saved.")};
        return op == ACCOUNT_OP_REGISTER ? &pin : &nothing;
    }
    case ACCOUNT_E_CONSENT_NOT_STORED: {
        static const SfmpText t = {K("sfmp.profile.e_consent_not_stored", "The server could not store your answer: try again.")};
        return &t;
    }
    default: return &none;   // ACCOUNT_NONE, ACCOUNT_SERVER_SET: the page says nothing
    }
}

// The text of a result with its values: {name}, {server}, {n} minutes and {detail}, the server's own words on one line.
static void fill(const SarUiBuilder *b, char *out, size_t cap, const SfmpText *t, const char *name, const char *server, int n,
                 const char *detail) {
    char num[16], words[200];
    size_t k = 0;
    for (; *detail && k + 1 < sizeof words; detail++) words[k++] = (unsigned char)*detail >= 0x20 ? *detail : ' ';
    words[k] = 0;
    sfmp_trf(b, out, cap, t->key, t->en, "name", name, "server", server, "n", sfmp_num(num, sizeof num, n), "detail", words, NULL);
}

static uint32_t result_tone(int result) {
    if (account_failed(result))
        return result == ACCOUNT_E_NAME_TAKEN || result == ACCOUNT_E_NAME_RESERVED ? SAR_UI_TONE_WARN : SAR_UI_TONE_ERROR;
    if (result == ACCOUNT_PIN_KEPT) return SAR_UI_TONE_WARN;
    if (result == ACCOUNT_DELETED || result == ACCOUNT_SIGNED_OUT) return SAR_UI_TONE_INFO;
    return SAR_UI_TONE_OK;
}

// The form: the UI thread's.
enum { CONFIRM_NONE, CONFIRM_DELETE, CONFIRM_SIGN_OUT };
enum { LOCAL_NONE, LOCAL_NAME_RULE, LOCAL_PIN_RULE, LOCAL_BUSY };
static const SfmpText kLocal[] = {
    {"", ""},
    {K("sfmp.profile.e_name_invalid", "3-16 letters, digits, - or _ (no spaces)")},
    {K("sfmp.profile.e_pin_invalid", "A PIN has 6 digits.")},
    {K("sfmp.profile.e_busy", "Wait for the server's answer.")},
};

static struct {
    char name[SEATAPI_NAME_MAX + 1];    // the gamertag being typed
    char pin[SEATAPI_PIN_LEN + 1];      // the PIN being typed
    int have_pin;                       // "I already have a PIN for this gamertag"
    int editing;                        // "Use Another Gamertag": the entry form over an account that still exists
    int confirm;                        // CONFIRM_*
    int local;                          // LOCAL_*: a message of the form's own
    uint32_t seen;                      // acct.seq whose effects the form has taken
    uint32_t quiet;                     // acct.seq whose message is no longer shown (+1; 0: none)
} F;

static void form_clear(void) {
    memset(F.name, 0, sizeof F.name);
    memset(F.pin, 0, sizeof F.pin);
    F.have_pin = F.editing = F.confirm = F.local = 0;
}

static int same_name(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}

// An action was asked for: its message replaces whatever the page said; 0 queued means another one runs.
static void sent(int queued) { F.local = queued ? LOCAL_NONE : LOCAL_BUSY; }

// Whether this run of the game plays with the profile on screen (seat.c).
static void run_line(const SarUiBuilder *b, const char *name, const char *server) {
    char base[256], seated[SEATAPI_NAME_MAX + 1], line[200];
    if (g_cfg.mode != SFMP_ONLINE) {
        b->text(b, SAR_UI_TONE_DIM,
                T(K("sfmp.profile.play_off", "Online play is off: choose a server (StarFoxMP > Servers), then start the game again.")));
        return;
    }
    int state = seat_status(base, sizeof base, seated, sizeof seated);
    int mine = state != SEAT_NONE && same_name(seated, name) && servers_same(base, server);
    if (!mine) {
        b->text(b, SAR_UI_TONE_DIM, text_of(b, &kNextStart));
    } else if (state == SEAT_SEATED) {
        b->text(b, SAR_UI_TONE_OK, T(K("sfmp.profile.signed_in_with", "This game is signed in with it.")));
    } else if (state == SEAT_WAITING) {
        sfmp_trf(b, line, sizeof line, K("sfmp.profile.signing_in", "Signing in as {name}..."), "name", seated, NULL);
        b->busy(b, line);
    } else {
        b->text(b, SAR_UI_TONE_ERROR,
                T(K("sfmp.profile.not_let_in", "The server did not let this game in with it. Check the sign-in below.")));
    }
}

void ui_profile_build(const SarUiBuilder *b, void *user) {
    (void)user;
    const SarUiTextRule name_rule = {.size = sizeof name_rule, .flags = SAR_INPUT_NAME, .min_chars = 3, .max_chars = SEATAPI_NAME_MAX,
                                     .rule = T(K("sfmp.tag.rule_keys", "3 to 16 letters, digits, _ and -"))};
    const SarUiTextRule pin_rule = {.size = sizeof pin_rule, .flags = SAR_INPUT_PASSWORD | SAR_INPUT_DIGITS,
                                    .min_chars = SEATAPI_PIN_LEN, .max_chars = SEATAPI_PIN_LEN,
                                    .rule = T(K("sfmp.pin.rule_keys", "6 digits"))};
    OnlineSnapshot s;
    online_core_snapshot(&s);
    const OnlineAccount *a = &s.acct;

    // the page shown anew: an empty form, and what the last action said is old news
    if (b->opened) {
        form_clear();
        F.seen = a->seq, F.quiet = a->seq + 1;
    }
    if (a->seq != F.seen) {   // an action ended since the last build (or the core started again: nothing is hushed)
        if (a->seq < F.seen) F.quiet = 0;
        F.seen = a->seq;
        F.confirm = 0, F.local = 0;
        if (!account_failed(a->result)) form_clear();
    }

    char host[200], text[400];
    account_server_host(s.server, host, sizeof host);
    int has_account = seatapi_name_ok(s.name) && s.has_pin;
    int busy = a->busy != 0;
    int said = a->seq && F.quiet != a->seq + 1 && result_text(a->result, a->op)->key[0];
    int minutes = a->retry_after > 0 ? (a->retry_after + 59) / 60 : 1;

    b->section(b, T(K("sfmp.nav.profile", "Profile")));
    if (!s.running) {
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.profile.no_worker", "The mod's worker does not run: the profile cannot be read.")));
        return;
    }
    if (!s.account_read) {
        b->busy(b, T(K("sfmp.profile.reading", "Reading your profile...")));
        return;
    }
    const OnlineProvider *provider = providers_chosen();
    if (provider && providers_count() > 1) SAY(SAR_UI_TONE_DIM, K("sfmp.profile.provider", "Provider: {name}"), "name", provider->name);
    const char *asking = T(K("sfmp.srv.asking", "Asking the server..."));

    if (has_account && !F.editing) {
        if (a->checked) sfmp_trf(b, text, sizeof text, K("sfmp.profile.registered_on", "Registered on {server}"), "server", host, NULL);
        else
            sfmp_trf(b, text, sizeof text, K("sfmp.profile.unchecked", "On {server}. The PIN has not been checked with the server yet."),
                     "server", host, NULL);
        SarUiIcon who = {SAR_UI_ICON_AVATAR, 0, s.name};   // a disc with the gamertag's first letter
        b->card(b, "profile.card", s.name, text, &who, a->checked ? SAR_UI_TONE_OK : SAR_UI_TONE_NORMAL);
        // one line about the profile, one about this run of the game
        if (F.local) b->text(b, SAR_UI_TONE_ERROR, text_of(b, &kLocal[F.local]));
        else if (said) {
            fill(b, text, sizeof text, result_text(a->result, a->op), a->about, host, minutes, a->detail[0] ? a->detail : "-");
            b->text(b, result_tone(a->result), text);
        } else b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.pin_key", "Its PIN is the key to this gamertag on another device.")));
        if (busy) b->busy(b, asking);
        else run_line(b, s.name, s.server);

        // the PIN, once: right after the registration, until the player has it
        char pin[SEATAPI_PIN_LEN + 1];
        if (a->pin_new && account_pin(pin)) {
            SAY(SAR_UI_TONE_OK, K("sfmp.profile.your_pin", "Your PIN: {pin}"), "pin", pin);
            b->text(b, SAR_UI_TONE_WARN,
                    T(K("sfmp.profile.pin_write", "Write it down. It is the only key to this gamertag on another device, and the server "
                                                  "keeps only a hash of it. It is not shown again.")));
            if (b->button(b, "profile.pin_ok", T(K("sfmp.profile.pin_ok", "I Wrote It Down")), SAR_UI_BUTTON_PRIMARY)) account_pin_seen();
        }
        memset(pin, 0, sizeof pin);

        disabled(b, busy);
        if (b->row_action(b, "profile.check", T(K("sfmp.profile.check", "Check Sign-In")),
                          a->checked ? T(K("sfmp.profile.check_ok", "The server took this PIN"))
                                     : T(K("sfmp.profile.check_not", "Not checked yet")),
                          T(K("sfmp.profile.check_desc", "Asks the server whether this gamertag and its PIN still hold. A profile the "
                                                         "server removed after a month unused is registered again with your PIN."))))
            sent(account_check());
        int consent = s.consent;
        if (b->row_toggle(b, "profile.consent", T(K("sfmp.profile.consent", "Accept the server's privacy policy")),
                          T(K("sfmp.profile.consent_desc", "Friends need it: the server keeps your gamertag and your friends list.")),
                          &consent))
            sent(account_set_consent(consent, NULL));

        if (F.confirm == CONFIRM_DELETE || F.confirm == CONFIRM_SIGN_OUT) {
            int del = F.confirm == CONFIRM_DELETE;
            if (del)
                sfmp_trf(b, text, sizeof text,
                         K("sfmp.profile.delete_text", "\"{name}\" and its PIN will be removed from {server}. Anyone can then register "
                                                       "this gamertag there."),
                         "name", s.name, "server", host, NULL);
            else
                sfmp_trf(b, text, sizeof text,
                         K("sfmp.profile.sign_out_text", "\"{name}\" and its PIN will be forgotten on this device. The profile stays on "
                                                         "{server}: only its PIN brings it back, so write the PIN down first."),
                         "name", s.name, "server", host, NULL);
            int r = confirm(b, del ? "profile.delete_yes" : "profile.sign_out_yes",
                            del ? T(K("sfmp.profile.delete_title", "Delete your profile from the server?"))
                                : T(K("sfmp.profile.sign_out_title", "Sign out on this device?")),
                            text, del ? T(K("sfmp.profile.delete_yes", "Delete")) : T(K("sfmp.profile.sign_out_yes", "Sign Out")));
            if (r == 1) sent(del ? account_delete() : account_sign_out());
            if (r) F.confirm = CONFIRM_NONE;
        } else {
            if (b->row_action(b, "profile.change", T(K("sfmp.profile.change", "Use Another Gamertag")), NULL,
                              T(K("sfmp.profile.change_desc", "A PIN belongs to one gamertag. Registering another gamertag replaces "
                                                              "this one on this device.")))) {
                form_clear();
                F.editing = 1;
                F.quiet = a->seq + 1;   // the entry form starts with its own words
            }
            if (b->button(b, "profile.sign_out", T(K("sfmp.profile.sign_out", "Sign Out on This Device")), SAR_UI_BUTTON_NORMAL))
                F.confirm = CONFIRM_SIGN_OUT;
            b->section(b, T(K("sfmp.profile.delete_yes", "Delete")));
            b->text(b, SAR_UI_TONE_DIM,
                    T(K("sfmp.profile.delete_about", "Removes the gamertag and its PIN from this server. Anyone can then register it.")));
            if (b->button(b, "profile.delete", T(K("sfmp.profile.delete", "Delete My Profile on This Server")), SAR_UI_BUTTON_DANGER))
                F.confirm = CONFIRM_DELETE;
        }
        disabled(b, 0);
        return;
    }

    // ---- no account yet, or another gamertag over the one there is
    // the server said the typed name is someone's (or its PIN was not that one): if it is the player's, its PIN goes here
    int taken = said && (a->result == ACCOUNT_E_NAME_TAKEN || a->result == ACCOUNT_E_NAME_RESERVED ||
                         a->result == ACCOUNT_E_PIN_WRONG || a->result == ACCOUNT_E_PIN_INVALID) &&
                F.name[0] && same_name(a->about, F.name);
    if (F.local) b->text(b, SAR_UI_TONE_ERROR, text_of(b, &kLocal[F.local]));
    else if (said) {
        fill(b, text, sizeof text, result_text(a->result, a->op), a->about, host, minutes, a->detail[0] ? a->detail : "-");
        b->text(b, result_tone(a->result), text);
    } else if (!s.server[0]) b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.profile.e_no_server", "Choose a server first (StarFoxMP > Servers).")));
    else b->text(b, SAR_UI_TONE_NORMAL, T(K("sfmp.profile.intro", "Register a gamertag to play. You'll get a 6-digit PIN.")));
    if (s.server[0]) SAY(SAR_UI_TONE_DIM, K("sfmp.profile.will_register", "It will be registered on {server}."), "server", host);
    if (busy) b->busy(b, asking);

    disabled(b, busy);
    char typed[SEATAPI_NAME_MAX + 1];
    snprintf(typed, sizeof typed, "%s", F.name);
    if (row_text(b, "profile.name", "Gamertag", T(K("sfmp.tag.hint", "3 to 16 letters, digits, _ or -")), typed, (int)sizeof typed,
                 &name_rule)) {
        size_t k = 0;   // no spaces; the cap keeps it at 16
        for (size_t i = 0; typed[i] && k < SEATAPI_NAME_MAX; i++)
            if (typed[i] != ' ' && typed[i] != '\t') F.name[k++] = typed[i];
        F.name[k] = 0;
        memset(F.pin, 0, sizeof F.pin);   // a PIN belongs to one name
        F.quiet = a->seq + 1;             // what was said was about the name before
        F.local = F.name[0] && !seatapi_name_ok(F.name) ? LOCAL_NAME_RULE : LOCAL_NONE;
        taken = 0;
    }
    if (taken || F.have_pin) {
        char digits[SEATAPI_PIN_LEN + 1];
        snprintf(digits, sizeof digits, "%s", F.pin);
        if (row_text(b, "profile.pin_entry", "PIN", T(K("sfmp.pin.hint", "PIN (6 digits)")), digits, (int)sizeof digits, &pin_rule)) {
            size_t k = 0;
            for (size_t i = 0; digits[i] && k < SEATAPI_PIN_LEN; i++)
                if (digits[i] >= '0' && digits[i] <= '9') F.pin[k++] = digits[i];
            F.pin[k] = 0;
            if (F.local == LOCAL_PIN_RULE) F.local = LOCAL_NONE;
        }
        memset(digits, 0, sizeof digits);
        if (b->button(b, "profile.use", T(K("sfmp.profile.use", "Use")), SAR_UI_BUTTON_PRIMARY)) {
            if (!seatapi_name_ok(F.name)) F.local = LOCAL_NAME_RULE;
            else if (!seatapi_pin_ok(F.pin)) F.local = LOCAL_PIN_RULE;
            else {
                sent(account_use_pin(F.name, F.pin));
                memset(F.pin, 0, sizeof F.pin);
            }
        }
    } else if (b->button(b, "profile.register", T(K("sfmp.profile.register", "Register")), SAR_UI_BUTTON_PRIMARY)) {
        if (!seatapi_name_ok(F.name)) F.local = LOCAL_NAME_RULE;
        else sent(account_register(F.name));
    }
    if (taken) b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.not_yours", "Not yours? Type another name above.")));
    else if (b->row_action(b, "profile.have_pin",
                           F.have_pin ? T(K("sfmp.profile.no_pin", "I have no PIN yet"))
                                      : T(K("sfmp.profile.have_pin", "I already have a PIN for this gamertag")),
                           NULL,
                           T(K("sfmp.profile.have_pin_desc", "A gamertag you registered before, here or on another device, comes back "
                                                             "with its PIN.")))) {
        F.have_pin = !F.have_pin;
        memset(F.pin, 0, sizeof F.pin);
    }
    if (has_account) {   // F.editing: the account is still there
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.nothing_changes", "Nothing changes until you press Register or Use.")));
        if (b->button(b, "profile.keep", T(K("sfmp.profile.keep", "Keep My Gamertag")), SAR_UI_BUTTON_NORMAL)) form_clear();
    }
    disabled(b, 0);
}

void ui_online_reset(void) {
    memset(&P, 0, sizeof P);
    P.limit = SERVERS_PAGE_SIZE;
    memset(&F, 0, sizeof F);
}
