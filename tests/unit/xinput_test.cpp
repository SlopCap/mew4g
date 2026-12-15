#include "win32/win32.h"
#include "win32/xinput.h"
#include "bridge/gamepad.h"
#include "bridge/ui_bridge.h"
#include "core/log.h"
#include "module/module.h"

#include <stdio.h>

struct TestGamepad {
    u16 buttons;
    u8 left_trigger, right_trigger;
    i16 lx, ly, rx, ry;
};
struct TestState { u32 packet; TestGamepad gamepad; };
struct TestVibration { u16 left, right; };
struct TestKeystroke { u16 key, unicode, flags; u8 user, hid; };
struct TestBattery { u8 type, level; };

extern "C" u32 MEW4GAPI XInputGetState(u32, TestState*);
extern "C" u32 MEW4GAPI XInputSetState(u32, TestVibration*);
extern "C" u32 MEW4GAPI XInputGetKeystroke(u32, u32, TestKeystroke*);
extern "C" u32 MEW4GAPI XInputGetBatteryInformation(u32, u8, TestBattery*);
extern "C" void MEW4GAPI XInputEnable(BOOL);

static GamepadSnapshot snapshots[kGamepadMaxSlots] = {};
static TestVibration rumbles[kGamepadMaxSlots] = {};
static int rumble_calls[kGamepadMaxSlots] = {};
static u64 now_ms;
u64 time_get_tick_count64() { return now_ms; }

bool gamepad_get_snapshot(u32 slot, GamepadSnapshot* out) {
    if (slot >= kGamepadMaxSlots) {
        if (out)
            *out = {};
        return false;
    }
    if (out)
        *out = snapshots[slot];
    return snapshots[slot].connected;
}

bool gamepad_rumble(u32 slot, u16 left, u16 right) {
    if (slot >= kGamepadMaxSlots)
        return false;
    rumbles[slot] = {left, right};
    ++rumble_calls[slot];
    return true;
}

bool ui_bridge_is_main_thread() { return true; }
void* ui_bridge_call(void* (*fn)(void*), void* arg) { return fn(arg); }
void log_printf(LogLevel, const char*, ...) {}
Module* module_find(const char*) { return nullptr; }
Module* module_register_builtin(const char*, const ModuleExport*, u32, u16, void*) { return nullptr; }
bool module_set_export_fn(Module*, const char*, void*) { return false; }
bool module_add_export(Module*, const char*, void*) { return false; }
void module_install_ordinals(Module*, const ModuleOrdinal*, u32) {}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "xinput check failed at line %d\n", __LINE__); return 1; } } while (0)

