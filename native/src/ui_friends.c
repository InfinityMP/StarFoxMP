// Friends: a drawer at the right of the menu (a DRAWER page of the runtime's "ui" extension), in the model of MKWMP's
// friends page (its ui/page_friends.c).
//
//   Add a friend      by gamertag: asks them, or accepts the request they sent
//   Friend requests   those waiting for the player: Accept, Decline
//   Friends           in the game first, then online, then offline: Invite (to the private match whose INVITE FRIENDS
//                     the player opened in the game: invite.c holds that invitation), Remove
//   Requests you sent Cancel
//
// How it opens: the home shortcut (Y) FRIENDS in the hint bar of the game's menu and of the start screen; on a runtime
// without shortcuts, the entry Friends of the ONLINE tab's sidebar, which says who is around and opens the drawer.
//
// The list and the presence are the mod core's friends service (online/friends.c: one sign-in, the server's long
// poll); the friends themselves are read where the invitation picker reads them (invite.c's invite_friends, which the
// service fills), so both show the same people in the same order with the same marks.
#include "ui_online.h"

#include "sfmp.h"
#include "ui_text.h"

#include "online/friendnews.h"
#include "online/friends.h"
#include "plat.h"
#include "seatapi.h"

#include <stdio.h>
#include <string.h>

static struct {
    char name[SEATAPI_NAME_MAX + 1];     // the gamertag being typed
    char remove[SEATAPI_NAME_MAX + 1];   // the friend the question is about ("": none asked)
    int rule;                            // the typed text is no gamertag
} G;

// How an action ended, or why the list does not come. {name}, {n} minutes and {detail} are filled in.
static const SfmpText *note_text(int note) {
    static const SfmpText none = {"", ""};
    switch (note) {
    case FRIENDS_NOW: {
        static const SfmpText t = {K("sfmp.friends.n_now", "You and {name} are friends now.")};
        return &t;
    }
    case FRIENDS_REQUEST_SENT: {
        static const SfmpText t = {K("sfmp.friends.n_sent", "Friend request sent to {name}.")};
        return &t;
    }
    case FRIENDS_REQUEST_DECLINED: {
        static const SfmpText t = {K("sfmp.friends.n_declined", "{name}'s request declined.")};
        return &t;
    }
    case FRIENDS_REQUEST_CANCELLED: {
        static const SfmpText t = {K("sfmp.friends.n_cancelled", "Your request to {name} is cancelled.")};
        return &t;
    }
    case FRIENDS_REMOVED: {
        static const SfmpText t = {K("sfmp.friends.n_removed", "{name} is no longer your friend.")};
        return &t;
    }
    case FRIENDS_E_UNREACHABLE: {
        static const SfmpText t = {K("sfmp.friends.e_unreachable", "The server cannot be reached right now. It is asked again.")};
        return &t;
    }
    case FRIENDS_E_NAME_INVALID: {
        static const SfmpText t = {K("sfmp.tag.rule", "A gamertag is 3 to 16 letters, digits, _ or -.")};
        return &t;
    }
    case FRIENDS_E_UNKNOWN: {
        static const SfmpText t = {K("sfmp.friends.e_unknown", "No player named {name} on this server.")};
        return &t;
    }
    case FRIENDS_E_SELF: {
        static const SfmpText t = {K("sfmp.friends.e_self", "That is your own gamertag.")};
        return &t;
    }
    case FRIENDS_E_EXISTS: {
        static const SfmpText t = {K("sfmp.friends.e_exists", "You and {name} are friends already.")};
        return &t;
    }
    case FRIENDS_E_PENDING: {
        static const SfmpText t = {K("sfmp.friends.e_pending", "You already sent {name} a request: they have not answered yet.")};
        return &t;
    }
    case FRIENDS_E_LIMIT: {
        static const SfmpText t = {K("sfmp.friends.e_limit", "The friends list is full, or too many requests are waiting.")};
        return &t;
    }
    case FRIENDS_E_REQUEST_GONE: {
        static const SfmpText t = {K("sfmp.friends.e_gone", "That request is no longer there.")};
        return &t;
    }
    case FRIENDS_E_RATE_LIMITED: {
        static const SfmpText t = {K("sfmp.profile.e_rate_limited", "Too many tries. Wait {n} min, then try again.")};
        return &t;
    }
    case FRIENDS_E_PRIVACY: {
        static const SfmpText t = {K("sfmp.friends.need_consent", "Friends need the server's privacy policy accepted.")};
        return &t;
    }
    case FRIENDS_E_PIN_WRONG:
    case FRIENDS_E_NOT_REGISTERED: {
        static const SfmpText t = {K("sfmp.friends.e_sign_in", "The server did not take your gamertag or its PIN: check the sign-in under Profile.")};
        return &t;
    }
    case FRIENDS_E_BANNED: {
        static const SfmpText t = {K("sfmp.profile.e_banned", "This server does not let this gamertag or this connection in (banned).")};
        return &t;
    }
    case FRIENDS_E_REFUSED: {
        static const SfmpText t = {K("sfmp.profile.e_refused", "The server refused: {detail}")};
        return &t;
    }
    default: return &none;
    }
}

