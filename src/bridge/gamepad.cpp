#include "config.h"
#include "bridge/gamepad.h"
#include "bridge/ui_bridge.h"
#include "win32/xinput.h"
#include "core/log.h"
#include "core/time.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdlib.h>
#include "core/sync.h"

struct GamepadSlot {
    SDL_Gamepad* controller;
    SDL_JoystickID id;
    GamepadSnapshot snapshot;
    u16 rumble_left;
    u16 rumble_right;
    u64 rumble_until;
    // XInput vibration is continuous until the guest changes it, so the refresh
    // path must keep re-arming its one-shot SDL effect forever. DirectInput
    // effects are finite: they must actually stop when their duration elapses.
    bool rumble_repeat;
};

static GamepadSlot g_slots[kGamepadMaxSlots] = {};
static mew4g_mutex_t g_lock = MEW4G_MUTEX_INITIALIZER;
static u32 g_last_scan = 0;
// Set from SDL gamepad/joystick hotplug events; consumed by gamepad_update.
// Both run on the SDL main thread.
static bool g_hotplug = false;
static SDL_JoystickID g_removed_ids[16] = {};
static u32 g_removed_count = 0;

static u8 trigger_to_byte(Sint16 v) {
    if (v <= 0)
        return 0;
    return (u8)((i32)v * 255 / 32767);
}

// SDL reports stick angles with -32768 at the top/left, XInput with +32767 at
// the top/right, so the Y axes are inverted. -(-32768) is 32768, which does
// not fit in the XInput SHORT and wraps back to -32768: full up then reads as
// full down. Clamp the inverted value instead of casting it.
static i16 axis_inverted(Sint16 v) {
    i32 r = -(i32)v;
    if (r > 32767)
        r = 32767;
    return (i16)r;
}

static bool was_removed(SDL_JoystickID id, const SDL_JoystickID* removed, u32 count) {
    for (u32 i = 0; i < count; i++) {
        if (removed[i] == id)
            return true;
    }
    return false;
}

static bool id_already_open(SDL_JoystickID id) {
    for (u32 i = 0; i < kGamepadMaxSlots; i++) {
        if (g_slots[i].controller && g_slots[i].id == id)
            return true;
    }
    return false;
}

static void publish_disconnected(u32 slot_idx, bool log_disconnect);

static void sync_controllers(bool force, const SDL_JoystickID* removed, u32 removed_count) {
    ui_bridge_assert_main_thread("gamepad_open_controller");
    bool has_free = false;
    for (u32 i = 0; i < kGamepadMaxSlots; i++) {
        GamepadSlot& slot = g_slots[i];
        if (slot.controller) {
            bool gone = !SDL_GamepadConnected(slot.controller) ||
                        was_removed(slot.id, removed, removed_count);
            if (gone) {
                const char* name = SDL_GetGamepadName(slot.controller);
                LOG_INFO("gamepad: slot %u controller '%s' detached", i, name ? name : "?");
                SDL_CloseGamepad(slot.controller);
                slot.controller = nullptr;
                slot.id = 0;
                slot.rumble_left = 0;
                slot.rumble_right = 0;
                slot.rumble_until = 0;
                slot.rumble_repeat = false;
                publish_disconnected(i, true);
            }
        }
        if (!slot.controller)
            has_free = true;
    }
    if (!has_free)
        return;
    u32 now = time_get_tick_count();
    if (!force && now - g_last_scan < 1000)
        return;
    g_last_scan = now;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (!ids)
        return;
    for (int j = 0; j < n; j++) {
        if (!SDL_IsGamepad(ids[j]) || id_already_open(ids[j]))
            continue;
        u32 free_slot = kGamepadMaxSlots;
        for (u32 i = 0; i < kGamepadMaxSlots; i++) {
            if (!g_slots[i].controller) {
                free_slot = i;
                break;
            }
        }
        if (free_slot >= kGamepadMaxSlots)
            break;
        SDL_Gamepad* c = SDL_OpenGamepad(ids[j]);
        if (c) {
            g_slots[free_slot].controller = c;
            g_slots[free_slot].id = ids[j];
            const char* name = SDL_GetGamepadName(c);
            LOG_INFO("gamepad: slot %u opened controller '%s'",
                     free_slot, name ? name : "?");
        }
    }
    SDL_free(ids);
}