int main() {
    TestState state = {};
    TestKeystroke key = {};
    TestBattery battery = {};
    TestVibration vibration = {123, 456};
    CHECK(XInputGetState(0, &state) == 1167);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 1167);

    // Slot 0 single-pad basics
    snapshots[0].connected = true;
    snapshots[0].packet = 7;
    snapshots[0].buttons = 0x1000;
    snapshots[0].lx = 42;
    CHECK(XInputGetState(0, &state) == 0 && state.gamepad.buttons == 0x1000 && state.gamepad.lx == 42);
    CHECK(XInputGetBatteryInformation(0, 0, &battery) == 0 && battery.type == 1 && battery.level <= 3);
    xinput_gamepad_update(0, &snapshots[0]);
    snapshots[0].buttons = 0;
    xinput_gamepad_update(0, &snapshots[0]);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.user == 0 && key.key == 0x5800 && key.flags == 1);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.user == 0 && key.key == 0x5800 && key.flags == 2);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 1168);
    snapshots[0].buttons = 0x1000;
    xinput_gamepad_update(0, &snapshots[0]);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.user == 0 && key.flags == 1);
    now_ms = 500;
    xinput_gamepad_update(0, &snapshots[0]);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.user == 0 && key.flags == 5);
    snapshots[0].lx = 10000; snapshots[0].ly = 10000;
    xinput_gamepad_update(0, &snapshots[0]);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.key == 0x5825 && key.flags == 1);
    snapshots[0].lx = 42; snapshots[0].ly = 0;
    xinput_gamepad_update(0, &snapshots[0]);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.key == 0x5825 && key.flags == 2);
    CHECK(XInputGetKeystroke(1, 0, &key) == 1167);
    CHECK(XInputSetState(0, &vibration) == 0 && rumbles[0].left == 123 && rumbles[0].right == 456);
    u32 enabled_packet = state.packet;
    XInputEnable(FALSE_);
    CHECK(rumbles[0].left == 0 && rumbles[0].right == 0);
    CHECK(XInputGetState(0, &state) == 0 && !state.gamepad.buttons && !state.gamepad.lx);
    CHECK(state.packet != enabled_packet);
    u32 disabled_packet = state.packet;
    snapshots[0].packet++;
    snapshots[0].buttons = 0x2000;
    CHECK(XInputGetState(0, &state) == 0 && state.packet == disabled_packet);
    GamepadSnapshot shared = {};
    CHECK(gamepad_get_snapshot(0, &shared) && shared.buttons == 0x2000);
    vibration = {789, 321};
    int calls = rumble_calls[0];
    CHECK(XInputSetState(0, &vibration) == 0 && rumble_calls[0] == calls);
    XInputEnable(TRUE_);
    CHECK(rumbles[0].left == 789 && rumbles[0].right == 321);
    CHECK(XInputGetState(0, &state) == 0 && state.gamepad.buttons == 0x2000 && state.gamepad.lx == 42);
    CHECK(state.packet != disabled_packet);
    u32 restored_packet = state.packet;
    CHECK(XInputGetState(0, &state) == 0 && state.packet == restored_packet);

    // Drain any keystrokes from the enable transition on slot 0
    while (XInputGetKeystroke(0xff, 0, &key) == 0) {}

    // Multi-slot tests: connect slots 1 and 3 alongside slot 0
    snapshots[1].connected = true;
    snapshots[1].packet = 1;
    snapshots[1].buttons = 0x4000; // X
    snapshots[1].rx = -1234;
    snapshots[3].connected = true;
    snapshots[3].packet = 1;
    snapshots[3].buttons = 0x8000; // Y
    snapshots[3].ry = 5678;

    CHECK(XInputGetState(1, &state) == 0 && state.gamepad.buttons == 0x4000 && state.gamepad.rx == -1234);
    CHECK(XInputGetState(2, &state) == 1167);
    CHECK(XInputGetState(3, &state) == 0 && state.gamepad.buttons == 0x8000 && state.gamepad.ry == 5678);
    CHECK(XInputGetState(4, &state) == 1167);

    // Independent per-slot vibration
    TestVibration vib1 = {111, 222};
    TestVibration vib3 = {333, 444};
    CHECK(XInputSetState(1, &vib1) == 0 && rumbles[1].left == 111 && rumbles[1].right == 222);
    CHECK(XInputSetState(3, &vib3) == 0 && rumbles[3].left == 333 && rumbles[3].right == 444);
    CHECK(rumbles[0].left == 789 && rumbles[0].right == 321);

    // Per-slot keystroke filtering and FIFO ordering
    xinput_gamepad_update(1, &snapshots[1]); // slot 1 presses X (0x5802)
    xinput_gamepad_update(3, &snapshots[3]); // slot 3 presses Y (0x5803)
    snapshots[1].buttons = 0;
    xinput_gamepad_update(1, &snapshots[1]); // slot 1 releases X

    // Pulling for slot 3 skips slot 1's queued keystrokes without dropping them
    CHECK(XInputGetKeystroke(3, 0, &key) == 0 && key.user == 3 && key.key == 0x5803 && key.flags == 1);
    CHECK(XInputGetKeystroke(3, 0, &key) == 1168);
    CHECK(XInputGetKeystroke(1, 0, &key) == 0 && key.user == 1 && key.key == 0x5802 && key.flags == 1);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.user == 1 && key.key == 0x5802 && key.flags == 2);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 1168);

    // Disconnect purges only the disconnected slot's keystrokes and clears its saved vibration
    snapshots[1].buttons = 0x1000; // A
    xinput_gamepad_update(1, &snapshots[1]);
    snapshots[3].buttons = 0; // release Y
    xinput_gamepad_update(3, &snapshots[3]);
    snapshots[1] = {}; // disconnect slot 1
    xinput_gamepad_update(1, &snapshots[1]);
    CHECK(XInputGetKeystroke(1, 0, &key) == 1167);
    // Slot 3's keystroke must still be intact
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.user == 3 && key.key == 0x5803 && key.flags == 2);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 1168);

    // Reconnecting slot 1 after disconnect must not replay stale vibration on XInputEnable toggle
    snapshots[1].connected = true;
    snapshots[1].packet = 2;
    xinput_gamepad_update(1, &snapshots[1]);
    XInputEnable(FALSE_);
    CHECK(rumbles[1].left == 0 && rumbles[1].right == 0);
    CHECK(rumbles[3].left == 0 && rumbles[3].right == 0);
    XInputEnable(TRUE_);
    CHECK(rumbles[1].left == 0 && rumbles[1].right == 0);
    CHECK(rumbles[3].left == 333 && rumbles[3].right == 444);

    puts("xinput ok");
    return 0;
}
