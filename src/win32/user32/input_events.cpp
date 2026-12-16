#include "internal.h"


u32 mouse_message_keys(void) {
    mew4g_mutex_lock(&g_input_lock);
    u32 keys = 0;
    if (g_mouse_buttons[0])
        keys |= 0x0001; // MK_LBUTTON
    if (g_mouse_buttons[1])
        keys |= 0x0002; // MK_RBUTTON
    // Either side of a modifier counts, even if the generic slot is stale.
    if (g_key_down[0x10] || g_key_down[0xA0] || g_key_down[0xA1])
        keys |= 0x0004; // MK_SHIFT
    if (g_key_down[0x11] || g_key_down[0xA2] || g_key_down[0xA3])
        keys |= 0x0008; // MK_CONTROL
    if (g_mouse_buttons[2])
        keys |= 0x0010; // MK_MBUTTON
    if (g_mouse_buttons[3])
        keys |= 0x0020; // MK_XBUTTON1
    if (g_mouse_buttons[4])
        keys |= 0x0040; // MK_XBUTTON2
    mew4g_mutex_unlock(&g_input_lock);
    return keys;
}

static u32 vk_from_scan(u32 scan);

// Windows routes mouse input to the window that owns the capture; SDL always
// reports the window under the pointer. Games that call SetCapture (drag
// selection, mouselook on a hidden cursor) would otherwise stop receiving
// motion the moment the pointer leaves their window.
static Window* mouse_target(u32 sdl_id) {
    u32 capture = (u32)g_capture_hwnd;
    if (capture) {
        Window* c = window_from_handle(capture);
        if (c)
            return c;
    }
    Window* w = sdl_id ? find_window_by_id(sdl_id) : nullptr;
    if (!w)
        w = window_from_handle(g_focus_hwnd);
    return w;
}

// WM_MOUSEWHEEL is delivered to the window with keyboard focus (a game that
// hides the cursor and captures the mouse still expects the wheel there), and
// SDL can report a zero window id while the pointer is outside every window.
static Window* wheel_target(u32 sdl_id) {
    Window* w = window_from_handle(g_focus_hwnd);
    if (w)
        return w;
    return sdl_id ? find_window_by_id(sdl_id) : nullptr;
}

// Release every key the guest still believes is held. SDL does not deliver a
// key-up for a key released while another window holds the keyboard, so an
// Alt+Tab with W held would otherwise leave the guest running forward
// forever. Release Raw Input and DirectInput independently of the guest's
// message pump, and also send legacy key-up messages.
static void release_posted_keys(u32 hwnd) {
    u8 keys[256];
    u8 buttons[5];
    mew4g_mutex_lock(&g_input_lock);
    memcpy(keys, g_dik_posted, sizeof(keys));
    memcpy(buttons, g_mouse_buttons, sizeof(buttons));
    memset(g_dik_posted, 0, sizeof(g_dik_posted));
    memset(g_key_posted, 0, sizeof(g_key_posted));
    memset(g_key_down, 0, sizeof(g_key_down));
    memset(g_key_queue, 0, sizeof(g_key_queue));
    memset(g_dik_state, 0, sizeof(g_dik_state));
    memset(g_mouse_buttons, 0, sizeof(g_mouse_buttons));
    g_mouse_dx = g_mouse_dy = g_mouse_wheel_pending = 0;
    g_mouse_dx_acc = g_mouse_dy_acc = 0;
    mew4g_mutex_unlock(&g_input_lock);
    for (u32 dik = 0; dik < 256; dik++) {
        if (!keys[dik])
            continue;
        u32 vk = vk_from_scan(dik);
        if (!vk || !hwnd)
            continue;
        raw_emit_key(vk, (u8)dik, false);
        user32_push_input_event(1, dik, 0, (u32)time_get_tick_count64());
        u32 lp = 1u | ((dik & 0x7f) << 16) | (1u << 30) | (1u << 31);
        if (dik & 0x80)
            lp |= 1u << 24;
        // The state was already released above; a guest that asked for
        // RIDEV_NOLEGACY never saw the key go down through the queue.
        if (!raw_legacy_suppressed(kRawKeyboard))
            post_message(hwnd, vk == 0x12 ? WM_SYSKEYUP : WM_KEYUP, vk, lp);
    }
    static const u16 releases[5] = {0x0002, 0x0008, 0x0020, 0x0080, 0x0200};
    for (u32 i = 0; i < 5; i++) {
        if (!buttons[i])
            continue;
        raw_emit_mouse_button(releases[i]);
        user32_push_input_event(2, 12 + i, 0, (u32)time_get_tick_count64());
    }
}

// Stamps every message posted while an SDL event is being handled with that
// event's own timestamp. Keyboard messages go through this too, so the
// keyboard and mouse messages are timed by when the transition happened.

static void restore_iconic_window(Window* w) {
    if (!w)
        return;
    bool was_iconic = false;
    i32 rw = 0, rh = 0;
    mew4g_mutex_lock(&g_window_lock);
    was_iconic = w->iconic;
    w->iconic = false;
    w->style &= ~0x20000000u; // WS_MINIMIZE
    rw = w->w;
    rh = w->h;
    mew4g_mutex_unlock(&g_window_lock);
    if (was_iconic)
        post_message(w->handle, WM_SIZE, 0 /* SIZE_RESTORED */,
                     (u32)((rh << 16) | (rw & 0xffff)));
}

