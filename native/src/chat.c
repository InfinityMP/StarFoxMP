// SpaceAnimalsMP: the game's GameChat session (nn::chat), answered by the mod.
//
// The game asks the system who is in the player's GameChat room and shows that in its menus and comms. The runtime
// has no GameChat: its stand-ins answer 0 to everything and write nothing, so GetRoomInfo "succeeds" with whatever was
// on the game's stack and GetChattingUid leaves half of its answer undefined. This file answers the session part
// truthfully: GameChat is there, the player is in no chat, nobody else is. The room is the mod's own (chat_room_set):
// the voice relay's friend room will fill it (milestone 2 of the plan); until then nothing sets it.
//
// The camera and virtual-camera functions (video storages, images, streaming, nn::camera) stay the runtime's: they
// are the game's webcam manager's, which sets its pictures up when a chat runs, and answering them needs native
// images the plugin API does not offer yet.
//
// Layouts (game 2.0.0, read in the game's callers; the same as MKW's, MKWMP's camera.c):
//   nn::chat::RoomInfo, 0xf0 bytes: the player's NetworkServiceAccountId at +0x28, the player's camera flag (u8) at
//   +0x30, the remote member count (s32) at +0x38, then { u64 account; u8 camera; } every 0x10 from +0x40 (11 fit).
//   nn::chat::SharingKey: char[40], a string of at most 39 characters (the game gives its lobby's session id).
//   nn::chat::AudioLevel: 4 bytes each.

#include "sfmp.h"

#include <stdatomic.h>
#include <string.h>

// nn::chat::ResultCancelledByUi (module 226, description 25): the game takes it as "the player closed the screen".
#define CHAT_RESULT_CANCELLED 0x32e2u
// GetRoomInfo outside a chat. The SDK's own value is not known; the game only tests for 0. Module 226, description 1.
#define CHAT_RESULT_NO_ROOM 0x2e2u
#define CHAT_KEY_SIZE 40
#define CHAT_LEVELS_MAX 64

static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static unsigned char g_uid[16];             // the local user in the chat; all zero: in none
static uint8_t g_room[CHAT_ROOM_SIZE];
static int g_chatting;
static char g_key[CHAT_KEY_SIZE];

static void lock(void) { while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {} }
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

int chat_room_encode(uint8_t out[CHAT_ROOM_SIZE], uint64_t self, int self_camera, const ChatMember *members, int n) {
    memset(out, 0, CHAT_ROOM_SIZE);
    memcpy(out + 0x28, &self, 8);
    out[0x30] = self_camera ? 1 : 0;
    int32_t count = 0;
    // members with a camera first: the game has four remote cameras and takes them in this order
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; members && i < n && count < CHAT_ROOM_MEMBERS; i++) {
            uint64_t a = members[i].account;
            if (!a || a == self || (members[i].camera != 0) != (pass == 0)) continue;
            int seen = 0;
            for (int j = 0; j < count && !seen; j++) seen = !memcmp(out + 0x40 + j * 0x10, &a, 8);
            if (seen) continue;
            memcpy(out + 0x40 + count * 0x10, &a, 8);
            out[0x48 + count * 0x10] = members[i].camera ? 1 : 0;
            count++;
        }
    }
    memcpy(out + 0x38, &count, 4);
    return count;
}

void chat_room_set(const unsigned char *uid, uint64_t self, int self_camera, const ChatMember *members, int n) {
    uint8_t room[CHAT_ROOM_SIZE];
    static const unsigned char zero[16];
    int on = uid && memcmp(uid, zero, 16) != 0;
    if (on) chat_room_encode(room, self, self_camera, members, n);
    lock();
    g_chatting = on;
    memcpy(g_uid, on ? uid : zero, 16);
    if (on) memcpy(g_room, room, sizeof g_room);
    else memset(g_room, 0, sizeof g_room);
    unlock();
}

size_t chat_sharing_key(char *out, size_t cap) {
    if (!out || !cap) return 0;
    lock();
    size_t len = strnlen(g_key, CHAT_KEY_SIZE - 1);
    if (len >= cap) len = cap - 1;
    memcpy(out, g_key, len);
    unlock();
    out[len] = 0;
    return len;
}

// ---- the overrides ---------------------------------------------------------------------------------------------------

static void ov_ok(SarCpu *c) { ret_x(c, 0); }
static void ov_cancelled(SarCpu *c) { ret_x(c, CHAT_RESULT_CANCELLED); }

