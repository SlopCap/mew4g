#pragma once

// DXVK's SDL3 WSI driver runs on the guest's D3D render thread, but SDL video
// APIs (and especially the Wayland backend, which owns a single wl_display)
// are main-thread only. Every SDL call made by the driver is therefore posted
// to mew4g's main-thread queue. Standalone dxvk-native builds get the weak
// fallback from mew4g_shim.cpp and call SDL directly.

#include <type_traits>
#include <utility>

extern "C" void mew4g_sdl_run_on_main(void (*fn)(void*), void* arg);

namespace dxvk::wsi {

template <typename Fn>
auto wsiOnMainThread(Fn&& fn) -> decltype(fn()) {
    using F = std::decay_t<Fn>;
    using R = decltype(fn());
    if constexpr (std::is_void_v<R>) {
        F call = std::forward<Fn>(fn);
        mew4g_sdl_run_on_main([](void* p) { (*static_cast<F*>(p))(); }, &call);
    } else {
        struct Ctx {
            F fn;
            R result;
        };
        Ctx ctx{ std::forward<Fn>(fn), R() };
        mew4g_sdl_run_on_main([](void* p) {
            Ctx* c = static_cast<Ctx*>(p);
            c->result = c->fn();
        }, &ctx);
        return ctx.result;
    }
}

} // namespace dxvk::wsi