void user32_on_sdl_event(void* evp) {
    SDL_Event* ev = (SDL_Event*)evp;
    EventMessageTime message_time(ev->common.timestamp);
    switch (ev->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        record_input_time(g_event_message_time);
        break;
    default:
        break;
    }
    // The scancode -> character table depends on the host layout, which can
    // change while the game is running.
    if (ev->type == SDL_EVENT_KEYMAP_CHANGED ||
        ev->type == SDL_EVENT_WINDOW_SHOWN ||
        ev->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
        layout_refresh();
    switch (ev->type) {
    case SDL_EVENT_QUIT:
        ws2_32_abort_pending();
        post_message(0, WM_QUIT, 0, 0);
        break;
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_MINIMIZED: {
        Window* w = find_window_by_id(ev->window.windowID);
        LOG_DEBUG("user32: SDL window %s id=%u",
                  ev->type == SDL_EVENT_WINDOW_HIDDEN ? "hidden" : "minimized",
                  ev->window.windowID);
        release_cursor_clip(w);
        break;
    }
    case SDL_EVENT_WINDOW_RESTORED: {
        Window* w = find_window_by_id(ev->window.windowID);
        if (w) {
            restore_iconic_window(w);
            apply_cursor_clip(w);
        }
        break;
    }
    case SDL_EVENT_WINDOW_SHOWN:
        apply_cursor_clip(find_window_by_id(ev->window.windowID));
        break;
    case SDL_EVENT_WINDOW_EXPOSED: {
        Window* w = find_window_by_id(ev->window.windowID);
        LOG_DEBUG("user32: SDL window exposed id=%u", ev->window.windowID);
        if (w && w->software && w->backbuffer)
            ui_bridge_present_pixels(w->sdl, w->backbuffer, w->back_w, w->back_h);
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_GAINED: {
        Window* w = find_window_by_id(ev->window.windowID);
        LOG_DEBUG("user32: SDL window focus gained id=%u", ev->window.windowID);
        // Windows sends these to the window procedure on activation. Engines
        // use them to mark the viewport active; UE3 only polls the joystick /
        // XInput state while the viewport is active, which is why the title
        // screen has to receive gamepad input through this path.
        if (w) {
            // ShowWindow(SW_MINIMIZE) tracks iconic state without minimizing
            // the SDL surface, so SDL_EVENT_WINDOW_RESTORED will not fire when
            // the user alt-tabs back. Clear iconic and post SIZE_RESTORED
            // before activation so IsIconic() sees a restored window.
            restore_iconic_window(w);
            g_focus_hwnd = w->handle;
            __atomic_store_n(&g_focus_lost, false, __ATOMIC_RELEASE);
            post_message(w->handle, WM_ACTIVATEAPP, 1, 0);
            post_message(w->handle, WM_ACTIVATE, 1, 0); // WA_ACTIVE
            post_message(w->handle, WM_SETFOCUS, 0, 0);
            // Text input follows keyboard focus: SDL re-applies it per focused
            // window, and those events are the guest's only text characters.
            if (w->sdl)
                ui_bridge_start_text_input(w->sdl);
            // Re-assert the barrier the focused window is entitled to.
            apply_cursor_clip(w);
        }
        // Relative mode is a property of the SDL window, and the engine sets
        // it once when it creates its DirectInput mouse. If the focused window
        // changes (new window, resolution switch, splash teardown), make sure
        // the window that now has focus is still in relative mode.
        if (w && __atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE) && w->sdl)
            ui_bridge_set_relative_mouse(w->sdl, true);
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST: {
        Window* w = find_window_by_id(ev->window.windowID);
        LOG_DEBUG("user32: SDL window focus lost id=%u", ev->window.windowID);
        if (w) {
            // No barrier outlives focus: a stale rect on an unfocused window
            // would trap the real cursor in a window the user cannot reach.
            release_cursor_clip(w);
            // A delayed loss for an older window must not release input held
            // in the newly focused window.
            if ((u32)g_focus_hwnd == w->handle)
                release_posted_keys(w->handle);
            g_focus_hwnd.clear_if(w->handle);
            if (!(u32)g_focus_hwnd)
                __atomic_store_n(&g_focus_lost, true, __ATOMIC_RELEASE);
            post_message(w->handle, WM_KILLFOCUS, 0, 0);
            // Desktop fullscreen never takes exclusive display ownership, so
            // omit WM_ACTIVATEAPP(0) (and WM_ACTIVATE(WA_INACTIVE) when
            // MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS is enabled) while fullscreen
            // to avoid triggering D3D9/D3D11 exclusive-fullscreen device loss /
            // SetFullscreenState(FALSE) / minimize / mode-restore churn on Alt-Tab.
            bool fs = window_fullscreen_active(w);
#if MEW4G_KEEP_FULLSCREEN_ON_FOCUS_LOSS
            if (!fs) {
                post_message(w->handle, WM_ACTIVATE, 0, 0); // WA_INACTIVE
                post_message(w->handle, WM_ACTIVATEAPP, 0, 0);
            }
#else
            post_message(w->handle, WM_ACTIVATE, 0, 0); // WA_INACTIVE
            if (!fs)
                post_message(w->handle, WM_ACTIVATEAPP, 0, 0);
#endif
        }
        break;
    }
    case SDL_EVENT_WINDOW_MOUSE_ENTER: {
        // Entry can occur with a stationary pointer, before any motion is
        // generated. Queue this once for the window's owning guest thread.
        Window* w = find_window_by_id(ev->window.windowID);
        if (w && !g_capture_hwnd)
            post_message(w->handle, WM_SETCURSOR, w->handle,
                         HTCLIENT | (WM_MOUSEMOVE << 16));
        break;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: {
        u32 leave = __atomic_exchange_n(&g_track_leave_hwnd, 0, __ATOMIC_ACQ_REL);
        if (leave)
            post_message(leave, WM_MOUSELEAVE, 0, 0);
        break;
    }
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
        Window* w = find_window_by_id(ev->window.windowID);
        if (w) {
            // Alt+F4 arrives here too; don't let shutdown stall on a dead
            // network connect.
            ws2_32_abort_pending();
            post_message(w->handle, WM_CLOSE, 0, 0);
        }
        break;
    }
    case SDL_EVENT_WINDOW_RESIZED: {
        Window* w = find_window_by_id(ev->window.windowID);
        if (!w)
            break;
        if (g_display_mode.active || w->fullscreen_sized || w->guest_fullscreen) {
            // Desktop fullscreen maps the guest's requested mode onto a
            // monitor-sized SDL window. The guest's logical client stays at the
            // display mode size (apply_display_mode_client_size): scaling to
            // the drawable is the GL present path's job, and forwarding the
            // monitor size would make engines resize their backbuffer (and
            // then the present would be cropped).
            LOG_DEBUG("user32: ignoring resize %dx%d while display mode %dx%d is active",
                      ev->window.data1, ev->window.data2, g_display_mode.w,
                      g_display_mode.h);
            break;
        }
        if (ev->window.data1 <= 0 || ev->window.data2 <= 0)
            break;
        mew4g_mutex_lock(&g_window_lock);
        bool unchanged = (w->w == ev->window.data1 && w->h == ev->window.data2);
        if (!unchanged) {
            w->w = ev->window.data1;
            w->h = ev->window.data2;
        }
        i32 new_w = w->w, new_h = w->h;
        mew4g_mutex_unlock(&g_window_lock);
        if (unchanged)
            break;
        sync_cursor_from_host(w);
        post_message(w->handle, WM_SIZE, 0,
                     (u32)((new_h << 16) | (new_w & 0xffff)));
        break;
    }
    case SDL_EVENT_WINDOW_MOVED: {
        Window* w = find_window_by_id(ev->window.windowID);
        if (!w || window_fullscreen_active(w))
            break;
        // The guest's virtual screen follows the real window: cursor position,
        // ClientToScreen and WM_* coordinates are all expressed in this space.
        mew4g_mutex_lock(&g_window_lock);
        w->x = ev->window.data1;
        w->y = ev->window.data2;
        mew4g_mutex_unlock(&g_window_lock);
        apply_cursor_clip(w);
        break;
    }
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
        // A compositor resize or DPI change changes the cursor transform even
        // when the guest's logical client size remains unchanged.
        Window* w = find_window_by_id(ev->window.windowID);
        if (w) {
            apply_cursor_clip(w);
            sync_cursor_from_host(w);
        }
        break;
    }
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        Window* w = find_window_by_id(ev->key.windowID);
        if (!w)
            break;
        u32 vk = vk_from_sdl(ev->key.key);
        // Resolve the physical key from the scancode first: it does not move
        // with the keyboard layout, so DirectInput sees the same DIK codes a
        // Windows build would report. Fall back to the keycode for keys SDL
        // only exposes logically.
        u8 dik = dik_from_scancode(ev->key.scancode);
        if (!dik)
            dik = dik_from_sdl(ev->key.key);
        // Shifted punctuation reports a layout-dependent keycode (SDLK_EXCLAIM
        // for Shift+1, etc.) and some physical keys have no keycode mapping at
        // all (ISO OEM102, ...). Fall back to the scancode-derived VK so those
        // keys still reach DirectInput/raw input and the legacy queue instead
        // of being dropped outright.
        if (!vk && dik)
            vk = vk_from_scan(dik);
        if (!vk && !dik) {
            LOG_DEBUG("user32: ignoring unmapped keycode %08x scancode %u", (u32)ev->key.key,
                      (u32)ev->key.scancode);
            break;
        }
        bool down = ev->type == SDL_EVENT_KEY_DOWN;
        // Check the physical key when it is known. LShift+RShift (and the
        // Ctrl/Alt pairs) share one virtual key, so a VK-only check treated
        // the second release as a stray event and left that key stuck down in
        // the DirectInput/raw-input state.
        mew4g_mutex_lock(&g_input_lock);
        bool was_down = dik ? g_dik_posted[dik] != 0
                            : (vk && vk < 256 && g_key_posted[vk]);
        mew4g_mutex_unlock(&g_input_lock);
        // Windows only sends WM_KEYUP for a key that is down (the keyboard
        // driver reports state transitions). SDL/X can surface a release
        // without a matching press - device hotplug, focus resync, or a
        // duplicated X event - and forwarding it would make the guest run its
        // OnRelease bindings a second time (for UE3 games that is e.g. a
        // PauseGame toggle, so the pause menu opens and closes at once).
        if (!down && !was_down) {
            LOG_DEBUG("user32: ignoring stray key up vk=%02x dik=%02x", vk, dik);
            break;
        }
        if (down && was_down && !ev->key.repeat)
            LOG_DEBUG("user32: duplicate key press vk=%02x", vk);
        // Raw Input reports key transitions only; the keyboard driver, not
        // the app, generates repeats from the make code. Forwarding SDL's
        // auto-repeat as extra WM_INPUT packets made raw-input games see a
        // fresh key press on every repeat.
        if (!ev->key.repeat && (vk || dik))
            raw_emit_key(vk, dik, down);
        u32 side_vk = vk_state_from_sdl(ev->key.key);
        if (!side_vk && dik)
            side_vk = side_vk_from_scan(dik);
        mew4g_mutex_lock(&g_input_lock);
        if (vk && vk < 256)
            g_key_posted[vk] = down ? 1 : 0;
        if (dik) {
            g_dik_posted[dik] = down ? 1 : 0;
            g_dik_state[dik] = down ? 0x80 : 0;
        }
        // Physical key state for GetAsyncKeyState. It is asynchronous on
        // Windows: updated by the driver whether or not the guest ever takes
        // the message out of its queue, so a polling-only game still sees the
        // key. The low bit reports the press edge since the last call.
        if (vk && vk < 256) {
            g_key_down[vk] = down ? 1 : 0;
            if (down && !was_down)
                g_key_pressed[vk] = 1;
        }
        if (side_vk) {
            g_key_down[side_vk] = down ? 1 : 0;
            if (down && !was_down) {
                g_key_pressed[side_vk] = 1;
                mark_generic_modifier_pressed(side_vk);
            }
            sync_generic_modifier(g_key_down, side_vk);
        }
        bool alt_down = g_key_down[0x12] || g_key_down[0xA4] || g_key_down[0xA5];
        mew4g_mutex_unlock(&g_input_lock);
        if (dik && !ev->key.repeat && was_down != down)
            user32_push_input_event(1, dik, down ? 0x80 : 0,
                                    sdl_event_tick(ev->common.timestamp));
        // GetKeyState/GetKeyboardState follow the message queue instead, and
        // are applied by pop_message when the guest retrieves this message
        // (see apply_queued_key_state). UE3's per-frame input update polls
        // GetKeyState for every virtual key in addition to handling
        // WM_KEYDOWN/WM_KEYUP, so applying the transition before the message
        // is retrieved makes the poll synthesise its own release for the same
        // physical key-up and the front-end sees Escape twice.
        // Windows puts the scan code in lParam bits 16-23. UE3 uses it to
        // tell LeftShift from RightShift (and Ctrl/Alt from their
        // side-specific virtual keys), so a zero lParam loses modifier keys.
        // Legacy WM_KEY* messages need a virtual key; DIK-only keys (no VK
        // mapping even after the scancode fallback) still update DirectInput,
        // raw input and GetAsyncKeyState above, they just have no legacy msg.
        if (vk) {
            u32 scan = dik ? (u32)(dik & 0x7f) : 0;
            u32 lp = 1u | (scan << 16);
            if (dik & 0x80)
                lp |= 1u << 24; // extended key
            if (!down)
                lp |= (1u << 30) | (1u << 31);
            else if (was_down)
                lp |= 1u << 30;
            bool is_alt = (vk == 0x12 || vk == 0xA4 || vk == 0xA5);
            if (alt_down)
                lp |= 0x20000000u; // KF_ALTDOWN
            u32 msg = down ? WM_KEYDOWN : WM_KEYUP;
            // VK_MENU, side-specific Alt keys, and keys pressed while Alt is held
            // generate the sys variants.
            if (is_alt || alt_down)
                msg = down ? WM_SYSKEYDOWN : WM_SYSKEYUP;
            KBDLLHOOKSTRUCT_ ll = {};
            ll.vkCode = vk;
            ll.scanCode = dik ? (dik & 0x7f) : (u32)(ev->key.scancode & 0xff);
            if (dik & 0x80)
                ll.flags |= 0x01; // LLKHF_EXTENDED
            if (is_alt || alt_down)
                ll.flags |= 0x20; // LLKHF_ALTDOWN
            if (!down)
                ll.flags |= 0x80; // LLKHF_UP
            ll.time = sdl_event_tick(ev->common.timestamp);
            // The hooks run on the guest thread that installed them, when it
            // next pumps its queue (see user32_drain_keyboard_hooks).
            user32_queue_keyboard_hook(WH_KEYBOARD_LL, msg, 0, &ll,
                                       w->owner_thread);
            user32_queue_keyboard_hook(WH_KEYBOARD, vk, lp, nullptr,
                                       w->owner_thread);
            if (raw_legacy_suppressed(kRawKeyboard)) {
                // RIDEV_NOLEGACY: the guest reads the keyboard from WM_INPUT only.
                // There is no key message to retrieve later, so move the queue
                // state now - GetKeyState/GetKeyboardState must keep tracking.
                MSG suppressed = {};
                suppressed.message = msg;
                suppressed.wParam = vk;
                suppressed.lParam = lp;
                apply_queued_key_state(suppressed);
            } else {
                post_message(w->handle, msg, vk, lp);
            }
        }
        break;
    }
    case SDL_EVENT_TEXT_INPUT: {
        Window* w = find_window_by_id(ev->text.windowID);
        if (!w)
            break;
        // WM_CHAR is a legacy keyboard message, so RIDEV_NOLEGACY suppresses
        // it too.
        if (raw_legacy_suppressed(kRawKeyboard))
            break;
        // This is the only path that turns keys into text characters: it has
        // the host layout, dead keys and IME composition behind it, and
        // TranslateMessage deliberately leaves printable keys alone. SDL gives
        // UTF-8; WM_CHAR carries a UTF-16 code unit. Posting the bytes
        // truncated to u8 turned every non-ASCII character into mojibake in
        // guest text fields.
        const u8* p = (const u8*)ev->text.text;
        for (u32 n = 0; *p && n < 32; n++) {
            u32 cp = *p++;
            if ((cp & 0xE0) == 0xC0 && p[0] && (p[0] & 0xC0) == 0x80) {
                cp = ((cp & 0x1F) << 6) | (*p++ & 0x3F);
            } else if ((cp & 0xF0) == 0xE0 && p[0] && p[1] &&
                       (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
                cp = ((cp & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F);
                p += 2;
            } else if ((cp & 0xF8) == 0xF0 && p[0] && p[1] && p[2] &&
                       (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80 &&
                       (p[2] & 0xC0) == 0x80) {
                cp = ((cp & 0x07) << 18) | ((p[0] & 0x3F) << 12) |
                     ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
                p += 3;
            }
            // Control characters belong to TranslateMessage: some backends
            // report Enter/Tab/Backspace as text too, and posting them here
            // would duplicate the character the key message produces.
            if (cp < 0x20 || cp == 0x7F)
                continue;
            if (!w->is_unicode) {
                i32 acp = cp <= 0xFFFF ? unicode::wide_to_codepage(1252, (u16)cp) : -1;
                post_message(w->handle, WM_CHAR, (u32)(acp >= 0 ? acp : '?'), 1);
            } else if (cp >= 0x10000) {
                cp -= 0x10000;
                post_message(w->handle, WM_CHAR, 0xD800 + (cp >> 10), 1);
                post_message(w->handle, WM_CHAR, 0xDC00 + (cp & 0x3FF), 1);
            } else {
                post_message(w->handle, WM_CHAR, cp, 1);
            }
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        Window* w = mouse_target(ev->motion.windowID);
        if (!w)
            break;
        // The event's window is where SDL saw the pointer; mouse_target() may
        // redirect the *message* to a capture/focus window. Keep the source
        // window so the position is converted with the right origin.
        Window* src = find_window_by_id(ev->motion.windowID);
        // Accumulate the fractional part: SDL reports sub-pixel motion, and
        // truncating each event would drop slow mouselook entirely.
        mew4g_mutex_lock(&g_input_lock);
        g_mouse_dx_acc += ev->motion.xrel;
        g_mouse_dy_acc += ev->motion.yrel;
        i32 dx = (i32)g_mouse_dx_acc;
        i32 dy = (i32)g_mouse_dy_acc;
        g_mouse_dx_acc -= (float)dx;
        g_mouse_dy_acc -= (float)dy;
        g_mouse_dx += dx;
        g_mouse_dy += dy;
        mew4g_mutex_unlock(&g_input_lock);
        if (dx || dy)
            raw_emit_mouse_move(dx, dy);
        // DirectInput buffered mode reports each moving axis as its own
        // DIDEVICEOBJECTDATA (DIMOFS_X == 0, DIMOFS_Y == 4).
        if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED)) {
            u32 stamp = sdl_event_tick(ev->common.timestamp);
            if (dx)
                user32_push_input_event(2, 0, (u32)dx, stamp);
            if (dy)
                user32_push_input_event(2, 4, (u32)dy, stamp);
        }
        i32 cur_x = 0, cur_y = 0;
        Window* ref = src ? src : w;
        i32 ref_cx = 0, ref_cy = 0, ref_w = 0, ref_h = 0;
        i32 src_cx = 0, src_cy = 0, w_cx = 0, w_cy = 0;
        mew4g_mutex_lock(&g_window_lock);
        ref_cx = client_x(ref);
        ref_cy = client_y(ref);
        ref_w = ref->w;
        ref_h = ref->h;
        if (src) {
            src_cx = client_x(src);
            src_cy = client_y(src);
        }
        w_cx = client_x(w);
        w_cy = client_y(w);
        mew4g_mutex_unlock(&g_window_lock);
        if (__atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE)) {
            // Relative mode has no meaningful absolute position; track a
            // virtual *screen-space* one so GetCursorPos keeps moving. Clamp
            // it to the source window's client area in the same space.
            i32 max_x = ref_w > 0 ? ref_cx + ref_w - 1 : ref_cx - 1;
            i32 max_y = ref_h > 0 ? ref_cy + ref_h - 1 : ref_cy - 1;
            cursor_add_clamped(dx, dy, ref_cx, ref_cy, max_x, max_y, &cur_x, &cur_y);
        } else {
            // SDL x/y are client-relative to the event's window; Win32 cursor
            // APIs are screen-relative. Fullscreen windows sit at (0,0), so
            // this also preserves the old fullscreen behaviour.
            float x = ev->motion.x, y = ev->motion.y;
            mouse_host_to_guest(src, &x, &y);
            cur_x = (i32)SDL_lroundf(x) + src_cx;
            cur_y = (i32)SDL_lroundf(y) + src_cy;
            cursor_set_pos(cur_x, cur_y);
        }
        // Message coordinates are client-relative to the *target* window,
        // which may differ from the event window when a capture is active.
        i32 cx = cur_x - w_cx;
        i32 cy = cur_y - w_cy;
        // RIDEV_NOLEGACY leaves WM_INPUT as the only motion source; the
        // relative deltas above are already queued for DirectInput and raw.
        if (!raw_legacy_suppressed(kRawMouse))
            post_message(w->handle, WM_MOUSEMOVE, mouse_message_keys(),
                         (u32)((cy << 16) | (cx & 0xffff)));
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        Window* w = mouse_target(ev->button.windowID);
        if (!w)
            break;
        bool down = ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        i32 idx = -1;
        if (ev->button.button == SDL_BUTTON_LEFT) idx = 0;
        else if (ev->button.button == SDL_BUTTON_RIGHT) idx = 1;
        else if (ev->button.button == SDL_BUTTON_MIDDLE) idx = 2;
        else if (ev->button.button == SDL_BUTTON_X1) idx = 3;
        else if (ev->button.button == SDL_BUTTON_X2) idx = 4;
        if (idx >= 0) {
            mew4g_mutex_lock(&g_input_lock);
            g_mouse_buttons[idx] = down ? 0x80 : 0;
            mew4g_mutex_unlock(&g_input_lock);
            if (down) {
                // GetAsyncKeyState reports the press edge for VK_LBUTTON etc.
                static const u8 mouse_vks[5] = {1, 2, 4, 5, 6};
                mew4g_mutex_lock(&g_input_lock);
                g_key_pressed[mouse_vks[idx]] = 1;
                mew4g_mutex_unlock(&g_input_lock);
            }
            user32_push_input_event(2, (u32)(12 + idx), down ? 0x80 : 0,
                                    sdl_event_tick(ev->common.timestamp));
        }
        u16 raw_buttons = 0;
        if (ev->button.button == SDL_BUTTON_LEFT)
            raw_buttons = down ? 0x0001 : 0x0002;
        else if (ev->button.button == SDL_BUTTON_RIGHT)
            raw_buttons = down ? 0x0004 : 0x0008;
        else if (ev->button.button == SDL_BUTTON_MIDDLE)
            raw_buttons = down ? 0x0010 : 0x0020;
        else if (ev->button.button == SDL_BUTTON_X1)
            raw_buttons = down ? 0x0040 : 0x0080;
        else if (ev->button.button == SDL_BUTTON_X2)
            raw_buttons = down ? 0x0100 : 0x0200;
        if (raw_buttons)
            raw_emit_mouse_button(raw_buttons);
        u32 msg = 0;
        u32 wp = 0;
        if (ev->button.button == SDL_BUTTON_LEFT) {
            msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
        } else if (ev->button.button == SDL_BUTTON_RIGHT) {
            msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP;
        } else if (ev->button.button == SDL_BUTTON_MIDDLE) {
            msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP;
        } else if (ev->button.button == SDL_BUTTON_X1) {
            msg = down ? WM_XBUTTONDOWN : WM_XBUTTONUP;
            wp = 1u << 16; // XBUTTON1
        } else if (ev->button.button == SDL_BUTTON_X2) {
            msg = down ? WM_XBUTTONDOWN : WM_XBUTTONUP;
            wp = 2u << 16; // XBUTTON2
        }
        if (msg) {
            i32 cur_x = 0, cur_y = 0;
            if (!__atomic_load_n(&g_mouse_relative, __ATOMIC_ACQUIRE)) {
                Window* src = find_window_by_id(ev->button.windowID);
                float x = ev->button.x, y = ev->button.y;
                mouse_host_to_guest(src, &x, &y);
                cur_x = (i32)SDL_lroundf(x) + (src ? client_x(src) : 0);
                cur_y = (i32)SDL_lroundf(y) + (src ? client_y(src) : 0);
                cursor_set_pos(cur_x, cur_y);
            } else {
                cursor_get_pos(&cur_x, &cur_y);
            }
            i32 cx = cur_x - client_x(w);
            i32 cy = cur_y - client_y(w);
            wp |= mouse_message_keys();
            if (!raw_legacy_suppressed(kRawMouse))
                post_message(w->handle, msg, wp,
                             (u32)((cy << 16) | (cx & 0xffff)));
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        Window* w = wheel_target(ev->wheel.windowID);
        if (!w)
            break;
        float wy = ev->wheel.y;
        float wx = ev->wheel.x;
        if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
            // "Natural" scrolling inverts the direction at the SDL level;
            // games expect the unflipped wheel they would see on Windows.
            wy = -wy;
            wx = -wx;
        }
        g_mouse_wheel_acc += wy;
        g_mouse_hwheel_acc += wx;
        i32 notches = (i32)g_mouse_wheel_acc;
        i32 hnotches = (i32)g_mouse_hwheel_acc;
        g_mouse_wheel_acc -= (float)notches;
        g_mouse_hwheel_acc -= (float)hnotches;
        if (notches) {
            // Raw-input games (Alan Wake) read the wheel from the
            // RI_MOUSE_WHEEL button flag in the WM_INPUT packet.
            raw_emit_mouse_wheel(notches * 120, false);
            // DirectInput wheel axis: DIMOFS_Z == 8, one notch is WHEEL_DELTA.
            // Immediate-mode reads take it from the pending accumulator in
            // user32_take_mouse_delta instead of the buffered queue.
            if (__atomic_load_n(&g_dinput_mouse, __ATOMIC_RELAXED)) {
                user32_push_input_event(2, 8, (u32)(notches * 120),
                                        sdl_event_tick(ev->common.timestamp));
                mew4g_mutex_lock(&g_input_lock);
                g_mouse_wheel_pending += notches * 120;
                mew4g_mutex_unlock(&g_input_lock);
            }
            // WM_MOUSEWHEEL coordinates are screen-relative, which is exactly
            // what g_cursor_x/y now hold (no ClientToScreen round trip).
            if (!raw_legacy_suppressed(kRawMouse)) {
                i32 cur_x = 0, cur_y = 0;
                cursor_get_pos(&cur_x, &cur_y);
                post_message(w->handle, WM_MOUSEWHEEL,
                             ((u32)(notches * 120) << 16) | mouse_message_keys(),
                             (u32)(((u32)(i16)cur_y << 16) |
                                   ((u32)cur_x & 0xffff)));
            }
        }
        if (hnotches) {
            raw_emit_mouse_wheel(hnotches * 120, true);
            if (!raw_legacy_suppressed(kRawMouse)) {
                i32 cur_x = 0, cur_y = 0;
                cursor_get_pos(&cur_x, &cur_y);
                post_message(w->handle, WM_MOUSEHWHEEL,
                             ((u32)(hnotches * 120) << 16) | mouse_message_keys(),
                             (u32)(((u32)(i16)cur_y << 16) |
                                   ((u32)cur_x & 0xffff)));
            }
        }
        break;
    }
    default:
        break;
    }
}

// --- Virtual-key / scan-code mapping -------------------------------------

u32 scan_from_vk(u32 vk) {
    if (vk >= 'A' && vk <= 'Z')
        return kScanLetters[vk - 'A'];
    if (vk >= '0' && vk <= '9') {
        if (vk == '0')
            return 0x0B;
        return 0x02 + (vk - '1');
    }
    switch (vk) {
    case 0x08: return 0x0E; // backspace
    case 0x09: return 0x0F; // tab
    case 0x0C: return 0x4C; // clear / numpad 5
    case 0x0D: return 0x1C; // return
    case 0x10: case 0xA0: return 0x2A; // shift / left shift
    case 0xA1: return 0x36; // right shift
    case 0x11: case 0xA2: return 0x1D; // ctrl / left ctrl
    case 0xA3: return 0x9D; // right ctrl (E0 1D)
    case 0x12: case 0xA4: return 0x38; // menu / left alt
    case 0xA5: return 0xB8; // right alt (E0 38)
    case 0x13: return 0xC5; // pause (E1 1D 45)
    case 0x14: return 0x3A; // caps lock
    case 0x1B: return 0x01; // escape
    case 0x20: return 0x39; // space
    case 0x21: return 0xC9; // page up (E0 49)
    case 0x22: return 0xD1; // page down (E0 51)
    case 0x23: return 0xCF; // end (E0 4F)
    case 0x24: return 0xC7; // home (E0 47)
    case 0x25: return 0xCB; // left (E0 4B)
    case 0x26: return 0xC8; // up (E0 48)
    case 0x27: return 0xCD; // right (E0 4D)
    case 0x28: return 0xD0; // down (E0 50)
    case 0x2C: return 0xB7; // print screen (E0 37)
    case 0x2D: return 0xD2; // insert (E0 52)
    case 0x2E: return 0xD3; // delete (E0 53)
    case 0x5B: return 0xDB; // left windows (E0 5B)
    case 0x5C: return 0xDC; // right windows (E0 5C)
    case 0x5D: return 0xDD; // application (E0 5D)
    case 0x6A: return 0x37; // numpad *
    case 0x6B: return 0x4E; // numpad +
    case 0x6D: return 0x4A; // numpad -
    case 0x6E: return 0x53; // numpad .
    case 0x6F: return 0xB5; // numpad / (E0 35)
    case 0x90: return 0x45; // num lock
    case 0x91: return 0x46; // scroll lock
    case 0x92: return 0x8D; // numpad = (E0 59) on Japanese keyboards
    default: break;
    }
    if (vk >= 0x60 && vk <= 0x69) {
        static const u8 numpad[10] = {0x52, 0x4F, 0x50, 0x51, 0x4B,
                                      0x4C, 0x4D, 0x47, 0x48, 0x49};
        return numpad[vk - 0x60];
    }
    if (vk >= 0x70 && vk <= 0x7B) {
        static const u8 f[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40,
                                 0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
        return f[vk - 0x70];
    }
    switch (vk) {
    case 0x7C: return 0x64; // F13
    case 0x7D: return 0x65; // F14
    case 0x7E: return 0x66; // F15
    case 0xBA: return 0x27; // ;
    case 0xBB: return 0x0D; // =
    case 0xBC: return 0x33; // ,
    case 0xBD: return 0x0C; // -
    case 0xBE: return 0x34; // .
    case 0xBF: return 0x35; // /
    case 0xC0: return 0x29; // `
    case 0xDB: return 0x1A; // [
    case 0xDC: return 0x2B; // backslash
    case 0xDD: return 0x1B; // ]
    case 0xDE: return 0x28; // '
    case 0xE2: return 0x56; // OEM 102 (backslash next to left shift)
    default: break;
    }
    return 0;
}

static u32 vk_from_scan_plain(u32 scan) {
    scan &= 0x7f;
    // MAPVK_VSC_TO_VK ignores the E0 prefix, so prefer the unextended key
    // that shares the scan code (the numeric keypad lives there).
    for (u32 vk = 0; vk < 256; vk++) {
        u32 s = scan_from_vk(vk);
        if (s && !(s & 0x80) && (s & 0x7f) == scan)
            return vk;
    }
    for (u32 vk = 0; vk < 256; vk++) {
        u32 s = scan_from_vk(vk);
        if (s && (s & 0x7f) == scan)
            return vk;
    }
    return 0;
}

static u32 vk_from_scan(u32 scan) {
    scan &= 0xff;
    // MAPVK_VSC_TO_VK_EX reports the side-specific modifier virtual keys;
    // Left/Right Shift, Ctrl and Alt also have generic VK_SHIFT/CONTROL/MENU
    // entries that MAPVK_VSC_TO_VK (vk_from_scan_plain) resolves to.
    static const struct { u8 scan; u8 vk; } kSide[] = {
        {0x2A, 0xA0}, {0x36, 0xA1}, {0x1D, 0xA2},
        {0x9D, 0xA3}, {0x38, 0xA4}, {0xB8, 0xA5},
    };
    for (u32 i = 0; i < ARRAY_SIZE(kSide); i++) {
        if (kSide[i].scan == scan)
            return kSide[i].vk;
    }
    u32 low = scan & 0x7f;
    if (scan & 0x80) {
        // MAPVK_VSC_TO_VK_EX: resolve the extended key first (arrows and the
        // navigation block share their scan codes with the numeric keypad).
        for (u32 vk = 0; vk < 256; vk++) {
            u32 s = scan_from_vk(vk);
            if (s && (s & 0xff) == scan)
                return vk;
        }
    }
    u32 vk = vk_from_scan_plain(low);
    if (vk)
        return vk;
    for (u32 i = 0; i < 256; i++) {
        u32 s = scan_from_vk(i);
        if (s && (s & 0xff) == scan)
            return i;
    }
    return 0;
}

static u32 vk_to_char(u32 vk) {
    // MAPVK_VK_TO_CHAR reports the unshifted character, which is lower case
    // for letters on Windows.
    if (vk >= 'A' && vk <= 'Z')
        return vk + ('a' - 'A');
    if (vk >= '0' && vk <= '9')
        return vk;
    if (vk >= 0x60 && vk <= 0x69)
        return (u32)('0' + (vk - 0x60));
    switch (vk) {
    case 0x20: return ' ';
    case 0x0D: return '\r';
    case 0x09: return '\t';
    case 0x08: return 0x08;
    case 0x1B: return 0x1B;
    case 0x6A: return '*';
    case 0x6B: return '+';
    case 0x6D: return '-';
    case 0x6E: return '.';
    case 0x6F: return '/';
    case 0xBA: return ';';
    case 0xBB: return '=';
    case 0xBC: return ',';
    case 0xBD: return '-';
    case 0xBE: return '.';
    case 0xBF: return '/';
    case 0xC0: return '`';
    case 0xDB: return '[';
    case 0xDC: return '\\';
    case 0xDD: return ']';
    case 0xDE: return '\'';
    default: return 0;
    }
}

u32 MEW4GAPI MapVirtualKeyA(u32 code, u32 map_type) {
    switch (map_type) {
    case 0: { // VK_TO_VSC
        // Windows reports the 7-bit make code here; the E0 prefix belongs to
        // MAPVK_VK_TO_VSC_EX. Returning 0x80|code made VK_LEFT look like 0xCB
        // to games that compare the result against a lParam scan code.
        // Letters and punctuation move with the active layout (VK_A is the
        // physical A key even on AZERTY, where that is the Q position).
        u32 dik = layout_vk_to_dik(code, false);
        if (dik)
            return dik & 0x7f;
        return scan_from_vk(code) & 0x7f;
    }
    case 4: { // VK_TO_VSC_EX
        // Extended keys are an E0 prefix byte followed by the scan code,
        // e.g. VK_LEFT -> 0xE04B.
        u32 scan = layout_vk_to_dik(code, true);
        if (!scan)
            scan = layout_vk_to_dik(code, false);
        if (!scan)
            scan = scan_from_vk(code);
        if (scan & 0x80)
            return (0xE0u << 8) | (scan & 0x7f);
        return scan;
    }
    case 1: { // VSC_TO_VK
        u32 vk = layout_dik_to_vk(code);
        return vk ? vk : vk_from_scan_plain(code);
    }
    case 3: { // VSC_TO_VK_EX
        u32 scan = code;
        if ((code & 0xFF00u) == 0xE000u)
            scan = 0x80u | (code & 0x7Fu);
        return vk_from_scan(scan);
    }
    case 2: { // VK_TO_CHAR
        // Letter virtual keys report their uppercase character (0x41..0x5A),
        // independent of the layout's unshifted character (SDL reports 'a').
        if (code >= 'A' && code <= 'Z')
            return code;
        u32 ch = layout_vk_to_char(code);
        return ch ? ch : vk_to_char(code);
    }
    default:
        return 0;
    }
}

u32 MEW4GAPI MapVirtualKeyW(u32 code, u32 map_type) {
    return MapVirtualKeyA(code, map_type);
}

const char* user32_key_name_from_scan(u32 scan, char* tmp, usize cap) {
    // Scan codes carry the 0x80 extended flag for the arrow cluster, the
    // navigation block and the right-hand modifiers. The low seven bits are
    // shared with the numeric keypad, so the flag decides the name.
    u32 ext = scan & 0x80;
    u32 code = scan & 0x7f;
    if (ext) {
        switch (code) {
        case 0x0D: return "Num =";
        case 0x1C: return "Num Enter";
        case 0x45: return "Pause"; // DIK_PAUSE is 0xC5
        case 0x35: return "Num /";
        case 0x37: return "Print Screen";
        case 0x38: return "Right Alt";
        case 0x47: return "Home";
        case 0x48: return "Up";
        case 0x49: return "Page Up";
        case 0x4B: return "Left";
        case 0x4D: return "Right";
        case 0x4F: return "End";
        case 0x50: return "Down";
        case 0x51: return "Page Down";
        case 0x52: return "Insert";
        case 0x53: return "Delete";
        case 0x5B: return "Left Windows";
        case 0x5C: return "Right Windows";
        case 0x5D: return "Menu";
        case 0x1D: return "Right Ctrl";
        default: break;
        }
    } else {
        switch (code) {
        case 0x37: return "Num *";
        case 0x47: return "Num 7";
        case 0x48: return "Num 8";
        case 0x49: return "Num 9";
        case 0x4A: return "Num -";
        case 0x4B: return "Num 4";
        case 0x4C: return "Num 5";
        case 0x4D: return "Num 6";
        case 0x4E: return "Num +";
        case 0x4F: return "Num 1";
        case 0x50: return "Num 2";
        case 0x51: return "Num 3";
        case 0x52: return "Num 0";
        case 0x53: return "Num .";
        // 0x35 without the E0 prefix is the main '/'; keypad divide is 0xB5
        // and is handled by the extended branch above.
        default: break;
        }
    }
    u32 vk = vk_from_scan(scan);
    switch (code) {
    case 0x1C: return "Enter";
    case 0x01: return "Esc";
    case 0x39: return "Space";
    case 0x0E: return "Backspace";
    case 0x0F: return "Tab";
    case 0x2A: return "Left Shift";
    case 0x36: return "Right Shift";
    case 0x1D: return "Left Ctrl";
    case 0x38: return "Left Alt";
    case 0x3A: return "Caps Lock";
    case 0x45: return "Num Lock";
    case 0x46: return "Scroll Lock";
    case 0x2B: return "\\";
    case 0x56: return "\\";
    default: break;
    }
    // Printable keys are named after the label the active layout puts on the
    // physical key (Windows upper-cases letters).
    u32 layout_ch = 0;
    if (layout_char_for_dik(code, nullptr, &layout_ch) && layout_ch > ' ' &&
        layout_ch != 0x7F) {
        if (layout_ch >= 'a' && layout_ch <= 'z')
            layout_ch -= 32;
        usize n = utf8_encode_codepoint(layout_ch, tmp, cap);
        if (n) {
            tmp[n] = 0;
            return tmp;
        }
    }
    if (vk >= 'A' && vk <= 'Z') {
        tmp[0] = (char)vk;
        tmp[1] = 0;
        return tmp;
    }
    if (vk >= '0' && vk <= '9') {
        tmp[0] = (char)vk;
        tmp[1] = 0;
        return tmp;
    }
    if (code >= 0x3B && code <= 0x44) {
        snprintf(tmp, cap, "F%u", (unsigned)(code - 0x3B + 1));
        return tmp;
    }
    if (code >= 0x57 && code <= 0x58) {
        snprintf(tmp, cap, "F%u", (unsigned)(code - 0x57 + 11));
        return tmp;
    }
    if (code >= 0x64 && code <= 0x6F) {
        snprintf(tmp, cap, "F%u", (unsigned)(code - 0x64 + 13));
        return tmp;
    }
    // Printable punctuation: the unshifted character, upper-cased.
    u32 ch = MapVirtualKeyA(vk, 2);
    if (ch >= 'a' && ch <= 'z')
        ch -= 32;
    if (ch > ' ' && ch < 0x7f) {
        tmp[0] = (char)ch;
        tmp[1] = 0;
        return tmp;
    }
    return "";
}

i32 MEW4GAPI GetKeyNameTextA(i32 lparam, char* buf, i32 size) {
    if (!buf || size <= 0)
        return 0;
    u32 scan = (u32)((lparam >> 16) & 0xff);
    // Bit 24 is the extended-key flag. Windows keeps only the 7-bit scan code
    // in lParam and marks E0 keys with that bit, so without re-applying it the
    // arrows and the navigation block are named after the numeric keypad
    // (Left Arrow came back as "Num 4").
    if (lparam & 0x01000000)
        scan |= 0x80;
    char tmp[16];
    const char* name = user32_key_name_from_scan(scan, tmp, sizeof(tmp));
    i32 n = (i32)strlen(name);
    if (n >= size)
        n = size - 1;
    memcpy(buf, name, (usize)n);
    buf[n] = 0;
    return n;
}

i32 MEW4GAPI GetKeyNameTextW(i32 lparam, u16* buf, i32 size) {
    char tmp[64];
    i32 n = GetKeyNameTextA(lparam, tmp, (i32)sizeof(tmp));
    if (n <= 0 || !buf || size <= 0)
        return 0;
    // GetKeyNameText returns the characters actually stored. The conversion
    // NUL-terminates within `size`, so report the truncated length rather than
    // a count the caller's buffer cannot hold.
    utf8_to_utf16(tmp, -1, buf, size);
    return string_len_w(buf);
}

i32 MEW4GAPI ToAscii(u32 vk, u32 scan, const u8* state, u16* out, u32 flags) {
    if (!out)
        return 0;
    u16 unicode[2] = {};
    i32 n = ToUnicode(vk, scan, state, unicode, 2, flags);
    if (n != 1)
        return n;
    // ToAscii writes ANSI bytes, not UTF-16. The guest's system ACP is 1252.
    u16 ch = unicode[0];
    if (ch <= 0x7f || (ch >= 0xa0 && ch <= 0xff)) {
        *out = ch;
        return 1;
    }
    static const u16 cp1252[] = {
        0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
        0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178,
    };
    for (u32 i = 0; i < ARRAY_SIZE(cp1252); i++) {
        if (cp1252[i] == ch) {
            *out = (u16)(0x80 + i);
            return 1;
        }
    }
    return 0;
}

i32 MEW4GAPI ToAsciiEx(u32 vk, u32 scan, const u8* state, u16* out, u32 flags,
                       u32 layout) {
    (void)layout;
    return ToAscii(vk, scan, state, out, flags);
}

i32 MEW4GCDECL wsprintfA(char* buf, const char* fmt, ...) {
    if (!buf || !fmt)
        return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, 1024, fmt, ap);
    va_end(ap);
    if (n < 0) {
        buf[0] = 0;
        return 0;
    }
    return n >= 1024 ? 1023 : n;
}

i32 MEW4GCDECL wsprintfW(u16* buf, const u16* fmt, ...) {
    if (!buf || !fmt)
        return 0;
    va_list ap;
    va_start(ap, fmt);
    i32 n = crt_wide_vformat(buf, 1024, fmt, ap);
    va_end(ap);
    return n;
}

