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

static SDL_Gamepad* g_controller = nullptr;
static GamepadSnapshot g_snapshot = {};
static mew4g_mutex_t g_lock = MEW4G_MUTEX_INITIALIZER;
static u32 g_last_scan = 0;
// Set from SDL gamepad/joystick hotplug events; consumed by gamepad_update.
// Both run on the SDL main thread.
static bool g_hotplug = false;
static u32 g_removed_id = 0;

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

static u16 g_rumble_left = 0;
static u16 g_rumble_right = 0;
static u64 g_rumble_until = 0;
// XInput vibration is continuous until the guest changes it, so the refresh
// path must keep re-arming its one-shot SDL effect forever. DirectInput
// effects are finite: they must actually stop when their duration elapses.
static bool g_rumble_repeat = false;

static bool open_controller(bool force, u32 removed_id) {
    ui_bridge_assert_main_thread("gamepad_open_controller");
    if (g_controller) {
        bool gone = !SDL_GamepadConnected(g_controller) ||
                    (removed_id && (u32)SDL_GetGamepadID(g_controller) == removed_id);
        if (!gone)
            return true;
        const char* name = SDL_GetGamepadName(g_controller);
        LOG_INFO("gamepad: controller '%s' detached", name ? name : "?");
        SDL_CloseGamepad(g_controller);
        g_controller = nullptr;
        g_rumble_left = 0;
        g_rumble_right = 0;
        g_rumble_until = 0;
        g_rumble_repeat = false;
    }
    u32 now = time_get_tick_count();
    if (!force && now - g_last_scan < 1000)
        return false;
    g_last_scan = now;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (!ids)
        return false;
    for (int i = 0; i < n; i++) {
        if (!SDL_IsGamepad(ids[i]))
            continue;
        g_controller = SDL_OpenGamepad(ids[i]);
        if (g_controller) {
            LOG_INFO("gamepad: opened controller '%s'",
                     SDL_GetGamepadName(g_controller));
            break;
        }
    }
    SDL_free(ids);
    return g_controller != nullptr;
}

void gamepad_on_sdl_event(void* evp) {
    SDL_Event* ev = (SDL_Event*)evp;
    switch (ev->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        g_hotplug = true;
        if (ev->type == SDL_EVENT_GAMEPAD_REMOVED)
            g_removed_id = (u32)ev->gdevice.which;
        break;
    case SDL_EVENT_JOYSTICK_ADDED:
    case SDL_EVENT_JOYSTICK_REMOVED:
        g_hotplug = true;
        if (ev->type == SDL_EVENT_JOYSTICK_REMOVED)
            g_removed_id = (u32)ev->jdevice.which;
        break;
    default:
        break;
    }
}

static bool virtual_gamepad_requested(void) {
    return MEW4G_VIRTUAL_GAMEPAD != 0;
}

static void gamepad_refresh_rumble(void);