// The view's note in words (b: the builder inside a build, NULL anywhere else). 0: it says nothing.
static int note_words(const SarUiBuilder *b, const FriendsView *v, char *line, size_t cap) {
    const SfmpText *t = note_text(v->note);
    char n[16], detail[200];
    if (!t->key[0]) return 0;
    size_t k = 0;   // the server's own words, on one line
    for (const char *c = v->note_detail; *c && k + 1 < sizeof detail; c++) detail[k++] = (unsigned char)*c >= 0x20 ? *c : ' ';
    detail[k] = 0;
    sfmp_trf(b, line, cap, t->key, t->en, "name", v->note_name, "n",
             sfmp_num(n, sizeof n, v->note_seconds > 0 ? (v->note_seconds + 59) / 60 : 1), "detail", detail[0] ? detail : "-", NULL);
    return 1;
}

static void note_show(const SarUiBuilder *b, const FriendsView *v) {
    char line[400];
    if (G.rule) {
        b->text(b, SAR_UI_TONE_WARN, T(K("sfmp.tag.rule", "A gamertag is 3 to 16 letters, digits, _ or -.")));
        return;
    }
    if (note_words(b, v, line, sizeof line)) b->text(b, friends_note_failed(v->note) ? SAR_UI_TONE_WARN : SAR_UI_TONE_OK, line);
}

// A person of a list: an avatar where the runtime draws one, what is said of them at the right, the actions.
static int person(const SarUiBuilder *b, const char *id, const char *name, const char *detail, uint32_t tone, int busy,
                  const char *const *actions, int n_actions) {
    if (SAR_UI_HAS(b, SarUiBuilder, list_item2) && b->list_item2) {
        SarUiListItem it = {.size = sizeof it, .flags = busy ? SAR_UI_BUSY : 0, .id = id, .title = name, .detail = detail,
                            .icon = {.kind = SAR_UI_ICON_AVATAR, .name = name}, .tone = tone, .actions = actions,
                            .n_actions = n_actions};
        return b->list_item2(b, &it);
    }
    return b->list_item(b, id, name, detail, NULL, SAR_UI_BADGE_NONE, actions, n_actions);
}

static void act(int action, const char *name) {
    G.rule = 0;
    friends_act(action, name);   // how it ended is the view's note
}

