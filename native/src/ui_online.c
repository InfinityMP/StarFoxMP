// The ONLINE tab's own pages: how the player gets connected and what they manage afterwards, in the model of MKWMP's
// online setup (its ui/page_welcome.c, page_servers.c, page_profile.c and page_privacy.c).
//
//   Get connected   the setup, one step on screen at a time: the provider (who runs the servers: one today, a list),
//                   the server (the provider's directory, or an address typed and checked on a page of its own), the
//                   gamertag (registered: its PIN is shown once, there and then; or brought back with its PIN), the
//                   server's privacy policy. Back goes to the step before; a step that is settled is passed.
//   Connection      once set up: whether this game is signed in, the server (its name, address, delay, players,
//                   version, whether this SpaceAnimalsMP may play there), the consent, online play, Switch server and
//                   Disconnect
//   Servers         the server browser again, to change server
//   Profile         the gamertag on the server in use: its PIN on demand, the sign-in's check, another gamertag, sign
//                   out, delete
// Pages opened over the tab (SarUiApi.open; Back returns): "Server address" (an address typed, asked who it is),
// "Advanced" (the directory's address, nearest first), "Privacy policy" and the browser from Connection.
//
// A build only copies state (servers_view, the online core's snapshot, policy_view) and formats text; what the player
// asks for is queued in the mod core (online/servers.c, account.c, providers.c, policy.c), whose worker does the rest
// and has the page built again. The PIN is on screen in two places only, by the player's doing: right after a
// registration until they say they have it, and under Profile while they ask to see it. It is in no log.
#include "ui_online.h"

#include "sfmp.h"
#include "ui_text.h"

#include "online/account.h"
#include "online/core.h"
#include "online/policy.h"
#include "online/providers.h"
#include "online/servers.h"
#include "online/update.h"
#include "plat.h"
#include "seatapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_ADDRESS "sfmp.address"
#define PAGE_ADVANCED "sfmp.advanced"
#define PAGE_PRIVACY "sfmp.privacy"
#define PAGE_BROWSER "sfmp.servers"
#define DOC_PRIVACY "sfmp.privacy"
#define DOT " \xC2\xB7 "   // " · "

enum { IN_ENTRY, IN_SETUP, IN_PAGE };   // where a part is built: a sidebar entry, the setup, a page over the tab

static const char *text_of(const SarUiBuilder *b, const SfmpText *t) { return sfmp_tr(b, t->key, t->en); }
static void disabled(const SarUiBuilder *b, int on) {
    if (b->disabled) b->disabled(b, on);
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
// A line of a list that says one thing: what it is at the left, its value at the right.
static void fact(const SarUiBuilder *b, const char *id, const char *label, const char *value, uint32_t tone) {
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        SarUiListItem it = {.size = sizeof it, .id = id, .title = label, .detail = value, .tone = tone};
        b->list_item2(b, &it);
    } else {
        b->list_item(b, id, label, value, NULL, SAR_UI_BADGE_NONE, NULL, 0);
    }
}

// The game takes its account when it signs in: until then a change is this run's (seat.c seat_apply).
static const SfmpText kNextStart = {K("sfmp.profile.next_start", "The game signed in already: this takes effect the next time it starts.")};

static int has_account(const OnlineSnapshot *s) { return seatapi_name_ok(s->name) && s->has_pin; }

// Where the account lives, as the account's texts name it: the server's Identity Provider when it names one (its own
// name, "Infinity"; its address until the name is read), else the server.
static void accounts_host(const OnlineSnapshot *s, char *out, size_t cap) {
    if (seatapi_is_identity(s->accounts) && s->identity_name[0]) {
        snprintf(out, cap, "%s", s->identity_name);
    } else if (seatapi_is_identity(s->accounts)) {
        char base[300];
        seatapi_untag(s->accounts, base, sizeof base);
        account_server_host(base, out, cap);
    } else {
        account_server_host(s->server, out, cap);
    }
}

// ---- where the setup stands -----------------------------------------------------------------------------------------
// The first step that is not settled. A gamertag just registered stays on its step until the player has its PIN.
int ui_online_step(void) {
    OnlineSnapshot s;
    online_core_snapshot(&s);
    if (!s.running || !s.account_read) return UI_STEP_UNKNOWN;
    if (!s.server[0]) return providers_picked() ? UI_STEP_SERVER : UI_STEP_PROVIDER;
    if (!has_account(&s) || s.acct.pin_new) return UI_STEP_ACCOUNT;
    return s.consent ? UI_STEP_DONE : UI_STEP_PRIVACY;
}

static struct {
    int at;                    // the step the player went back to; -1: the first one not settled
    int auto_tried;            // the only listed server was taken for the player once since the setup opened
    int auto_provider;         // the same for the only provider
    int finishing;             // the policy was accepted in the setup: its window closes once the server has the consent
} W = {.at = -1};

// ---- servers ----------------------------------------------------------------------------------------------------------
enum { SAID_NONE, SAID_LOCKED, SAID_NO_SUCH, SAID_BAD, SAID_WORKER };
static const SfmpText kSaid[] = {
    {"", ""},
    {K("sfmp.srv.said_locked", "Online play started with this setup: start the game again to change it.")},
    {K("sfmp.srv.said_gone", "That server is not in the list any more.")},
    {K("sfmp.srv.said_bad", "That address cannot be used.")},
    {K("sfmp.srv.said_worker", "The mod's worker does not run: nothing can be asked now.")},
};

static struct {
    int limit;                 // rows shown now
    int said;                  // SAID_*
    char typed[256];           // the address field
    char directory[256];       // the directory field
    int directory_bad, directory_synced;   // synced: the field holds the setting (read on the worker, so not at once)
    uint64_t probed;           // plat_ms of the last question to the server in use
} P = {.limit = SERVERS_PAGE_SIZE};

static ServersView V;          // the copy a build works on: some tens of kilobytes, not on the UI thread's stack

static int said_of(int result) {
    return result == SERVERS_LOCKED ? SAID_LOCKED : result == SERVERS_NO_SUCH ? SAID_NO_SUCH
           : result == SERVERS_BAD_ADDRESS ? SAID_BAD : SAID_NONE;
}

// The player took a server: that is choosing to play online, at once (no server: offline). 1: taken.
static int took(int result) {
    P.said = said_of(result);
    if (result != SERVERS_OK) return 0;
    W.at = -1;
    return 1;
}

static void said_show(const SarUiBuilder *b) {
    if (P.said) b->text(b, SAR_UI_TONE_WARN, text_of(b, &kSaid[P.said]));
}

