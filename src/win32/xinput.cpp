#include "win32/xinput.h"
#include "win32/win32.h"
#include "bridge/gamepad.h"
#include "bridge/ui_bridge.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/time.h"
#include "module/module.h"

constexpr u32 ERROR_DEVICE_NOT_CONNECTED = 1167;

struct XINPUT_GAMEPAD {
    u16 wButtons;
    u8 bLeftTrigger;
    u8 bRightTrigger;
    i16 sThumbLX;
    i16 sThumbLY;
    i16 sThumbRX;
    i16 sThumbRY;
};

struct XINPUT_STATE {
    u32 dwPacketNumber;
    XINPUT_GAMEPAD Gamepad;
};

struct XINPUT_VIBRATION {
    u16 wLeftMotorSpeed;
    u16 wRightMotorSpeed;
};

struct XINPUT_CAPABILITIES {
    u8 Type;
    u8 SubType;
    u16 Flags;
    XINPUT_GAMEPAD Gamepad;
    XINPUT_VIBRATION Vibration;
};

struct XINPUT_BATTERY_INFORMATION {
    u8 BatteryType;
    u8 BatteryLevel;
};

struct XINPUT_KEYSTROKE {
    u16 VirtualKey;
    u16 Unicode;
    u16 Flags;
    u8 UserIndex;
    u8 HidCode;
};

static bool snapshot_connected(u32 slot) {
    GamepadSnapshot s;
    return gamepad_get_snapshot(slot, &s);
}

// Vibration updates and enable transitions are serialized on the host UI thread.
// The reporting flag is read atomically by XInputGetState on guest threads.
static bool g_xinput_enabled = true;
static XINPUT_VIBRATION g_last_vibration[kGamepadMaxSlots] = {};
static mew4g_mutex_t g_state_lock = MEW4G_MUTEX_INITIALIZER;
static XINPUT_GAMEPAD g_reported_gamepad[kGamepadMaxSlots] = {};
static u32 g_reported_packet[kGamepadMaxSlots] = {};
static bool g_have_reported_gamepad[kGamepadMaxSlots] = {};
static bool g_have_logged_connected[kGamepadMaxSlots] = {};
static bool g_last_logged_connected[kGamepadMaxSlots] = {};

// Input is sampled on the host event pump, not on XInputGetKeystroke calls,
// so a press and release between guest polls still produces both events.
static mew4g_mutex_t g_key_lock = MEW4G_MUTEX_INITIALIZER;
static XINPUT_KEYSTROKE g_key_queue[128];
static u32 g_key_head = 0, g_key_count = 0;
static u32 g_key_bits[kGamepadMaxSlots] = {};
static bool g_key_connected[kGamepadMaxSlots] = {};
static u64 g_key_repeat_at[kGamepadMaxSlots][32] = {};
static const u16 g_key_codes[32] = {
    0x5800, 0x5801, 0x5802, 0x5803, 0x5804, 0x5805, 0x5806, 0x5807,
    0x5810, 0x5811, 0x5812, 0x5813, 0x5814, 0x5815, 0x5816, 0x5817,
    0x5820, 0x5821, 0x5822, 0x5823, 0x5824, 0x5825, 0x5826, 0x5827,
    0x5830, 0x5831, 0x5832, 0x5833, 0x5834, 0x5835, 0x5836, 0x5837,
};

static u32 stick_key(i16 x, i16 y, i32 deadzone, u32 base) {
    bool left = x < -deadzone, right = x > deadzone;
    bool up = y > deadzone, down = y < -deadzone;
    if (up && left) return 1u << (base + 4);
    if (up && right) return 1u << (base + 5);
    if (down && right) return 1u << (base + 6);
    if (down && left) return 1u << (base + 7);
    if (up) return 1u << base;
    if (down) return 1u << (base + 1);
    if (right) return 1u << (base + 2);
    if (left) return 1u << (base + 3);
    return 0;
}

static void enqueue_key(u32 slot, u32 key, u16 flags) {
    if (g_key_count == ARRAY_SIZE(g_key_queue)) {
        g_key_head = (g_key_head + 1) % ARRAY_SIZE(g_key_queue);
        --g_key_count;
    }
    u32 tail = (g_key_head + g_key_count++) % ARRAY_SIZE(g_key_queue);
    g_key_queue[tail] = {g_key_codes[key], 0, flags, (u8)slot, 0};
}