static void friends_build(const SarUiBuilder *b, void *user) {
    (void)user;
    static FriendsView v;                // the UI thread's
    static InviteFriend list[SEATAPI_FRIENDS_MAX];
    const SarUiTextRule name_rule = {.size = sizeof name_rule, .flags = SAR_INPUT_NAME, .min_chars = 3, .max_chars = SEATAPI_NAME_MAX,
                                     .rule = T(K("sfmp.tag.rule_keys", "3 to 16 letters, digits, _ and -"))};
    const char *const kState[] = {T(K("sfmp.invite.in_game", "In the game")), T(K("sfmp.invite.online", "Online")),
                                  T(K("sfmp.invite.offline", "Offline"))};
    static const uint32_t kTone[] = {SAR_UI_TONE_OK, SAR_UI_TONE_INFO, SAR_UI_TONE_DIM};
    char id[SEATAPI_NAME_MAX + 8];
    if (b->opened) {
        memset(&G, 0, sizeof G);
        friends_note_clear();
        friends_wake();          // the account may have changed since the drawer was last open
    }
    friends_view(&v);
    switch (v.state) {
    case FRIENDS_OFF:
    case FRIENDS_NO_ACCOUNT:
        b->text(b, SAR_UI_TONE_DIM,
                T(K("sfmp.friends.need_account", "Friends need a gamertag on a server: finish Get connected first.")));
        return;
    case FRIENDS_NO_CONSENT:
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.friends.need_consent", "Friends need the server's privacy policy accepted.")));
        return;
    default: break;
    }
    if (!v.loaded && !friends_note_failed(v.note)) {
        b->busy(b, T(K("sfmp.invite.asking", "Asking who is around...")));
        return;
    }
    note_show(b, &v);
    if (v.busy) b->busy(b, T(K("sfmp.srv.asking", "Asking the server...")));
    if (!v.loaded) return;

    // by gamertag: asks them, or accepts theirs
    b->section(b, T(K("sfmp.friends.add_title", "Add a friend")));
    char typed[SEATAPI_NAME_MAX + 1];
    snprintf(typed, sizeof typed, "%s", G.name);
    int entered = SAR_UI_HAS(b, SarUiBuilder, row_text2) && b->row_text2
                      ? b->row_text2(b, "friends.name", T(K("sfmp.friends.tag", "A friend's gamertag")),
                                     T(K("sfmp.tag.hint", "3 to 16 letters, digits, _ or -")), typed, (int)sizeof typed, &name_rule)
                      : b->row_text(b, "friends.name", T(K("sfmp.friends.tag", "A friend's gamertag")),
                                    T(K("sfmp.tag.hint", "3 to 16 letters, digits, _ or -")), typed, (int)sizeof typed, SAR_INPUT_NAME);
    if (entered) {
        snprintf(G.name, sizeof G.name, "%s", typed);
        G.rule = 0;
        friends_note_clear();
    }
    if (b->button(b, "friends.add", T(K("sfmp.friends.add", "Add friend")), SAR_UI_BUTTON_PRIMARY) && !v.busy) {
        if (!seatapi_name_ok(G.name)) {
            G.rule = 1;
        } else {
            act(FRIENDS_ADD, G.name);
            G.name[0] = 0;
        }
    }

    if (v.list.nincoming) {
        const char *const answers[] = {T(K("sfmp.invite.accept", "Accept")), T(K("sfmp.invite.decline", "Decline"))};
        b->section(b, T(K("sfmp.friends.requests", "Friend requests")));
        b->list_begin(b, "friends.incoming", NULL);
        for (int i = 0; i < v.list.nincoming; i++) {
            const char *name = v.list.incoming[i].name;
            snprintf(id, sizeof id, "r:%s", name);
            int r = person(b, id, name, T(K("sfmp.friends.asks", "Wants to be your friend")), SAR_UI_TONE_INFO, 0, answers, 2);
            if (r == 2 && !v.busy) act(FRIENDS_ACCEPT, name);
            if (r == 3 && !v.busy) act(FRIENDS_DECLINE, name);
        }
        b->list_end(b);
    }

    // the friends, where the invitation picker reads them: in the game first, then online, then offline
    int held = invite_held(), status = INVITE_FRIENDS_NONE;
    int n = invite_friends(list, (int)(sizeof list / sizeof list[0]), &status);
    const char *const with_invite[] = {T(K("sfmp.invite.invite", "Invite")), T(K("sfmp.friends.remove", "Remove"))};
    const char *const only_remove[] = {T(K("sfmp.friends.remove", "Remove"))};
    b->section(b, T(K("sfmp.friends.title", "Friends")));
    b->list_begin(b, "friends.list", T(K("sfmp.friends.none", "No friends yet: add one by gamertag above.")));
    for (int i = 0; i < n; i++) {
        const InviteFriend *f = &list[i];
        snprintf(id, sizeof id, "f:%s", f->name);
        int state = f->state <= INVITE_FRIEND_OFFLINE ? f->state : INVITE_FRIEND_OFFLINE;
        int going = f->sent == INVITE_SENDING || f->sent == INVITE_POSTING;
        const char *mark = f->sent == INVITE_SENT ? T(K("sfmp.invite.invited", "Invited"))
                           : going ? T(K("sfmp.invite.inviting", "Inviting..."))
                           : f->sent == INVITE_FAILED ? T(K("sfmp.invite.not_sent", "Not sent")) : NULL;
        int can_invite = held && !going && f->sent != INVITE_SENT;
        int r = person(b, id, f->name, mark ? mark : kState[state], f->sent == INVITE_FAILED ? SAR_UI_TONE_WARN : kTone[state], going,
                       can_invite ? with_invite : only_remove, can_invite ? 2 : 1);
        if (can_invite && r == 2) invite_send_to(f->name);
        else if (r == (can_invite ? 3 : 2)) snprintf(G.remove, sizeof G.remove, "%s", f->name);
    }
    b->list_end(b);
    if (n)
        b->text(b, SAR_UI_TONE_DIM,
                held ? T(K("sfmp.friends.invite_held", "Invite sends your private match's invitation."))
                     : T(K("sfmp.friends.invite_how", "To invite a friend, choose INVITE FRIENDS in a private match's lobby in the game.")));

    if (v.list.noutgoing) {
        const char *const cancel[] = {T(K("sfmp.common.cancel", "Cancel"))};
        b->section(b, T(K("sfmp.friends.outgoing", "Requests you sent")));
        b->list_begin(b, "friends.outgoing", NULL);
        for (int i = 0; i < v.list.noutgoing; i++) {
            const char *name = v.list.outgoing[i].name;
            snprintf(id, sizeof id, "o:%s", name);
            if (person(b, id, name, T(K("sfmp.friends.waiting", "Waiting for their answer")), SAR_UI_TONE_DIM, 0, cancel, 1) == 2 && !v.busy)
                act(FRIENDS_CANCEL, name);
        }
        b->list_end(b);
    }

    if (G.remove[0]) {   // removing a friend is asked first
        char title[120];
        const char *const yes[] = {T(K("sfmp.friends.remove", "Remove"))};
        sfmp_trf(b, title, sizeof title, K("sfmp.friends.remove_title", "Remove {name} from your friends?"), "name", G.remove, NULL);
        int r;
        if (SAR_UI_HAS(b, SarUiBuilder, ask) && b->ask)
            r = b->ask(b, "friends.remove_yes", title, T(K("sfmp.friends.remove_text", "You can add them again later: they will have to accept.")),
                       yes, 1, SAR_UI_BUTTON_DANGER);
        else r = 1;              // a runtime without questions: the press was the answer
        if (r == 1) act(FRIENDS_REMOVE, G.remove);
        if (r) G.remove[0] = 0;
    }
}