void gamepad_on_sdl_event(void* evp) {
    SDL_Event* ev = (SDL_Event*)evp;
    switch (ev->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        g_hotplug = true;
        if (ev->type == SDL_EVENT_GAMEPAD_REMOVED &&
            g_removed_count < ARRAY_SIZE(g_removed_ids))
            g_removed_ids[g_removed_count++] = ev->gdevice.which;
        break;
    case SDL_EVENT_JOYSTICK_ADDED:
    case SDL_EVENT_JOYSTICK_REMOVED:
        g_hotplug = true;
        if (ev->type == SDL_EVENT_JOYSTICK_REMOVED &&
            g_removed_count < ARRAY_SIZE(g_removed_ids))
            g_removed_ids[g_removed_count++] = ev->jdevice.which;
        break;
    default:
        break;
    }
}

static bool virtual_gamepad_requested(void) {
    return MEW4G_VIRTUAL_GAMEPAD != 0;
}

static void gamepad_refresh_rumble(u32 slot_idx);

static void publish_disconnected(u32 slot_idx, bool log_disconnect) {
    mew4g_mutex_lock(&g_lock);
    if (g_slots[slot_idx].snapshot.connected) {
        GamepadSnapshot s = {};
        s.packet = g_slots[slot_idx].snapshot.packet + 1;
        g_slots[slot_idx].snapshot = s;
        if (log_disconnect)
            LOG_INFO("gamepad: slot %u disconnected", slot_idx);
    }
    GamepadSnapshot published = g_slots[slot_idx].snapshot;
    mew4g_mutex_unlock(&g_lock);
    xinput_gamepad_update(slot_idx, &published);
}

void gamepad_update(void) {
    ui_bridge_assert_main_thread("gamepad_update");
    if (virtual_gamepad_requested()) {
        mew4g_mutex_lock(&g_lock);
        // Publish the connection once on slot 0 and keep the neutral state stable.
        if (!g_slots[0].snapshot.connected) {
            GamepadSnapshot s = {};
            s.connected = true;
            strncpy(s.name, "Virtual Gamepad", sizeof(s.name) - 1);
            s.packet = g_slots[0].snapshot.packet + 1;
            g_slots[0].snapshot = s;
        }
        GamepadSnapshot published0 = g_slots[0].snapshot;
        mew4g_mutex_unlock(&g_lock);
        xinput_gamepad_update(0, &published0);
        for (u32 i = 1; i < kGamepadMaxSlots; i++)
            publish_disconnected(i, false);
        return;
    }
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        SDL_AddGamepadMappingsFromFile("gamecontrollerdb.txt");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            for (u32 i = 0; i < kGamepadMaxSlots; i++)
                publish_disconnected(i, false);
            return;
        }
    }
    bool forced = g_hotplug;
    SDL_JoystickID removed[16];
    u32 removed_count = g_removed_count;
    if (removed_count)
        memcpy(removed, g_removed_ids, removed_count * sizeof(SDL_JoystickID));
    g_hotplug = false;
    g_removed_count = 0;

    sync_controllers(forced, removed, removed_count);

    for (u32 i = 0; i < kGamepadMaxSlots; i++) {
        SDL_Gamepad* c = g_slots[i].controller;
        if (!c) {
            publish_disconnected(i, true);
            continue;
        }
        GamepadSnapshot s = {};
        gamepad_refresh_rumble(i);
        u16 buttons = 0;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_DPAD_UP)) buttons |= 0x0001;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_DPAD_DOWN)) buttons |= 0x0002;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) buttons |= 0x0004;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) buttons |= 0x0008;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_START)) buttons |= 0x0010;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_BACK)) buttons |= 0x0020;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_LEFT_STICK)) buttons |= 0x0040;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) buttons |= 0x0080;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) buttons |= 0x0100;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) buttons |= 0x0200;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_GUIDE)) buttons |= 0x0400;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_SOUTH)) buttons |= 0x1000;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_EAST)) buttons |= 0x2000;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_WEST)) buttons |= 0x4000;
        if (SDL_GetGamepadButton(c, SDL_GAMEPAD_BUTTON_NORTH)) buttons |= 0x8000;

        s.buttons = buttons;
        s.left_trigger = trigger_to_byte(
            SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        s.right_trigger = trigger_to_byte(
            SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        s.lx = (i16)SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_LEFTX);
        s.ly = axis_inverted(SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_LEFTY));
        s.rx = (i16)SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_RIGHTX);
        s.ry = axis_inverted(SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_RIGHTY));
        s.connected = true;
        const char* name = SDL_GetGamepadName(c);
        if (name)
            strncpy(s.name, name, sizeof(s.name) - 1);
        else
            strncpy(s.name, "?", sizeof(s.name) - 1);

        mew4g_mutex_lock(&g_lock);
        if (!g_slots[i].snapshot.connected)
            LOG_INFO("gamepad: slot %u connected '%s'", i, s.name);
        // Compare every field except the packet counter.
        GamepadSnapshot previous = g_slots[i].snapshot;
        s.packet = 0;
        previous.packet = 0;
        bool changed = memcmp(&s, &previous, sizeof(s)) != 0;
        s.packet = g_slots[i].snapshot.packet + (changed ? 1u : 0u);
        g_slots[i].snapshot = s;
        mew4g_mutex_unlock(&g_lock);
        xinput_gamepad_update(i, &s);
    }
}