static size_t join(char *out, size_t cap, size_t used, const char *part) {
    if (!part[0] || used + 1 >= cap) return used;
    int w = snprintf(out + used, cap - used, "%s%s", used ? DOT : "", part);
    return w < 0 || (size_t)w >= cap - used ? used : used + (size_t)w;
}

// "23 ms": the delay to a server, "no answer", or "..." while it is measured (online: 1, 0, -1).
static void ping_words(const SarUiBuilder *b, int online, int latency_ms, char *out, size_t cap) {
    char ms[16];
    if (online == 1 && latency_ms >= 0)
        sfmp_trf(b, out, cap, K("sfmp.srv.ms", "{n} ms"), "n", sfmp_num(ms, sizeof ms, latency_ms), NULL);
    else snprintf(out, cap, "%s", online == 0 ? T(K("sfmp.srv.no_answer", "no answer")) : "...");
}

// "3/16 playing" (seats taken of the seats there are), with the queue when there is one.
static void seats_words(const SarUiBuilder *b, int seated, int capacity, int queued, char *out, size_t cap) {
    char a[16], c[16], q[16];
    out[0] = 0;
    if (capacity <= 0) return;
    sfmp_num(a, sizeof a, seated), sfmp_num(c, sizeof c, capacity);
    if (queued > 0)
        sfmp_trf(b, out, cap, K("sfmp.srv.queue", "{seated}/{capacity}, {queued} in queue"), "seated", a, "capacity", c, "queued",
                 sfmp_num(q, sizeof q, queued), NULL);
    else sfmp_trf(b, out, cap, K("sfmp.srv.playing", "{seated}/{capacity} playing"), "seated", a, "capacity", c, NULL);
}

// "23 ms · 3/16 playing · Europe · v1.2.0 · play.example:7000"
static void row_words(const SarUiBuilder *b, const ServerRow *r, int closest, char *out, size_t cap) {
    char part[120];
    size_t used = 0;
    out[0] = 0;
    if (closest) {
        ping_words(b, r->online, r->latency_ms, part, sizeof part);
        used = join(out, cap, used, part);
    }
    seats_words(b, r->seated, r->capacity, r->queued, part, sizeof part);
    used = join(out, cap, used, part);
    used = join(out, cap, used, r->region);
    if (r->version[0]) {
        snprintf(part, sizeof part, "v%s", r->version);
        used = join(out, cap, used, part);
    }
    if (r->name[0]) join(out, cap, used, r->host);
}

static int server_row(const SarUiBuilder *b, const ServerRow *r, int closest) {
    const char *const use[] = {T(K("sfmp.srv.use", "Use"))};
    const char *in_use = T(K("sfmp.srv.in_use", "In use"));
    char words[520];
    row_words(b, r, closest, words, sizeof words);
    const char *title = r->name[0] ? r->name : r->host;
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        SarUiListItem it = {.size = sizeof it, .id = r->id, .title = title, .subtitle = words,
                            .detail = r->in_use ? in_use : NULL,
                            .tone = r->in_use ? SAR_UI_TONE_OK : r->online == 0 ? SAR_UI_TONE_WARN : SAR_UI_TONE_DIM,
                            .actions = use, .n_actions = r->in_use ? 0 : 1};
        return b->list_item2(b, &it);
    }
    char detail[600];
    snprintf(detail, sizeof detail, "%s%s%s", r->in_use ? in_use : "", r->in_use && words[0] ? DOT : "", words);
    return b->list_item(b, r->id, title, detail, NULL, SAR_UI_BADGE_NONE, use, 1);
}