int ui_friends_requests(void) {
    int requests = 0;
    friends_counts(NULL, &requests);
    return requests;
}

// Friends in the sidebar: who is around, and the way into the drawer.
void ui_friends_entry_build(const SarUiBuilder *b, void *user) {
    (void)user;
    int online = 0, requests = 0;
    char a[16], c[16];
    static FriendsView v;
    b->section(b, T(K("sfmp.friends.title", "Friends")));
    friends_view(&v);
    friends_counts(&online, &requests);
    if (v.state == FRIENDS_NO_CONSENT) {
        b->text(b, SAR_UI_TONE_DIM, T(K("sfmp.friends.need_consent", "Friends need the server's privacy policy accepted.")));
    } else if (v.state == FRIENDS_OFF || v.state == FRIENDS_NO_ACCOUNT) {
        b->text(b, SAR_UI_TONE_DIM,
                T(K("sfmp.friends.need_account", "Friends need a gamertag on a server: finish Get connected first.")));
    } else if (!v.loaded) {
        b->busy(b, T(K("sfmp.invite.asking", "Asking who is around...")));
    } else {
        SAY(SAR_UI_TONE_NORMAL, K("sfmp.friends.summary", "Friends online: {online} of {n}"), "online", sfmp_num(a, sizeof a, online), "n",
            sfmp_num(c, sizeof c, v.list.nfriends));
        if (requests)
            SAY(SAR_UI_TONE_INFO, K("sfmp.friends.summary_requests", "Friend requests waiting: {n}"), "n", sfmp_num(a, sizeof a, requests));
    }
    if (b->button(b, "friends.open", T(K("sfmp.friends.open", "Open Friends")), SAR_UI_BUTTON_PRIMARY)) ui_open(UI_FRIENDS_PAGE);
    b->text(b, SAR_UI_TONE_DIM,
            T(K("sfmp.friends.about", "Add friends by gamertag, answer their requests and invite them to your private match.")));
}

int ui_friends_register(const SarUiApi *ui) {
    static const SfmpText title = {K("sfmp.friends.title", "Friends")};
    SarUiPage page = {.size = sizeof page, .layout = SAR_UI_LAYOUT_CONTENT, .id = UI_FRIENDS_PAGE, .title = title.en,
                      .build = friends_build, .title_key = title.key, .present = SAR_UI_PRESENT_DRAWER};
    return ui->page(ui->ctx, &page) != 0;
}

// ---- what happens with friends, told at once ------------------------------------------------------------------------
// A toast at the top right (the runtime's notice line where it has none), worded when it is sent, in the menu language
// of that moment. Pressed (the menu open), it opens the drawer.
static void tell(const char *id, uint32_t tone, const char *name, const char *title, const char *text, float seconds) {
    const SarUiApi *ui = ui_api();
    if (ui && SAR_UI_HAS(ui, SarUiApi, toast) && ui->toast) {
        SarUiToast t = {.size = sizeof t, .tone = tone, .id = id, .title = title, .text = text,
                        .icon = {.kind = name && name[0] ? SAR_UI_ICON_AVATAR : SAR_UI_ICON_NONE, .name = name}, .seconds = seconds,
                        .page = UI_FRIENDS_PAGE};
        ui->toast(ui->ctx, &t);
    } else if (g_api->notice) {
        char line[400];
        snprintf(line, sizeof line, "%s%s%s", title, text && text[0] ? ": " : "", text ? text : "");
        g_api->notice(line, (int)seconds);
    }
}