static void purge_keys_for_slot(u32 slot) {
    u32 out = 0;
    for (u32 i = 0; i < g_key_count; i++) {
        u32 idx = (g_key_head + i) % ARRAY_SIZE(g_key_queue);
        if (g_key_queue[idx].UserIndex != (u8)slot) {
            u32 dst = (g_key_head + out) % ARRAY_SIZE(g_key_queue);
            if (dst != idx)
                g_key_queue[dst] = g_key_queue[idx];
            out++;
        }
    }
    g_key_count = out;
    if (g_key_count == 0)
        g_key_head = 0;
}

void xinput_gamepad_update(u32 slot, const GamepadSnapshot* snapshot) {
    if (slot >= kGamepadMaxSlots)
        return;
    mew4g_mutex_lock(&g_key_lock);
    if (!snapshot || !snapshot->connected) {
        if (g_key_connected[slot]) {
            g_key_connected[slot] = false;
            g_key_bits[slot] = 0;
            purge_keys_for_slot(slot);
        }
        g_last_vibration[slot] = {};
        mew4g_mutex_unlock(&g_key_lock);
        return;
    }
    bool enabled = __atomic_load_n(&g_xinput_enabled, __ATOMIC_ACQUIRE);
    u32 buttons = enabled ? snapshot->buttons : 0;
    u32 bits = ((buttons & 0xf000u) >> 12) |
               ((buttons & 0x0200u) ? 1u << 4 : 0) |
               ((buttons & 0x0100u) ? 1u << 5 : 0) |
               ((enabled && snapshot->left_trigger > 30) ? 1u << 6 : 0) |
               ((enabled && snapshot->right_trigger > 30) ? 1u << 7 : 0) |
               ((buttons & 0x00ffu) << 8) |
               (enabled ? stick_key(snapshot->lx, snapshot->ly, 7849, 16) : 0) |
               (enabled ? stick_key(snapshot->rx, snapshot->ry, 8689, 24) : 0);
    u64 now = time_get_tick_count64();
    if (!g_key_connected[slot]) {
        g_key_bits[slot] = 0;
        g_key_connected[slot] = true;
    }
    for (u32 i = 0; i < ARRAY_SIZE(g_key_codes); i++) {
        u32 bit = 1u << i;
        if ((bits & bit) != (g_key_bits[slot] & bit)) {
            enqueue_key(slot, i, (bits & bit) ? 1 : 2);
            g_key_repeat_at[slot][i] = now + 500;
        } else if ((bits & bit) && now >= g_key_repeat_at[slot][i]) {
            enqueue_key(slot, i, 1 | 4);
            g_key_repeat_at[slot][i] = now + 100;
        }
    }
    g_key_bits[slot] = bits;
    mew4g_mutex_unlock(&g_key_lock);
}

struct VibrationArgs {
    u32 slot;
    XINPUT_VIBRATION vibration;
};

static void* set_vibration_main(void* p) {
    VibrationArgs* args = (VibrationArgs*)p;
    if (args->slot >= kGamepadMaxSlots || !snapshot_connected(args->slot))
        return nullptr;
    g_last_vibration[args->slot] = args->vibration;
    if (__atomic_load_n(&g_xinput_enabled, __ATOMIC_ACQUIRE))
        gamepad_rumble(args->slot, args->vibration.wLeftMotorSpeed,
                       args->vibration.wRightMotorSpeed);
    return (void*)(uptr)1;
}

static void* enable_main(void* p) {
    bool enabled = (uptr)p != 0;
    bool previous = __atomic_exchange_n(&g_xinput_enabled, enabled, __ATOMIC_ACQ_REL);
    if (previous != enabled) {
        for (u32 slot = 0; slot < kGamepadMaxSlots; slot++) {
            GamepadSnapshot snapshot;
            if (gamepad_get_snapshot(slot, &snapshot)) {
                gamepad_rumble(slot,
                               enabled ? g_last_vibration[slot].wLeftMotorSpeed : 0,
                               enabled ? g_last_vibration[slot].wRightMotorSpeed : 0);
                xinput_gamepad_update(slot, &snapshot);
            }
        }
    }
    return nullptr;
}

