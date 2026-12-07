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

static GamepadSnapshot snapshot = {};
static TestVibration rumble = {};
static int rumble_calls;
static u64 now_ms;
u64 time_get_tick_count64() { return now_ms; }

bool gamepad_get_snapshot(GamepadSnapshot* out) { *out = snapshot; return snapshot.connected; }
bool gamepad_rumble(u16 left, u16 right) {
    rumble = {left, right};
    ++rumble_calls;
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
    snapshot.connected = true;
    snapshot.packet = 7;
    snapshot.buttons = 0x1000;
    snapshot.lx = 42;
    CHECK(XInputGetState(0, &state) == 0 && state.gamepad.buttons == 0x1000 && state.gamepad.lx == 42);
    CHECK(XInputGetBatteryInformation(0, 0, &battery) == 0 && battery.type == 1 && battery.level <= 3);
    xinput_gamepad_update(&snapshot);
    snapshot.buttons = 0;
    xinput_gamepad_update(&snapshot);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.key == 0x5800 && key.flags == 1);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 0 && key.key == 0x5800 && key.flags == 2);
    CHECK(XInputGetKeystroke(0xff, 0, &key) == 1168);
    snapshot.buttons = 0x1000;
    xinput_gamepad_update(&snapshot);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.flags == 1);
    now_ms = 500;
    xinput_gamepad_update(&snapshot);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.flags == 5);
    snapshot.lx = 10000; snapshot.ly = 10000;
    xinput_gamepad_update(&snapshot);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.key == 0x5825 && key.flags == 1);
    snapshot.lx = 42; snapshot.ly = 0;
    xinput_gamepad_update(&snapshot);
    CHECK(XInputGetKeystroke(0, 0, &key) == 0 && key.key == 0x5825 && key.flags == 2);
    CHECK(XInputGetKeystroke(1, 0, &key) == 1167);
    CHECK(XInputSetState(0, &vibration) == 0 && rumble.left == 123 && rumble.right == 456);
    u32 enabled_packet = state.packet;
    XInputEnable(FALSE_);
    CHECK(rumble.left == 0 && rumble.right == 0);
    CHECK(XInputGetState(0, &state) == 0 && !state.gamepad.buttons && !state.gamepad.lx);
    CHECK(state.packet != enabled_packet);
    u32 disabled_packet = state.packet;
    snapshot.packet++;
    snapshot.buttons = 0x2000;
    CHECK(XInputGetState(0, &state) == 0 && state.packet == disabled_packet);
    GamepadSnapshot shared = {};
    CHECK(gamepad_get_snapshot(&shared) && shared.buttons == 0x2000);
    vibration = {789, 321};
    int calls = rumble_calls;
    CHECK(XInputSetState(0, &vibration) == 0 && rumble_calls == calls);
    XInputEnable(TRUE_);
    CHECK(rumble.left == 789 && rumble.right == 321);
    CHECK(XInputGetState(0, &state) == 0 && state.gamepad.buttons == 0x2000 && state.gamepad.lx == 42);
    CHECK(state.packet != disabled_packet);
    u32 restored_packet = state.packet;
    CHECK(XInputGetState(0, &state) == 0 && state.packet == restored_packet);
    puts("xinput ok");
    return 0;
}