// The server browser: the servers the provider's directory lists, nearest first, and the ways to another one. 1 when
// the player took a server.
static int browser(const SarUiBuilder *b, int where) {
    static const SfmpText kNote[] = {
        {"", ""},
        {K("sfmp.srv.note_cached", "The list could not be read right now: the last good list is shown.")},
        {K("sfmp.srv.note_bad", "The directory's answer was not a server list.")},
        {K("sfmp.srv.note_large", "The directory's list is too large.")},
        {K("sfmp.srv.note_save", "The list could not be saved on this device.")},
    };
    char line[512], more[16];
    int taken = 0;
    const OnlineProvider *provider = providers_chosen();
    if (b->opened) {
        P.limit = SERVERS_PAGE_SIZE, P.said = SAID_NONE;
        servers_refresh();      // the files, then the directory when there is one, then each server's delay
    } else {
        servers_poll();         // the delays again every few seconds while the list is on screen
    }
    servers_view(&V, P.limit);
    said_show(b);
    if (V.note > SERVERS_NOTE_NONE && V.note <= SERVERS_NOTE_SAVE) {
        snprintf(line, sizeof line, "%s%s%s", text_of(b, &kNote[V.note]), V.note_detail[0] ? " " : "", V.note_detail);
        b->text(b, SAR_UI_TONE_WARN, line);
    }
    const char *looking = T(K("sfmp.srv.looking", "Looking for servers..."));
    if (V.busy) b->busy(b, looking);
    sfmp_trf(b, line, sizeof line,
             K("sfmp.srv.no_directory", "{provider} lists no servers yet. Type a server's address below."), "provider",
             provider ? provider->name : "", NULL);
    const char *empty = V.state == SERVERS_OFF
                            ? (V.beholder[0] ? T(K("sfmp.srv.dir_off", "That directory cannot be asked. Type a server address instead.")) : line)
                        : V.state == SERVERS_LOADING ? looking
                        : T(K("sfmp.srv.empty", "No server is listed right now. Type an address instead."));
    b->list_begin(b, "srv.list", empty);
    for (int i = 0; i < V.nrows; i++) {
        const ServerRow *r = &V.rows[i];
        if (server_row(b, r, V.closest) && !r->in_use) taken |= took(servers_use(r->id));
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
    if (b->row_action(b, "srv.type", T(K("sfmp.srv.type", "Type an address")), NULL,
                      T(K("sfmp.srv.type_desc", "A server that is not listed: its address is checked before you use it."))))
        ui_open(PAGE_ADDRESS);
    if (b->row_action(b, "srv.advanced", T(K("sfmp.srv.advanced", "Advanced")), NULL,
                      T(K("sfmp.srv.advanced_desc", "The directory the list comes from, and how it is ordered."))))
        ui_open(PAGE_ADVANCED);
    if (taken && where == IN_PAGE) ui_open(NULL);
    return taken;
}

// "Server address": an address of a server that is not listed, asked who it is before it can be used.
static void address_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    static const SfmpText kTyped[] = {
        {"", ""},
        {K("sfmp.srv.asking", "Asking the server...")},
        {K("sfmp.srv.typed_ok", "This is a SpaceAnimalsMP server.")},
        {K("sfmp.srv.typed_invalid", "That is not a server address.")},
        {K("sfmp.srv.typed_unreachable", "Nothing answered at that address.")},
        {K("sfmp.srv.typed_not_ours", "That address answered, but it is not a SpaceAnimalsMP server.")},
        {K("sfmp.srv.typed_too_old", "This SpaceAnimalsMP server is too old to play on.")},
    };
    char words[120];
    if (b->opened) {
        P.said = SAID_NONE;
        P.typed[0] = 0;
        servers_check("");
    }
    b->text(b, SAR_UI_TONE_NORMAL,
            T(K("sfmp.srv.address_about", "Type the address of a SpaceAnimalsMP server. It is asked who it is before you can use it.")));
    int entered = b->row_text(b, "srv.address", T(K("sfmp.srv.address", "Server address")),
                              T(K("sfmp.srv.address_hint", "host:port or https://...")), P.typed, (int)sizeof P.typed, 0);
    if (b->button(b, "srv.check", T(K("sfmp.srv.check", "Check")), SAR_UI_BUTTON_NORMAL)) entered = 1;
    if (entered) P.said = servers_check(P.typed) == SERVERS_LOCKED ? SAID_WORKER : SAID_NONE;
    servers_view(&V, 0);
    said_show(b);
    int st = V.typed_state;
    if (st <= SERVERS_TYPED_NONE || st > SERVERS_TYPED_TOO_OLD) return;
    if (st == SERVERS_TYPED_CHECKING) {
        b->busy(b, text_of(b, &kTyped[st]));
        return;
    }
    b->text(b, st == SERVERS_TYPED_OK ? SAR_UI_TONE_OK : SAR_UI_TONE_WARN, text_of(b, &kTyped[st]));
    if (st != SERVERS_TYPED_OK) return;
    b->list_begin(b, "srv.typed", NULL);
    if (V.typed_name[0]) fact(b, "srv.typed.name", T(K("sfmp.conn.server", "Server")), V.typed_name, SAR_UI_TONE_NORMAL);
    ping_words(b, V.typed_latency_ms >= 0 ? 1 : 0, V.typed_latency_ms, words, sizeof words);
    fact(b, "srv.typed.ping", T(K("sfmp.conn.ping", "Ping")), words, V.typed_latency_ms >= 0 ? SAR_UI_TONE_NORMAL : SAR_UI_TONE_WARN);
    seats_words(b, V.typed_seated, V.typed_seats, V.typed_queued, words, sizeof words);
    if (words[0]) fact(b, "srv.typed.seats", T(K("sfmp.conn.players", "Players")), words, SAR_UI_TONE_NORMAL);
    fact(b, "srv.typed.version", T(K("sfmp.conn.version", "Server version")),
         V.typed_version[0] ? V.typed_version : T(K("sfmp.conn.version_unknown", "Not said")), SAR_UI_TONE_DIM);
    b->list_end(b);
    if (b->button(b, "srv.use_typed", T(K("sfmp.srv.use_this", "Use this server")), SAR_UI_BUTTON_PRIMARY) &&
        took(servers_use_address(V.typed))) {
        P.typed[0] = 0;
        servers_check("");
        ui_open(NULL);          // back to where the address was asked for
    }
}

// "Advanced": the directory (the provider's, or the player's own), and the list's order.
static void advanced_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    const OnlineProvider *provider = providers_chosen();
    if (b->opened) P.directory[0] = 0, P.directory_bad = P.directory_synced = 0;
    servers_view(&V, 0);
    if (!V.loaded) servers_load();
    if (!P.directory_synced && V.loaded) snprintf(P.directory, sizeof P.directory, "%s", V.beholder), P.directory_synced = 1;
    b->section(b, T(K("sfmp.srv.directory_title", "Server directory")));
    if (b->row_text(b, "srv.directory", T(K("sfmp.srv.directory", "Directory address")),
                    provider && provider->directory && provider->directory[0] ? T(K("sfmp.srv.directory_hint", "empty: the provider's"))
                                                                              : "https://...",
                    P.directory, (int)sizeof P.directory, 0)) {
        P.directory_bad = servers_set_beholder(P.directory) == SERVERS_BAD_ADDRESS;
        if (!P.directory_bad) servers_refresh();
        servers_view(&V, 0);
    }
    if (P.directory_bad || (V.beholder[0] && !V.beholder_ok))
        b->text(b, SAR_UI_TONE_WARN,
                T(K("sfmp.srv.dir_bad", "That address cannot be used: https, or http on this PC or the local network.")));
    else
        SAY(SAR_UI_TONE_DIM, K("sfmp.srv.dir_about", "The small directory {provider} servers announce themselves to. Leave it as it is "
                                                     "unless you run your own."),
            "provider", provider ? provider->name : "");
    b->section(b, T(K("sfmp.srv.order_title", "Order of the list")));
    int closest = V.closest;
    if (b->row_toggle(b, "srv.closest", T(K("sfmp.srv.closest", "Show closest to me")),
                      T(K("sfmp.srv.closest_desc", "Measures the delay to each server to show the nearest first. Your location is never "
                                                   "used.")),
                      &closest))
        servers_set_closest(closest);
}

// The server in use, in one line: "Name (host)" or the host alone.
static void server_words(const OnlineSnapshot *s, const ServersView *v, char *out, size_t cap) {
    char host[200];
    account_server_host(s->server, host, sizeof host);
    if (v->current_name[0]) snprintf(out, cap, "%s (%s)", v->current_name, host);
    else snprintf(out, cap, "%s", host);
}

// Servers, once set up: the server in use and the browser to change it.
void ui_servers_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    char line[320];
    OnlineSnapshot s;
    online_core_snapshot(&s);
    b->section(b, T(K("sfmp.nav.servers", "Servers")));
    if (b->opened && s.server[0]) servers_probe();   // its name, for the line below
    servers_view(&V, 0);
    if (s.server[0]) {
        server_words(&s, &V, line, sizeof line);
        SAY(SAR_UI_TONE_NORMAL, K("sfmp.srv.playing_on", "Playing on: {server}"), "server", line);
    }
    b->text(b, SAR_UI_TONE_DIM,
            T(K("sfmp.srv.switch_about", "Choosing another server changes where you play. Your gamertag is kept for each server.")));
    browser(b, user ? IN_PAGE : IN_ENTRY);
}