static u32 xinput_get_state_impl(u32 index, XINPUT_STATE* state, bool include_guide) {
    if (!state)
        return ERROR_INVALID_PARAMETER;
    if (index >= kGamepadMaxSlots)
        return ERROR_DEVICE_NOT_CONNECTED;
    mew4g_mutex_lock(&g_state_lock);
    GamepadSnapshot s;
    bool connected = gamepad_get_snapshot(index, &s);
    if (!g_have_logged_connected[index] || connected != g_last_logged_connected[index]) {
        g_have_logged_connected[index] = true;
        g_last_logged_connected[index] = connected;
        LOG_INFO("xinput: slot %u %s", index, connected ? "connected" : "disconnected");
    }
    if (!connected) {
        g_have_reported_gamepad[index] = false;
        mew4g_mutex_unlock(&g_state_lock);
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    XINPUT_GAMEPAD reported = {};
    if (__atomic_load_n(&g_xinput_enabled, __ATOMIC_ACQUIRE)) {
        reported.wButtons = include_guide ? s.buttons : (u16)(s.buttons & ~0x0400u);
        reported.bLeftTrigger = s.left_trigger;
        reported.bRightTrigger = s.right_trigger;
        reported.sThumbLX = s.lx;
        reported.sThumbLY = s.ly;
        reported.sThumbRX = s.rx;
        reported.sThumbRY = s.ry;
    }
    if (!g_have_reported_gamepad[index]) {
        g_reported_packet[index] = s.packet;
        g_have_reported_gamepad[index] = true;
    } else if (memcmp(&reported, &g_reported_gamepad[index], sizeof(reported)) != 0) {
        ++g_reported_packet[index];
    }
    g_reported_gamepad[index] = reported;
    state->dwPacketNumber = g_reported_packet[index];
    state->Gamepad = reported;
    mew4g_mutex_unlock(&g_state_lock);
    return 0;
}

extern "C" {

u32 MEW4GAPI XInputGetState(u32 index, XINPUT_STATE* state) {
    return xinput_get_state_impl(index, state, false);
}

u32 MEW4GAPI XInputSetState(u32 index, XINPUT_VIBRATION* vibration) {
    if (!vibration)
        return ERROR_INVALID_PARAMETER;
    if (index >= kGamepadMaxSlots)
        return ERROR_DEVICE_NOT_CONNECTED;
    if (!snapshot_connected(index))
        return ERROR_DEVICE_NOT_CONNECTED;
    VibrationArgs args = {index, *vibration};
    void* r;
    if (ui_bridge_is_main_thread())
        r = set_vibration_main(&args);
    else
        r = ui_bridge_call(set_vibration_main, &args);
    return r ? 0 : ERROR_DEVICE_NOT_CONNECTED;
}

u32 MEW4GAPI XInputGetCapabilities(u32 index, u32 flags, XINPUT_CAPABILITIES* caps) {
    (void)flags;
    if (!caps)
        return ERROR_INVALID_PARAMETER;
    if (index >= kGamepadMaxSlots || !snapshot_connected(index))
        return ERROR_DEVICE_NOT_CONNECTED;
    memset(caps, 0, sizeof(*caps));
    caps->Type = 1;    // XINPUT_DEVTYPE_GAMEPAD
    caps->SubType = 1; // XINPUT_DEVSUBTYPE_GAMEPAD
    caps->Gamepad.wButtons = 0xf3ff;
    caps->Gamepad.bLeftTrigger = 255;
    caps->Gamepad.bRightTrigger = 255;
    caps->Gamepad.sThumbLX = (i16)0xffff;
    caps->Gamepad.sThumbLY = (i16)0xffff;
    caps->Gamepad.sThumbRX = (i16)0xffff;
    caps->Gamepad.sThumbRY = (i16)0xffff;
    caps->Vibration.wLeftMotorSpeed = 65535;
    caps->Vibration.wRightMotorSpeed = 65535;
    return 0;
}

void MEW4GAPI XInputEnable(BOOL enable) {
    void* arg = (void*)(uptr)(enable != 0);
    if (ui_bridge_is_main_thread())
        enable_main(arg);
    else
        ui_bridge_call(enable_main, arg);
}

u32 MEW4GAPI XInputGetBatteryInformation(u32 index, u8 type,
                                       XINPUT_BATTERY_INFORMATION* battery) {
    (void)type;
    if (!battery)
        return ERROR_INVALID_PARAMETER;
    if (index >= kGamepadMaxSlots || !snapshot_connected(index))
        return ERROR_DEVICE_NOT_CONNECTED;
    battery->BatteryType = 1; // BATTERY_TYPE_WIRED
    battery->BatteryLevel = 3; // BATTERY_LEVEL_FULL (level is undefined for wired devices)
    return 0;
}

u32 MEW4GAPI XInputGetKeystroke(u32 index, u32 flags, XINPUT_KEYSTROKE* keystroke) {
    (void)flags;
    if (!keystroke)
        return ERROR_INVALID_PARAMETER;
    bool any_user = index == 0xffu;
    if (any_user) {
        bool any_connected = false;
        for (u32 slot = 0; slot < kGamepadMaxSlots; slot++) {
            if (snapshot_connected(slot)) {
                any_connected = true;
                break;
            }
        }
        if (!any_connected)
            return ERROR_DEVICE_NOT_CONNECTED;
    } else if (index >= kGamepadMaxSlots || !snapshot_connected(index)) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    mew4g_mutex_lock(&g_key_lock);
    if (!g_key_count) {
        mew4g_mutex_unlock(&g_key_lock);
        return 1168; // ERROR_EMPTY
    }
    if (any_user) {
        *keystroke = g_key_queue[g_key_head];
        g_key_head = (g_key_head + 1) % ARRAY_SIZE(g_key_queue);
        --g_key_count;
        mew4g_mutex_unlock(&g_key_lock);
        return 0;
    }
    for (u32 i = 0; i < g_key_count; i++) {
        u32 idx = (g_key_head + i) % ARRAY_SIZE(g_key_queue);
        if (g_key_queue[idx].UserIndex == (u8)index) {
            *keystroke = g_key_queue[idx];
            // Shift subsequent items down by one to preserve FIFO order.
            for (u32 j = i; j + 1 < g_key_count; j++) {
                u32 cur = (g_key_head + j) % ARRAY_SIZE(g_key_queue);
                u32 nxt = (g_key_head + j + 1) % ARRAY_SIZE(g_key_queue);
                g_key_queue[cur] = g_key_queue[nxt];
            }
            --g_key_count;
            mew4g_mutex_unlock(&g_key_lock);
            return 0;
        }
    }
    mew4g_mutex_unlock(&g_key_lock);
    return 1168; // ERROR_EMPTY
}

u32 MEW4GAPI XInputGetStateEx(u32 index, XINPUT_STATE* state) {
    // Undocumented ordinal-100 variant used by many games (exposes
    // XINPUT_GAMEPAD_GUIDE = 0x0400 in wButtons).
    return xinput_get_state_impl(index, state, true);
}

extern "C" u32 MEW4GAPI XInputGetDSoundAudioDeviceGuids(u32 index, GUID* render,
                                                     GUID* capture) {
    if (index >= kGamepadMaxSlots)
        return 160; // ERROR_BAD_ARGUMENTS
    GamepadSnapshot gp;
    if (!gamepad_get_snapshot(index, &gp))
        return ERROR_DEVICE_NOT_CONNECTED;
    if (render) memset(render, 0, sizeof(*render));
    if (capture) memset(capture, 0, sizeof(*capture));
    return 0;
}

extern "C" u32 MEW4GAPI XInputGetAudioDeviceIds(u32 index, u16* render_id,
                                             u32* render_count, u16* capture_id,
                                             u32* capture_count) {
    if (index >= kGamepadMaxSlots)
        return 160; // ERROR_BAD_ARGUMENTS
    GamepadSnapshot gp;
    if (!gamepad_get_snapshot(index, &gp))
        return ERROR_DEVICE_NOT_CONNECTED;
    if ((render_id && render_count && *render_count == 0) ||
        (capture_id && capture_count && *capture_count == 0)) {
        if (render_count) *render_count = 1;
        if (capture_count) *capture_count = 1;
        return 122; // ERROR_INSUFFICIENT_BUFFER
    }
    if (render_id && render_count && *render_count)
        render_id[0] = 0;
    if (capture_id && capture_count && *capture_count)
        capture_id[0] = 0;
    if (render_count) *render_count = 1;
    if (capture_count) *capture_count = 1;
    return 0;
}

} // extern "C"

static const ModuleExport g_xinput_exports[] = {
    {"XInputGetState", 0, (void*)(uptr)&XInputGetState, nullptr},
    {"XInputSetState", 0, (void*)(uptr)&XInputSetState, nullptr},
    {"XInputGetCapabilities", 0, (void*)(uptr)&XInputGetCapabilities, nullptr},
    {"XInputEnable", 0, (void*)(uptr)&XInputEnable, nullptr},
    {"XInputGetBatteryInformation", 0, (void*)(uptr)&XInputGetBatteryInformation, nullptr},
    {"XInputGetKeystroke", 0, (void*)(uptr)&XInputGetKeystroke, nullptr},
    {"XInputGetStateEx", 0, (void*)(uptr)&XInputGetStateEx, nullptr},
    {"XInputGetDSoundAudioDeviceGuids", 0, (void*)(uptr)&XInputGetDSoundAudioDeviceGuids, nullptr},
    {"XInputGetAudioDeviceIds", 0, (void*)(uptr)&XInputGetAudioDeviceIds, nullptr},
};

static const ModuleExport g_xinput910_exports[] = {
    {"XInputGetState", 0, (void*)(uptr)&XInputGetState, nullptr},
    {"XInputSetState", 0, (void*)(uptr)&XInputSetState, nullptr},
    {"XInputGetCapabilities", 0, (void*)(uptr)&XInputGetCapabilities, nullptr},
};

static const ModuleOrdinal g_xinput13_ordinals[] = {
    {2, "XInputGetState"},
    {3, "XInputSetState"},
    {4, "XInputGetCapabilities"},
    {5, "XInputEnable"},
    {7, "XInputGetBatteryInformation"},
    {8, "XInputGetKeystroke"},
    {100, "XInputGetStateEx"},
};

static const ModuleOrdinal g_xinput14_ordinals[] = {
    {2, "XInputGetState"},
    {3, "XInputSetState"},
    {4, "XInputGetCapabilities"},
    {5, "XInputEnable"},
    {6, "XInputGetBatteryInformation"},
    {7, "XInputGetKeystroke"},
    {100, "XInputGetStateEx"},
};

static const ModuleOrdinal g_xinput910_ordinals[] = {
    {2, "XInputGetCapabilities"},
    {4, "XInputGetState"},
    {5, "XInputSetState"},
};

static void xinput_install(const char* name, const ModuleExport* exports, u32 export_count,
                           const ModuleOrdinal* ordinals, u32 ordinal_count) {
    Module* m = module_find(name);
    if (!m)
        m = module_register_builtin(name, exports, export_count, 2, nullptr);
    if (!m)
        return;
    for (u32 i = 0; i < export_count; i++) {
        if (!module_set_export_fn(m, exports[i].name, exports[i].fn))
            module_add_export(m, exports[i].name, exports[i].fn);
    }
    module_install_ordinals(m, ordinals, ordinal_count);
}

void xinput_init(void) {
    xinput_install("xinput1_3.dll", g_xinput_exports, (u32)ARRAY_SIZE(g_xinput_exports),
                   g_xinput13_ordinals, (u32)ARRAY_SIZE(g_xinput13_ordinals));
    xinput_install("xinput1_4.dll", g_xinput_exports, (u32)ARRAY_SIZE(g_xinput_exports),
                   g_xinput14_ordinals, (u32)ARRAY_SIZE(g_xinput14_ordinals));
    xinput_install("xinput9_1_0.dll", g_xinput910_exports, (u32)ARRAY_SIZE(g_xinput910_exports),
                   g_xinput910_ordinals, (u32)ARRAY_SIZE(g_xinput910_ordinals));
    LOG_DEBUG("xinput: installed xinput1_3/1_4/9_1_0 exports");
}