void gamepad_update(void) {
    ui_bridge_assert_main_thread("gamepad_update");
    if (virtual_gamepad_requested()) {
        mew4g_mutex_lock(&g_lock);
        // Publish the connection once and keep the neutral state stable.
        if (!g_snapshot.connected) {
            GamepadSnapshot s = {};
            s.connected = true;
            strncpy(s.name, "Virtual Gamepad", sizeof(s.name) - 1);
            s.packet = g_snapshot.packet + 1;
            g_snapshot = s;
        }
        // Connected virtual pad has no inputs: keep the packet stable so
        // XInput dwPacketNumber only changes on connect/disconnect.
        GamepadSnapshot published = g_snapshot;
        mew4g_mutex_unlock(&g_lock);
        xinput_gamepad_update(&published);
        return;
    }
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        SDL_AddGamepadMappingsFromFile("gamecontrollerdb.txt");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            mew4g_mutex_lock(&g_lock);
            if (g_snapshot.connected) {
                GamepadSnapshot s = {};
                s.packet = g_snapshot.packet + 1;
                g_snapshot = s;
            }
            GamepadSnapshot published = g_snapshot;
            mew4g_mutex_unlock(&g_lock);
            xinput_gamepad_update(&published);
            return;
        }
    }
    bool forced = g_hotplug;
    u32 removed = g_removed_id;
    g_hotplug = false;
    g_removed_id = 0;
    if (!open_controller(forced, removed)) {
        // Publish a disconnected snapshot so hot-unplug is visible to guests
        // that poll joystick state, without bumping the packet every frame.
        mew4g_mutex_lock(&g_lock);
        if (g_snapshot.connected) {
            GamepadSnapshot s = {};
            s.packet = g_snapshot.packet + 1;
            g_snapshot = s;
            LOG_INFO("gamepad: disconnected");
        }
        GamepadSnapshot published = g_snapshot;
        mew4g_mutex_unlock(&g_lock);
        xinput_gamepad_update(&published);
        return;
    }

    GamepadSnapshot s = {};
    gamepad_refresh_rumble();
    SDL_Gamepad* c = g_controller;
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

    mew4g_mutex_lock(&g_lock);
    if (!g_snapshot.connected)
        LOG_INFO("gamepad: connected '%s'", s.name);
    // Compare every field except the packet counter. Zeroing it on both sides
    // is what actually excludes it; the old memcmp dropped the last four bytes
    // of `name` instead, so a change confined to the tail of the name never
    // advanced dwPacketNumber.
    GamepadSnapshot previous = g_snapshot;
    s.packet = 0;
    previous.packet = 0;
    bool changed = memcmp(&s, &previous, sizeof(s)) != 0;
    s.packet = g_snapshot.packet + (changed ? 1u : 0u);
    g_snapshot = s;
    mew4g_mutex_unlock(&g_lock);
    xinput_gamepad_update(&s);
}

bool gamepad_rumble(u16 left, u16 right) {
    ui_bridge_assert_main_thread("gamepad_rumble");
    return gamepad_rumble_continuous(left, right);
}

bool gamepad_rumble_continuous(u16 left, u16 right) {
    ui_bridge_assert_main_thread("gamepad_rumble_continuous");
    g_rumble_left = left;
    g_rumble_right = right;
    g_rumble_until = left || right ? time_get_tick_count64() + 10000 : 0;
    g_rumble_repeat = (left || right) != 0;
    if (!g_controller)
        return false;
    return SDL_RumbleGamepad(g_controller, left, right, left || right ? 10000 : 0);
}

bool gamepad_rumble_for(u16 left, u16 right, u32 duration_ms) {
    ui_bridge_assert_main_thread("gamepad_rumble_for");
    g_rumble_left = left;
    g_rumble_right = right;
    g_rumble_until = left || right ? time_get_tick_count64() + duration_ms : 0;
    // Always one-shot: a long but finite DirectInput effect must stop when its
    // duration elapses instead of being re-armed forever.
    g_rumble_repeat = false;
    if (!g_controller)
        return false;
    return SDL_RumbleGamepad(g_controller, left, right, duration_ms);
}

static void gamepad_refresh_rumble(void) {
    if ((!g_rumble_left && !g_rumble_right) || !g_controller)
        return;
    // XInput vibration is continuous until changed, but SDL rumble is
    // one-shot: re-apply shortly before expiry so long effects do not cut out.
    u64 now = time_get_tick_count64();
    if (!g_rumble_repeat) {
        // A finite DirectInput effect runs for its duration and then stops.
        // Nothing re-evaluates expired effects, so the motor has to be stopped
        // here; re-arming it would make a 150 ms effect vibrate forever.
        if (now >= g_rumble_until) {
            g_rumble_left = 0;
            g_rumble_right = 0;
            g_rumble_until = 0;
            SDL_RumbleGamepad(g_controller, 0, 0, 0);
        }
        return;
    }
    if (now + 2000 >= g_rumble_until) {
        g_rumble_until = now + 10000;
        SDL_RumbleGamepad(g_controller, g_rumble_left, g_rumble_right, 10000);
    }
}

bool gamepad_get_snapshot(GamepadSnapshot* out) {
    if (!out)
        return false;
    mew4g_mutex_lock(&g_lock);
    *out = g_snapshot;
    mew4g_mutex_unlock(&g_lock);
    return out->connected;
}