// ---- the privacy policy -----------------------------------------------------------------------------------------------
static struct {
    uint32_t rev;              // the policy's rev the runtime's document was set from
    int set;
    int confirm;               // the question before the consent is withdrawn
} D;

static int has_documents(const SarUiBuilder *b) {
    const SarUiApi *ui = ui_api();
    return ui && SAR_UI_HAS(ui, SarUiApi, document_set) && ui->document_set && SAR_UI_HAS(b, SarUiBuilder, document) && b->document;
}

// How an action of the account's ended, as the page says it (below).
static int result_said(const SarUiBuilder *b, const OnlineSnapshot *s, const char *host);

// The policy's text and the consent to it. 1 when the player accepted or withdrew (an action was queued).
static int privacy_content(const SarUiBuilder *b, const OnlineSnapshot *s, int where) {
    char host[200], url[400];
    PolicyView pv;
    accounts_host(s, host, sizeof host);
    if (!s->server[0]) {
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.profile.need_server", "Choose a server first.")));
        return 0;
    }
    policy_want(s->accounts[0] ? s->accounts : s->server, b->opened);   // the consent is the accounts' (an Identity Provider's)
    policy_view(&pv);
    if (!s->consent)
        SAY(SAR_UI_TONE_NORMAL, K("sfmp.privacy.intro", "{server} keeps your gamertag, a hash of its PIN and your friends list. Read its "
                                                        "privacy policy, then accept it to play there."),
            "server", host);
    switch (pv.state) {
    case POLICY_READY:
        if (has_documents(b)) {
            const SarUiApi *ui = ui_api();
            if (!D.set || D.rev != pv.rev) {
                char *text = malloc(pv.len + 1);
                size_t len = text ? policy_text(text, pv.len + 1) : 0;
                D.set = text && ui->document_set(ui->ctx, DOC_PRIVACY, text, len);
                D.rev = pv.rev;
                free(text);
            }
            if (D.set) b->document(b, DOC_PRIVACY);
        } else {
            seatapi_url(pv.server, "/privacy", url, sizeof url);   // an Identity Provider's address loses its tag
            SAY(SAR_UI_TONE_NORMAL, K("sfmp.privacy.read_at", "The policy is at {url}"), "url", url);
            if (b->row_action(b, "privacy.open", T(K("sfmp.privacy.open", "Open the policy in the browser")), NULL, NULL)) ui_open_url(url);
        }
        if (pv.truncated) b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.privacy.cut", "The text is longer than this page shows.")));
        break;
    case POLICY_NOT_PUBLISHED:
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.privacy.none", "This server publishes no privacy policy of its own.")));
        break;
    case POLICY_UNREACHABLE:
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.privacy.unreachable", "The policy could not be read: the server did not answer.")));
        if (b->button(b, "privacy.retry", T(K("sfmp.common.retry", "Try again")), SAR_UI_BUTTON_NORMAL)) policy_want(s->accounts[0] ? s->accounts : s->server, 1);
        break;
    default: b->busy(b, T(K("sfmp.privacy.reading", "Reading the policy...")));
    }
    int busy = s->acct.busy != 0, acted = 0;
    if (!result_said(b, s, host) && s->consent)
        b->text(b, SAR_UI_TONE_OK, T(K("sfmp.privacy.accepted", "You accepted this server's privacy policy.")));
    if (busy) b->busy(b, T(K("sfmp.srv.asking", "Asking the server...")));
    if (!s->consent) {
        disabled(b, busy || (pv.state != POLICY_READY && pv.state != POLICY_NOT_PUBLISHED));
        if (b->button(b, "privacy.accept", T(K("sfmp.privacy.accept", "Accept")), SAR_UI_BUTTON_PRIMARY)) {
            acted = account_set_consent(1, pv.version[0] ? pv.version : NULL);
            W.at = -1;
            W.finishing = acted && where == IN_SETUP;
        }
        disabled(b, 0);
    } else if (D.confirm) {
        int r = confirm(b, "privacy.withdraw_yes", T(K("sfmp.privacy.withdraw_title", "Withdraw your consent?")),
                        T(K("sfmp.privacy.withdraw_text", "Friends and invitations stop until you accept the policy again.")),
                        T(K("sfmp.privacy.withdraw_yes", "Withdraw")));
        if (r == 1) acted = account_set_consent(0, NULL);
        if (r) D.confirm = 0;
        if (acted && where == IN_PAGE) ui_open(NULL);
    } else {
        disabled(b, busy);
        if (b->button(b, "privacy.withdraw", T(K("sfmp.privacy.withdraw", "Withdraw My Consent")), SAR_UI_BUTTON_NORMAL)) D.confirm = 1;
        disabled(b, 0);
    }
    return acted;
}

static void privacy_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    OnlineSnapshot s;
    online_core_snapshot(&s);
    if (b->opened) D.confirm = 0;
    privacy_content(b, &s, IN_PAGE);
}

// ---- the gamertag -----------------------------------------------------------------------------------------------------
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
        static const SfmpText t = {K("sfmp.profile.need_server", "Choose a server first.")};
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
        static const SfmpText t = {K("sfmp.profile.e_privacy_required", "This server asks you to accept its privacy policy first.")};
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
        static const SfmpText t = {K("sfmp.profile.e_bad_answer", "The answer was not a SpaceAnimalsMP server's: check the server.")};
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

// A page with the account on it comes on screen, or is built again: the form follows the actions that ended.
static void form_follow(const SarUiBuilder *b, const OnlineAccount *a) {
    if (b->opened) {   // shown anew: an empty form, and what the last action said is old news
        form_clear();
        F.seen = a->seq, F.quiet = a->seq + 1;
    }
    if (a->seq != F.seen) {   // an action ended since the last build (or the core started again: nothing is hushed)
        if (a->seq < F.seen) F.quiet = 0;
        F.seen = a->seq;
        F.confirm = 0, F.local = 0;
        if (!account_failed(a->result)) form_clear();
    }
}

static int is_said(const OnlineAccount *a) { return a->seq && F.quiet != a->seq + 1 && result_text(a->result, a->op)->key[0]; }