// A request, on a runtime whose toasts are answered during play: OK held accepts it, Back puts the card away (the
// request waits in the drawer). The names of the last few, for their toasts' callbacks.
static char g_asker[8][SEATAPI_NAME_MAX + 1];
static int g_asker_next;

static void request_accept(void *user) { friends_act(FRIENDS_ACCEPT, user); }   // how it ended is told as any action's

static void tell_request(const char *id, const char *name, const char *title, const char *open) {
    const SarUiApi *ui = ui_api();
    if (!ui || !ui_toast_holds(ui, 0)) {
        tell(id, SAR_UI_TONE_INFO, name, title, open, 10);
        return;
    }
    char *who = g_asker[g_asker_next];
    g_asker_next = (g_asker_next + 1) % (int)(sizeof g_asker / sizeof g_asker[0]);
    snprintf(who, sizeof g_asker[0], "%s", name);
    SarUiToast t = {.size = sizeof t, .tone = SAR_UI_TONE_INFO, .id = id, .title = title,
                    .icon = {.kind = SAR_UI_ICON_AVATAR, .name = who}, .seconds = 12, .activate = request_accept, .user = who,
                    .hold_button = SAR_UI_BUTTON_A, .dismiss_button = SAR_UI_BUTTON_B};
    ui->toast(ui->ctx, &t);
}

// The friends service's view changed (features.c; its thread or the worker, one at a time): a friend came online or
// started playing, someone asks, someone accepted (online/friendnews.h decides what is news), and how the action the
// player asked for ended, which the drawer says too.
void ui_friends_changed(void) {
    static FriendsView v;
    static FriendNews news;
    static uint32_t acted;
    static int first = 1;
    FriendNewsItem items[6];
    char title[200], id[40], count[16];
    friends_view(&v);
    if (!first && v.acted != acted && v.note != FRIENDS_NOTE_NONE && note_words(NULL, &v, title, sizeof title))
        tell("friends.action", friends_note_failed(v.note) ? SAR_UI_TONE_WARN : SAR_UI_TONE_OK, v.note_name, title, NULL, 5);
    acted = v.acted, first = 0;
    if (!v.loaded) return;
    const char *open = sfmp_tr(NULL, K("sfmp.friends.toast_open", "Answer in Friends (Y in the menu)."));
    int n = friendnews_step(&news, v.name, &v.list, plat_ms(), items, (int)(sizeof items / sizeof items[0]));
    for (int i = 0; i < n; i++) {
        const FriendNewsItem *it = &items[i];
        snprintf(id, sizeof id, "friends.%d.%s", it->kind, it->name);
        switch (it->kind) {
        case FRIENDNEWS_ONLINE:
            sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.t_online", "{name} is online"), "name", it->name, NULL);
            tell(id, SAR_UI_TONE_INFO, it->name, title, NULL, 4);
            break;
        case FRIENDNEWS_PLAYING:
            sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.t_playing", "{name} is playing"), "name", it->name, NULL);
            tell(id, SAR_UI_TONE_INFO, it->name, title, NULL, 4);
            break;
        case FRIENDNEWS_REQUEST:
            sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.t_request", "{name} sent you a friend request"), "name", it->name, NULL);
            tell_request(id, it->name, title, open);
            break;
        case FRIENDNEWS_ACCEPTED:
            sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.t_accepted", "{name} accepted your friend request"), "name", it->name,
                     NULL);
            tell(id, SAR_UI_TONE_OK, it->name, title, NULL, 6);
            break;
        case FRIENDNEWS_REQUESTS_WAITING:
            if (it->count == 1) {
                sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.t_request", "{name} sent you a friend request"), "name", it->name, NULL);
                tell_request("friends.waiting", it->name, title, open);
            } else {
                sfmp_trf(NULL, title, sizeof title, K("sfmp.friends.summary_requests", "Friend requests waiting: {n}"), "n",
                         sfmp_num(count, sizeof count, it->count), NULL);
                tell("friends.waiting", SAR_UI_TONE_INFO, NULL, title, open, 10);
            }
            break;
        default: break;
        }
    }
}

void ui_friends_reset(void) { memset(&G, 0, sizeof G); }