bool gamepad_rumble(u32 slot, u16 left, u16 right) {
    ui_bridge_assert_main_thread("gamepad_rumble");
    return gamepad_rumble_continuous(slot, left, right);
}

bool gamepad_rumble_continuous(u32 slot_idx, u16 left, u16 right) {
    ui_bridge_assert_main_thread("gamepad_rumble_continuous");
    if (slot_idx >= kGamepadMaxSlots)
        return false;
    GamepadSlot& slot = g_slots[slot_idx];
    slot.rumble_left = left;
    slot.rumble_right = right;
    slot.rumble_until = left || right ? time_get_tick_count64() + 10000 : 0;
    slot.rumble_repeat = (left || right) != 0;
    if (!slot.controller)
        return false;
    return SDL_RumbleGamepad(slot.controller, left, right, left || right ? 10000 : 0);
}

bool gamepad_rumble_for(u32 slot_idx, u16 left, u16 right, u32 duration_ms) {
    ui_bridge_assert_main_thread("gamepad_rumble_for");
    if (slot_idx >= kGamepadMaxSlots)
        return false;
    GamepadSlot& slot = g_slots[slot_idx];
    slot.rumble_left = left;
    slot.rumble_right = right;
    slot.rumble_until = left || right ? time_get_tick_count64() + duration_ms : 0;
    // Always one-shot: a long but finite DirectInput effect must stop when its
    // duration elapses instead of being re-armed forever.
    slot.rumble_repeat = false;
    if (!slot.controller)
        return false;
    return SDL_RumbleGamepad(slot.controller, left, right, duration_ms);
}

static void gamepad_refresh_rumble(u32 slot_idx) {
    GamepadSlot& slot = g_slots[slot_idx];
    if ((!slot.rumble_left && !slot.rumble_right) || !slot.controller)
        return;
    // XInput vibration is continuous until changed, but SDL rumble is
    // one-shot: re-apply shortly before expiry so long effects do not cut out.
    u64 now = time_get_tick_count64();
    if (!slot.rumble_repeat) {
        if (now >= slot.rumble_until) {
            slot.rumble_left = 0;
            slot.rumble_right = 0;
            slot.rumble_until = 0;
            SDL_RumbleGamepad(slot.controller, 0, 0, 0);
        }
        return;
    }
    if (now + 2000 >= slot.rumble_until) {
        slot.rumble_until = now + 10000;
        SDL_RumbleGamepad(slot.controller, slot.rumble_left, slot.rumble_right, 10000);
    }
}

bool gamepad_get_snapshot(u32 slot_idx, GamepadSnapshot* out) {
    if (!out)
        return false;
    if (slot_idx >= kGamepadMaxSlots) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    mew4g_mutex_lock(&g_lock);
    *out = g_slots[slot_idx].snapshot;
    mew4g_mutex_unlock(&g_lock);
    return out->connected;
}