// nn::account::Uid GetChattingUid(): 16 bytes in x0 and x1, all zero when the player is in no chat.
static void ov_chatting_uid(SarCpu *c) {
    uint64_t lo, hi;
    lock();
    memcpy(&lo, g_uid, 8);
    memcpy(&hi, g_uid + 8, 8);
    unlock();
    c->x[0] = lo;
    c->x[1] = hi;
}

// Result GetRoomInfo(RoomInfo *out)
static void ov_room_info(SarCpu *c) {
    uint8_t *out = arg_p(c, 0);
    lock();
    int on = g_chatting;
    if (out) memcpy(out, g_room, CHAT_ROOM_SIZE);   // zeroes outside a chat: never the caller's stack as it was
    unlock();
    ret_x(c, on && out ? 0 : CHAT_RESULT_NO_ROOM);
}

// GetRealtimeAudioLevels(AudioLevel *out, int out_count, const NetworkServiceAccountId *ids, int id_count): silence
// for everyone until the voice engine reports levels.
static void ov_audio_levels(SarCpu *c) {
    void *out = arg_p(c, 0);
    int n = (int)(int32_t)arg_x(c, 1);
    if (out && n > 0) memset(out, 0, 4 * (size_t)(n < CHAT_LEVELS_MAX ? n : CHAT_LEVELS_MAX));
    ret_x(c, 0);
}

// SetSharingKey(const SharingKey &): the room the game wants its players to share a chat in
static void ov_set_key(SarCpu *c) {
    const char *key = arg_p(c, 0);
    char seen[CHAT_KEY_SIZE] = {0};
    if (key) memcpy(seen, key, strnlen(key, CHAT_KEY_SIZE - 1));
    lock();
    int changed = memcmp(g_key, seen, sizeof g_key) != 0;
    memcpy(g_key, seen, sizeof g_key);
    unlock();
    if (changed) sfmp_log("chat: the game's sharing key is set (%zu characters)", strlen(seen));
    ret_x(c, 0);
}

static void ov_clear_key(SarCpu *c) {
    lock();
    int had = g_key[0] != 0;
    memset(g_key, 0, sizeof g_key);
    unlock();
    if (had) sfmp_log("chat: the game's sharing key is cleared");
    ret_x(c, 0);
}

static const struct { const char *name; SarGuestFn fn; } kChat[] = {
    {"_ZN2nn4chat10InitializeEv", ov_ok},
    {"_ZN2nn4chat14GetChattingUidEv", ov_chatting_uid},
    {"_ZN2nn4chat11GetRoomInfoEPNS0_8RoomInfoE", ov_room_info},
    {"_ZN2nn4chat22GetRealtimeAudioLevelsEPNS0_10AudioLevelEiPKNS_7account23NetworkServiceAccountIdEi", ov_audio_levels},
    {"_ZN2nn4chat13SetSharingKeyERKNS0_10SharingKeyE", ov_set_key},
    {"_ZN2nn4chat15ClearSharingKeyEv", ov_clear_key},
    // the system's screens, which do not exist here: closed at once, as if by the player
    {"_ZN2nn4chat13ShowChatStartERKNS_7account3UidE", ov_cancelled},
    {"_ZN2nn4chat28ShowLocalCameraConfigurationENS0_25CameraImageProcessingModeE", ov_cancelled},
    {"_ZN2nn4chat22ShowCameraSharingGuideEv", ov_ok},
    {"_ZN2nn4chat46BeginFullScreenWithLocalCameraAvailableSectionEb", ov_ok},
    {"_ZN2nn4chat44EndFullScreenWithLocalCameraAvailableSectionEv", ov_ok},
};
enum { N_CHAT = sizeof kChat / sizeof kChat[0] };

int chat_count(void) { return N_CHAT; }
const char *chat_name(int i) { return i >= 0 && i < N_CHAT ? kChat[i].name : NULL; }

int chat_claims(const char *name) {
    if (g_cfg.mode != SFMP_ONLINE) return 0;   // installed in online mode only (plugin.c)
    for (int i = 0; i < N_CHAT; i++)
        if (!strcmp(kChat[i].name, name)) return 1;
    return 0;
}

int chat_install(void) {
    chat_room_set(NULL, 0, 0, NULL, 0);
    lock();
    memset(g_key, 0, sizeof g_key);
    unlock();
    int n = 0;
    for (int i = 0; i < N_CHAT; i++) {
        if (g_api->override_symbol(kChat[i].name, prof_wrap(kChat[i].name, NULL, kChat[i].fn))) n++;
        else sfmp_trace("chat: %s not overridden (the runtime refused it)", kChat[i].name);
    }
    sfmp_log("chat: %d of %d GameChat calls answered by the mod (no chat, nobody in the room)", n, N_CHAT);
    return n;
}