// The line about the last action (the form's own word first). 1 when one was shown.
static int result_said(const SarUiBuilder *b, const OnlineSnapshot *s, const char *host) {
    const OnlineAccount *a = &s->acct;
    char text[400];
    if (F.local) {
        b->text(b, SAR_UI_TONE_ERROR, text_of(b, &kLocal[F.local]));
        return 1;
    }
    if (!is_said(a)) return 0;
    fill(b, text, sizeof text, result_text(a->result, a->op), a->about, host, a->retry_after > 0 ? (a->retry_after + 59) / 60 : 1,
         a->detail[0] ? a->detail : "-");
    b->text(b, result_tone(a->result), text);
    return 1;
}

// The gamertag's card: a disc with its first letter, and where it is registered.
static void account_card(const SarUiBuilder *b, const OnlineSnapshot *s, const char *host) {
    char text[400];
    if (s->acct.checked) sfmp_trf(b, text, sizeof text, K("sfmp.profile.registered_on", "Registered on {server}"), "server", host, NULL);
    else
        sfmp_trf(b, text, sizeof text, K("sfmp.profile.unchecked", "On {server}. The PIN has not been checked with the server yet."),
                 "server", host, NULL);
    SarUiIcon who = {SAR_UI_ICON_AVATAR, 0, s->name};
    b->card(b, "profile.card", s->name, text, &who, s->acct.checked ? SAR_UI_TONE_OK : SAR_UI_TONE_NORMAL);
}

// The PIN, once: right after the registration, until the player has it. 1 while it is on the page.
static int pin_once(const SarUiBuilder *b, const OnlineAccount *a) {
    char pin[SEATAPI_PIN_LEN + 1];
    int shown = a->pin_new && account_pin(pin);
    if (shown) {
        SAY(SAR_UI_TONE_OK, K("sfmp.profile.your_pin", "Your PIN: {pin}"), "pin", pin);
        b->text(b, SAR_UI_TONE_WARN,
                T(K("sfmp.profile.pin_write", "Write it down. It is the only key to this gamertag on another device, and the server "
                                              "keeps only a hash of it.")));
        if (b->button(b, "profile.pin_ok", T(K("sfmp.profile.pin_ok", "Next")), SAR_UI_BUTTON_PRIMARY)) {
            account_pin_seen();
            W.at = -1;
        }
    }
    memset(pin, 0, sizeof pin);
    return shown;
}

