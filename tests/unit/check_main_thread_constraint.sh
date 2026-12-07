#!/bin/sh
set -e
cd "$(dirname "$0")/../.."
fail=0
# SDL must never be referenced from the Win32 implementation modules; only the
# bridge and user32's main-thread callbacks may touch it.
if grep -R "SDL_" -n src/win32 2>/dev/null | grep -v 'src/win32/user32/' >/tmp/mew4g_sdl_check.$$; then
    cat /tmp/mew4g_sdl_check.$$
    fail=1
fi
rm -f /tmp/mew4g_sdl_check.$$
# XInput is a guest-callable module and must be SDL-free.
if grep -q "SDL" src/win32/xinput.cpp; then
    echo "xinput.cpp must not reference SDL"
    fail=1
fi
# The SDL gamepad backend must self-check main-thread affinity.
for fn in gamepad_update gamepad_rumble gamepad_open_controller; do
    if ! grep -q "ui_bridge_assert_main_thread(\"$fn\")" src/bridge/gamepad.cpp; then
        echo "gamepad $fn is missing the main-thread assertion"
        fail=1
    fi
done
# Message-box, show/hide, and GL proc-address calls live in the bridge and
# assert affinity there (driver/portal callbacks can be thread-sensitive).
for fn in ui_bridge_show_window ui_bridge_message_box ui_bridge_create_window \
          ui_bridge_destroy_window ui_bridge_set_window_position \
          ui_bridge_set_window_size ui_bridge_set_window_title ui_bridge_window_id; do
    if ! grep -q "ui_bridge_assert_main_thread(\"$fn\")" src/bridge/ui_bridge.cpp; then
        echo "$fn is missing the main-thread assertion"
        fail=1
    fi
done
if ! grep -q 'ui_bridge_assert_main_thread("sdl_gl_getprocaddress")' src/bridge/gl_context.cpp; then
    echo "sdl_gl_getprocaddress is missing the main-thread assertion"
    fail=1
fi
for sym in SDL_ShowSimpleMessageBox SDL_ShowWindow SDL_HideWindow SDL_GL_GetProcAddress \
           SDL_CreateWindow SDL_DestroyWindow SDL_SetWindowPosition \
           SDL_SetWindowSize SDL_SetWindowTitle SDL_GetWindowID; do
    if grep -Rq "$sym" src/win32; then
        echo "$sym must be called through the bridge, not src/win32"
        fail=1
    fi
done
if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "main-thread constraint ok"
