#pragma once

#include "core/common.h"

void user32_init(void);
// Release software (GDI) windows whose owning guest thread has exited. Called
// on the main thread after every UI pump (see user32.cpp).
void user32_release_pending_windows(void);
// Destroy SDL windows deferred until runtime shutdown (3D windows kept alive
// for DXVK device teardown, see user32.cpp).
void user32_release_orphaned_windows(void);
// Destroy the windows owned by the calling guest thread (Windows does this
// automatically when a thread terminates).
extern "C" void user32_detach_thread(void);
void user32_on_sdl_event(void* sdl_event);
void user32_pump_timers(void);
int user32_next_timer_ms(int fallback_ms);

bool user32_get_backbuffer(u32 hwnd, void** pixels, i32* w, i32* h);
// Blit a GDI-painted window's back buffer to its window surface (no-op for
// windows that are painted by a 3D swap chain).
void user32_present_gdi_window(u32 hwnd);
void user32_snapshot_dik(u8 out[256]);
// Display name for a keyboard scan code (DirectInput DIPROP_KEYNAME and
// GetKeyNameText use the same names). Generated names are written to `tmp`.
const char* user32_key_name_from_scan(u32 scan, char* tmp, usize cap);
void user32_get_mouse(i32* x, i32* y, u8 buttons[5]);
// Relative motion accumulated since the last call (DInput mouse axes). dz is
// the DIMOUSESTATE wheel axis in multiples of WHEEL_DELTA.
void user32_take_mouse_delta(i32* dx, i32* dy, i32* dz, u8 buttons[5]);
bool user32_mouse_is_relative(void);
void user32_set_mouse_relative(bool relative);
// Set once the guest creates the DirectInput mouse device; only then is SDL
// mouse motion queued as DIDEVICEOBJECTDATA axis events.
void user32_set_dinput_mouse(bool active);
void user32_set_dinput_mouse_exclusive(bool exclusive);
// Record that the guest created a DirectInput mouse. Device-relative input is
// enabled only while the guest keeps the Windows cursor hidden; callers should
// invoke this again on Acquire.
void user32_begin_relative_mouse(void);
// Buffered DInput events (DIDEVICEOBJECTDATA), pushed from SDL input. Each
// acquired DirectInput device keeps its own queue, so this only forwards the
// transition (see dinput8_queue_event).
// kind: 1 = keyboard, 2 = mouse. `time` is the tick count of the input event
// itself (SDL's event timestamp), so GetDeviceData can report when a key was
// pressed rather than when the guest read it.
void user32_push_input_event(u32 kind, u32 ofs, u32 data, u32 time);
bool user32_register_internal_class(const char* name, u32 wndproc);
void* user32_get_sdl_window(u32 hwnd);
// Requested fullscreen resolution (the guest's CDS_FULLSCREEN mode). The
// monitor is left at its desktop mode. The GL present path prefers the guest
// client size and falls back to this. False when the guest is not fullscreen.
bool user32_active_display_mode(i32* w, i32* h);
// Guest client size of the window behind an SDL window. This is the area the
// guest swap chain presents into (WineD3D derives its back buffer and present
// rectangle from it), which while a display mode is active is the mode size,
// not the pre-fullscreen window size. False when the SDL window does not belong
// to a guest window.
bool user32_window_client_size(void* sdl, i32* w, i32* h);