// Register a gamertag, or bring one back with its PIN.
static void account_form(const SarUiBuilder *b, const OnlineSnapshot *s, const char *host) {
    const SarUiTextRule name_rule = {.size = sizeof name_rule, .flags = SAR_INPUT_NAME, .min_chars = 3, .max_chars = SEATAPI_NAME_MAX,
                                     .rule = T(K("sfmp.tag.rule_keys", "3 to 16 letters, digits, _ and -"))};
    const SarUiTextRule pin_rule = {.size = sizeof pin_rule, .flags = SAR_INPUT_PASSWORD | SAR_INPUT_DIGITS,
                                    .min_chars = SEATAPI_PIN_LEN, .max_chars = SEATAPI_PIN_LEN,
                                    .rule = T(K("sfmp.pin.rule_keys", "6 digits"))};
    const OnlineAccount *a = &s->acct;
    int busy = a->busy != 0;
    // the server said the typed name is someone's (or its PIN was not that one): if it is the player's, its PIN goes here
    int taken = is_said(a) && (a->result == ACCOUNT_E_NAME_TAKEN || a->result == ACCOUNT_E_NAME_RESERVED ||
                               a->result == ACCOUNT_E_PIN_WRONG || a->result == ACCOUNT_E_PIN_INVALID) &&
                F.name[0] && same_name(a->about, F.name);
    if (!result_said(b, s, host))
        b->text(b, SAR_UI_TONE_NORMAL, T(K("sfmp.profile.intro", "Register a gamertag to play. You'll get a 6-digit PIN.")));
    SAY(SAR_UI_TONE_DIM, K("sfmp.profile.will_register", "It will be registered on {server}."), "server", host);
    if (busy) b->busy(b, T(K("sfmp.srv.asking", "Asking the server...")));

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
        if (b->button(b, "profile.use", T(K("sfmp.profile.sign_in", "Sign In")), SAR_UI_BUTTON_PRIMARY)) {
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
    if (has_account(s)) {   // F.editing: the account is still there
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.nothing_changes", "Nothing changes until you press Register or Sign In.")));
        if (b->button(b, "profile.keep", T(K("sfmp.profile.keep", "Keep My Gamertag")), SAR_UI_BUTTON_NORMAL)) form_clear();
    }
    disabled(b, 0);
}

// Whether this run of the game plays with the profile on screen (seat.c).
static void run_line(const SarUiBuilder *b, const char *name, const char *server) {
    char base[256], seated[SEATAPI_NAME_MAX + 1], line[200];
    if (g_cfg.mode != SFMP_ONLINE) {
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.play_off", "Online play starts with the game's next start.")));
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

// Profile: by what there is. No server: where to get one. No gamertag on it: register or sign in. A gamertag: its
// card, its PIN on demand, the check, another gamertag, sign out, delete.
void ui_profile_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    OnlineSnapshot s;
    online_core_snapshot(&s);
    const OnlineAccount *a = &s.acct;
    form_follow(b, a);
    char host[200], text[400];
    accounts_host(&s, host, sizeof host);
    int busy = a->busy != 0;

    b->section(b, T(K("sfmp.nav.profile", "Profile")));
    if (!s.running) {
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.profile.no_worker", "The mod's worker does not run: the profile cannot be read.")));
        return;
    }
    if (!s.account_read) {
        b->busy(b, T(K("sfmp.profile.reading", "Reading your profile...")));
        return;
    }
    if (!s.server[0]) {
        b->text(b, SAR_UI_TONE_NORMAL,
                T(K("sfmp.profile.no_server", "A gamertag belongs to a server: choose the server you play on first.")));
        if (b->button(b, "profile.to_servers", T(K("sfmp.profile.to_servers", "Choose a Server")), SAR_UI_BUTTON_PRIMARY) &&
            !ui_open_entry("setup") && !ui_open_entry("servers"))
            ui_open(PAGE_BROWSER);
        return;
    }
    const OnlineProvider *provider = providers_chosen();
    if (provider && providers_count() > 1) SAY(SAR_UI_TONE_DIM, K("sfmp.profile.provider", "Provider: {name}"), "name", provider->name);
    if (!has_account(&s) || F.editing) {
        account_form(b, &s, host);
        return;
    }

    account_card(b, &s, host);
    if (b->opened && a->pin_shown && !a->pin_new) account_show_pin(0);   // a PIN left on screen is not shown again unasked
    if (!result_said(b, &s, host))
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.profile.pin_key", "Its PIN is the key to this gamertag on another device.")));
    if (busy) b->busy(b, T(K("sfmp.srv.asking", "Asking the server...")));
    else run_line(b, s.name, s.server);

    if (!pin_once(b, a)) {   // the PIN on demand: read from the settings when asked, forgotten when hidden
        char pin[SEATAPI_PIN_LEN + 1];
        if (a->pin_shown && account_pin(pin)) {
            SAY(SAR_UI_TONE_OK, K("sfmp.profile.your_pin", "Your PIN: {pin}"), "pin", pin);
            if (b->row_action(b, "profile.pin_hide", T(K("sfmp.profile.pin_hide", "Hide the PIN")), NULL, NULL)) account_show_pin(0);
        } else if (b->row_action(b, "profile.pin_show", T(K("sfmp.profile.pin_show", "Show My PIN")), "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2",
                                 T(K("sfmp.profile.pin_show_desc", "Shows the PIN here until you hide it or leave the page. Anyone "
                                                                   "with the PIN can use your gamertag.")))) {
            account_show_pin(1);
        }
        memset(pin, 0, sizeof pin);
    }

    disabled(b, busy);
    if (b->row_action(b, "profile.check", T(K("sfmp.profile.check", "Check Sign-In")),
                      a->checked ? T(K("sfmp.profile.check_ok", "The server took this PIN"))
                                 : T(K("sfmp.profile.check_not", "Not checked yet")),
                      T(K("sfmp.profile.check_desc", "Asks the server whether this gamertag and its PIN still hold. A profile the "
                                                     "server removed after a month unused is registered again with your PIN."))))
        sent(account_check());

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
        b->section(b, T(K("sfmp.profile.danger", "Danger zone")));
        b->text(b, SAR_UI_TONE_DIM,
                T(K("sfmp.profile.delete_about", "Removes the gamertag and its PIN from this server. Anyone can then register it.")));
        if (b->button(b, "profile.delete", T(K("sfmp.profile.delete", "Delete My Profile on This Server")), SAR_UI_BUTTON_DANGER))
            F.confirm = CONFIRM_DELETE;
    }
    disabled(b, 0);
}

// ---- Get connected: the setup ---------------------------------------------------------------------------------------
static const SfmpText kStep[] = {
    {K("sfmp.setup.provider", "Choose your provider")},
    {K("sfmp.setup.server", "Choose a server")},
    {K("sfmp.setup.account", "Your gamertag")},
    {K("sfmp.setup.privacy", "Privacy policy")},
};

static void step_header(const SarUiBuilder *b, int step) {
    char n[8], of[80], line[240];
    // the step's name is the heading; the bar carries only "Step n of 4" (a long text at its right runs over the bar)
    b->section(b, text_of(b, &kStep[step]));
    sfmp_trf(b, of, sizeof of, K("sfmp.setup.step", "Step {n} of 4"), "n", sfmp_num(n, sizeof n, step + 1), NULL);
    if (SAR_UI_HAS(b, SarUiBuilder, progress) && b->progress) {
        char count[8];   // short, as the text column is narrow ("" would draw the runtime's "42 %")
        snprintf(count, sizeof count, "%d/4", step + 1);
        b->progress(b, of, (float)(step + 1) / 4, count, SAR_UI_TONE_NORMAL);
    } else {
        snprintf(line, sizeof line, "%s: %s", of, text_of(b, &kStep[step]));
        b->text(b, SAR_UI_TONE_INFO, line);
    }
}

static void step_provider(const SarUiBuilder *b) {
    const char *const choose[] = {T(K("sfmp.setup.choose", "Choose"))};
    int n = providers_count(), current = providers_current(), picked = providers_picked();
    if (n == 1 && !picked && !W.auto_provider) {   // nothing to choose: the only provider is taken, the setup goes on
        W.auto_provider = 1;
        int r = providers_choose(0);
        P.said = r == PROVIDERS_LOCKED ? SAID_LOCKED : SAID_NONE;
        if (r == PROVIDERS_OK) {
            servers_refresh();
            W.at = -1;
            sfmp_log("setup: the only provider, %s, was taken", providers_at(0)->id);
        }
    }
    b->text(b, SAR_UI_TONE_NORMAL, T(K("sfmp.setup.provider_about", "A provider runs the servers the game goes online on.")));
    said_show(b);
    b->list_begin(b, "setup.providers", T(K("sfmp.srv.no_provider", "This build knows no provider of servers.")));
    for (int i = 0; i < n; i++) {
        const OnlineProvider *p = providers_at(i);
        char id[40], about_key[64];
        // a provider's own words: the catalogs' text of sfmp.provider.<id> (features.c), else as the provider gave them
        snprintf(id, sizeof id, "setup.provider.%d", i);
        snprintf(about_key, sizeof about_key, "sfmp.provider.%s", p->id);
        const char *about = p->about ? sfmp_tr(b, about_key, p->about) : NULL;
        int mine = picked && i == current, pressed;
        if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
            SarUiListItem it = {.size = sizeof it, .id = id, .title = p->name, .subtitle = about,
                                .detail = mine ? T(K("sfmp.srv.in_use", "In use")) : NULL, .tone = mine ? SAR_UI_TONE_OK : SAR_UI_TONE_DIM,
                                .icon = {.kind = SAR_UI_ICON_AVATAR, .name = p->name}, .actions = choose, .n_actions = 1};
            pressed = b->list_item2(b, &it);
        } else {
            pressed = b->list_item(b, id, p->name, about, NULL, SAR_UI_BADGE_NONE, choose, 1);
        }
        if (pressed) {
            int r = providers_choose(i);
            P.said = r == PROVIDERS_LOCKED ? SAID_LOCKED : SAID_NONE;
            if (r == PROVIDERS_OK) {
                servers_refresh();   // that provider's directory
                W.at = -1;
            }
        }
    }
    b->list_end(b);
}

static void step_server(const SarUiBuilder *b, const OnlineSnapshot *s) {
    char line[320];
    if (s->server[0]) {   // came back here: the one in use, and the way on
        servers_view(&V, 0);
        server_words(s, &V, line, sizeof line);
        SAY(SAR_UI_TONE_OK, K("sfmp.srv.playing_on", "Playing on: {server}"), "server", line);
        if (b->button(b, "setup.continue", T(K("sfmp.common.continue", "Continue")), SAR_UI_BUTTON_PRIMARY)) W.at = -1;
    } else {
        b->text(b, SAR_UI_TONE_NORMAL, T(K("sfmp.setup.server_about", "Pick the server you play on. The nearest ones come first.")));
    }
    int taken = browser(b, IN_SETUP);
    // No server yet and the directory lists exactly one, which answered: nothing to choose, so it is taken and the
    // setup goes on to the gamertag. Once per opening of the setup: a refusal (online play started already) is shown.
    if (!s->server[0] && !taken && !W.auto_tried && V.state == SERVERS_READY && !V.busy && V.total == 1 && V.nrows == 1 &&
        V.rows[0].online == 1 && !V.rows[0].in_use) {
        W.auto_tried = 1;
        if (took(servers_use(V.rows[0].id))) sfmp_log("setup: the only listed server, %s, was taken", V.rows[0].host);
    }
}

static void step_account(const SarUiBuilder *b, const OnlineSnapshot *s) {
    char host[200];
    accounts_host(s, host, sizeof host);
    if (has_account(s) && !F.editing) {   // registered a moment ago (its PIN), or came back here
        account_card(b, s, host);
        result_said(b, s, host);
        if (pin_once(b, &s->acct)) return;
        if (b->button(b, "setup.continue", T(K("sfmp.common.continue", "Continue")), SAR_UI_BUTTON_PRIMARY)) W.at = -1;
        if (b->row_action(b, "profile.change", T(K("sfmp.profile.change", "Use Another Gamertag")), NULL,
                          T(K("sfmp.profile.change_desc", "A PIN belongs to one gamertag. Registering another gamertag replaces "
                                                          "this one on this device.")))) {
            form_clear();
            F.editing = 1;
            F.quiet = s->acct.seq + 1;
        }
        return;
    }
    account_form(b, s, host);
}

// The setup's last step is done: nothing is left to do, so the player is back in the game. 1 once, then.
static int setup_finished(void) {
    if (!W.finishing || ui_online_step() != UI_STEP_DONE) return 0;
    W.finishing = 0;
    ui_close();
    return 1;
}

void ui_setup_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    setup_finished();
    OnlineSnapshot s;
    online_core_snapshot(&s);
    form_follow(b, &s.acct);
    if (b->opened) W.at = -1, W.auto_tried = W.auto_provider = 0, D.confirm = 0;
    int first = ui_online_step();
    if (first == UI_STEP_UNKNOWN) {
        b->section(b, T(K("sfmp.nav.setup", "Get connected")));
        if (s.running) b->busy(b, T(K("sfmp.profile.reading", "Reading your profile...")));
        else b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.profile.no_worker", "The mod's worker does not run: the profile cannot be read.")));
        return;
    }
    if (first == UI_STEP_DONE) {   // (the entry is leaving the sidebar: Connection takes its place)
        b->section(b, T(K("sfmp.nav.setup", "Get connected")));
        b->text(b, SAR_UI_TONE_OK, T(K("sfmp.setup.done", "You are connected: Connection, Servers and Profile are in the list.")));
        return;
    }
    int step = W.at >= 0 && W.at < first ? W.at : first;
    step_header(b, step);
    switch (step) {
    case UI_STEP_PROVIDER: step_provider(b); break;
    case UI_STEP_SERVER: step_server(b, &s); break;
    case UI_STEP_ACCOUNT: step_account(b, &s); break;
    default: privacy_content(b, &s, IN_SETUP);
    }
    // (the server step has no way back to the provider step when there is only the one, taken for the player)
    if (step > UI_STEP_PROVIDER && !(step == UI_STEP_SERVER && providers_count() == 1) &&
        b->row_action(b, "setup.back", T(K("sfmp.common.back", "Back")), text_of(b, &kStep[step - 1]),
                      T(K("sfmp.setup.back_desc", "The step before: what you chose there stays until you change it."))))
        W.at = step - 1;
}

// ---- Connection -------------------------------------------------------------------------------------------------------
static int g_disconnect;       // the question before Disconnect

void ui_connection_build(const SarUiBuilder *b, void *user) {
    ui_shown(UI_SEEN_PAGES);
    (void)user;
    char host[200], base[256], name[SEATAPI_NAME_MAX + 1], line[512], words[160], lobby[300];
    // Never over the setup, nor while ONLINE BATTLE waits for the seat: closing the welcome closes the tab with it.
    int welcome_seat = seat_status(NULL, 0, NULL, 0);
    int finished = setup_finished();   // (Connection takes the setup's place in the list: either may be built first)
    if (!finished && welcome_seat != SEAT_WAITING && welcome_seat != SEAT_REFUSED) ui_discord_first_visit();
    OnlineSnapshot s;
    online_core_snapshot(&s);
    account_server_host(s.server, host, sizeof host);
    uint64_t now = plat_ms();
    if (b->opened) g_disconnect = 0, P.said = SAID_NONE;
    if (s.server[0] && (b->opened || now - P.probed >= SERVERS_REMEASURE_MS)) {   // who the server is and how far, kept fresh
        servers_probe();
        P.probed = now;
    }
    servers_view(&V, 0);

    b->section(b, T(K("sfmp.nav.connection", "Connection")));
    if (!s.server[0]) {
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.srv.none_offline", "No server chosen: you play offline.")));
        return;
    }
    // whether this run of the game is signed in
    int seat = seat_status(base, sizeof base, name, sizeof name);
    int here = seat != SEAT_NONE && servers_same(base, s.server);
    const char *title = V.current_name[0] ? V.current_name : host;
    if (seat == SEAT_SEATED && here) {
        sfmp_trf(b, line, sizeof line, K("sfmp.conn.connected_as", "Connected as {name}"), "name", name, NULL);
        b->card(b, "conn.card", title, line, NULL, SAR_UI_TONE_OK);
    } else if (seat == SEAT_WAITING && here) {
        sfmp_trf(b, line, sizeof line, K("sfmp.profile.signing_in", "Signing in as {name}..."), "name", name, NULL);
        b->card(b, "conn.card", title, line, NULL, SAR_UI_TONE_INFO);
    } else if (seat == SEAT_REFUSED && here) {
        b->card(b, "conn.card", title,
                !s.consent ? T(K("sfmp.profile.e_privacy_required", "This server asks you to accept its privacy policy first."))
                           : T(K("sfmp.conn.refused", "Not connected: the server did not take the gamertag or its PIN. Check the sign-in under Profile.")),
                NULL, SAR_UI_TONE_ERROR);
    } else if (g_cfg.mode != SFMP_ONLINE) {
        b->card(b, "conn.card", title, T(K("sfmp.conn.next_start", "Not connected yet: the game goes online at its next start.")), NULL,
                SAR_UI_TONE_INFO);
    } else {
        b->card(b, "conn.card", title,
                T(K("sfmp.conn.other_run", "Not connected to this server in this run: the change takes effect at the game's next start.")),
                NULL, SAR_UI_TONE_INFO);
    }
    said_show(b);

    UpdateView u;
    update_view(&u);
    const char *mine = u.current[0] ? u.current : SFMP_VERSION;
    b->list_begin(b, "conn.facts", NULL);
    fact(b, "conn.address", T(K("sfmp.conn.address", "Address")), host, SAR_UI_TONE_NORMAL);
    if (V.current_state == SERVERS_TYPED_CHECKING || V.current_state == SERVERS_TYPED_NONE)
        fact(b, "conn.ping", T(K("sfmp.conn.ping", "Ping")), "...", SAR_UI_TONE_DIM);
    else if (V.current_state == SERVERS_TYPED_OK) {
        ping_words(b, V.current_latency_ms >= 0 ? 1 : 0, V.current_latency_ms, words, sizeof words);
        fact(b, "conn.ping", T(K("sfmp.conn.ping", "Ping")), words, V.current_latency_ms >= 0 ? SAR_UI_TONE_NORMAL : SAR_UI_TONE_WARN);
    } else {
        fact(b, "conn.ping", T(K("sfmp.conn.ping", "Ping")), T(K("sfmp.srv.no_answer", "no answer")), SAR_UI_TONE_WARN);
    }
    seats_words(b, V.current_seated, V.current_seats, V.current_queued, words, sizeof words);
    if (words[0]) fact(b, "conn.players", T(K("sfmp.conn.players", "Players")), words, SAR_UI_TONE_NORMAL);
    fact(b, "conn.version", T(K("sfmp.conn.version", "Server version")),
         V.current_version[0] ? V.current_version : T(K("sfmp.conn.version_unknown", "Not said")),
         V.current_version[0] ? SAR_UI_TONE_NORMAL : SAR_UI_TONE_DIM);
    if (u.online_blocked) {
        sfmp_trf(b, words, sizeof words, K("sfmp.conn.compat_old", "Needs SpaceAnimalsMP {version} or newer (this is {mine})"), "version",
                 u.min_version, "mine", mine, NULL);
        fact(b, "conn.compat", T(K("sfmp.conn.compat", "Compatibility")), words, SAR_UI_TONE_ERROR);
    } else {
        sfmp_trf(b, words, sizeof words, K("sfmp.conn.compat_ok", "SpaceAnimalsMP {mine} can play here"), "mine", mine, NULL);
        fact(b, "conn.compat", T(K("sfmp.conn.compat", "Compatibility")), words, SAR_UI_TONE_OK);
    }
    if (seat == SEAT_SEATED && here) {
        snprintf(lobby, sizeof lobby, "%s:%u", g_cfg.server, (unsigned)g_cfg.port);
        fact(b, "conn.lobby", T(K("sfmp.conn.lobby", "Lobby")), lobby, SAR_UI_TONE_DIM);
    }
    fact(b, "conn.privacy", T(K("sfmp.setup.privacy", "Privacy policy")),
         s.consent ? T(K("sfmp.conn.privacy_ok", "Accepted")) : T(K("sfmp.conn.privacy_no", "Not accepted")),
         s.consent ? SAR_UI_TONE_OK : SAR_UI_TONE_WARN);
    b->list_end(b);
    if (V.current_state == SERVERS_TYPED_UNREACHABLE || V.current_state == SERVERS_TYPED_NOT_OURS)
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.conn.no_answer", "The server does not answer right now.")));

    if (b->row_action(b, "conn.privacy_open", T(K("sfmp.conn.read_policy", "Read the privacy policy")), NULL,
                      T(K("sfmp.conn.read_policy_desc", "The server's policy, and your consent to it."))))
        ui_open(PAGE_PRIVACY);

    if (g_disconnect) {
        sfmp_trf(b, line, sizeof line,
                 K("sfmp.conn.disconnect_text", "You stop playing on {server} and play offline until you choose a server again. Your "
                                                "gamertag there is kept."),
                 "server", host, NULL);
        int r = confirm(b, "conn.disconnect_yes", T(K("sfmp.conn.disconnect_title", "Disconnect from this server?")), line,
                        T(K("sfmp.srv.disconnect", "Disconnect")));
        if (r == 1) P.said = said_of(servers_disconnect());
        if (r) g_disconnect = 0;
        return;
    }
    if (b->button(b, "conn.switch", T(K("sfmp.conn.switch", "Switch Server")), SAR_UI_BUTTON_NORMAL) &&
        !ui_open_entry("servers"))
        ui_open(PAGE_BROWSER);   // a runtime without open_entry: the browser as a page over the tab
    if (b->button(b, "conn.disconnect", T(K("sfmp.srv.disconnect", "Disconnect")), SAR_UI_BUTTON_DANGER)) g_disconnect = 1;
}

// ---- the pages over the tab -------------------------------------------------------------------------------------------
int ui_online_register(const SarUiApi *ui) {
    static const struct {
        const char *id;
        SfmpText title;
        SarUiBuildFn build;
        void *user;
    } pages[] = {
        {PAGE_ADDRESS, {K("sfmp.srv.address", "Server address")}, address_build, NULL},
        {PAGE_ADVANCED, {K("sfmp.srv.advanced", "Advanced")}, advanced_build, NULL},
        {PAGE_PRIVACY, {K("sfmp.setup.privacy", "Privacy policy")}, privacy_build, NULL},
        {PAGE_BROWSER, {K("sfmp.nav.servers", "Servers")}, ui_servers_build, (void *)1},   // user: built as a page, which a choice closes
    };
    int n = 0;
    for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        SarUiPage p = {.size = sizeof p, .layout = SAR_UI_LAYOUT_CONTENT, .id = pages[i].id, .title = pages[i].title.en,
                       .build = pages[i].build, .user = pages[i].user, .title_key = pages[i].title.key};
        n += ui->page(ui->ctx, &p) != 0;
    }
    return n;
}

void ui_online_reset(void) {
    memset(&P, 0, sizeof P);
    P.limit = SERVERS_PAGE_SIZE;
    memset(&F, 0, sizeof F);
    memset(&D, 0, sizeof D);
    W.at = -1;
    g_disconnect = 0;
}
