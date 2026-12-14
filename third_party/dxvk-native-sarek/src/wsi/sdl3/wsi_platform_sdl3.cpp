#include "wsi_platform_sdl3.h"
#include "mew4g_main_thread.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <mutex>

#include <windows.h>
#include <wsi/native_wsi.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

extern "C" int mew4g_sdl_vulkan_create_surface(void* window, void* instance,
                                                    void* surface);
// Weak like the other runtime callbacks: mew4g provides the real definition,
// and the standalone fallback in mew4g_shim.cpp keeps the shared libraries
// linkable on their own.
extern "C" __attribute__((weak)) void mew4g_dxvk_window_mode(void* window, int32_t width, int32_t height);
extern "C" __attribute__((weak)) int mew4g_sdl_set_window_fullscreen(void* window, int fullscreen);
extern "C" __attribute__((weak)) int mew4g_sdl_display_mode(
    uint32_t display_id, uint32_t index, int32_t* width, int32_t* height,
    uint32_t* refresh_num, uint32_t* refresh_den, uint32_t* bpp);
extern "C" __attribute__((weak)) int mew4g_sdl_force_60hz(void);
extern "C" uint32_t mew4g_sdl_primary_display(void);
extern "C" int mew4g_sdl_primary_override(void);

namespace dxvk::wsi {

  namespace {

    class Sdl3WsiDriver : public WsiDriver {
    public:

      std::vector<const char*> getInstanceExtensions() override {
        if (!wsiOnMainThread([] { return SDL_Vulkan_LoadLibrary(nullptr); }))
          return {};

        struct Extensions {
          const char* const* names;
          uint32_t count;
        };
        Extensions ext = wsiOnMainThread([] {
          Extensions result = { };
          result.names = SDL_Vulkan_GetInstanceExtensions(&result.count);
          return result;
        });
        if (!ext.names)
          return {};

        return std::vector<const char*>(ext.names, ext.names + ext.count);
      }

      HMONITOR getDefaultMonitor() override {
        return enumMonitors(0);
      }

      HMONITOR enumMonitors(uint32_t index) override {
        return isDisplayValid(int32_t(index)) ? toHmonitor(int32_t(index)) : nullptr;
      }

      bool getDisplayName(HMONITOR hMonitor, WCHAR (&Name)[32]) override {
        const int32_t displayId = fromHmonitor(hMonitor);
        if (!isDisplayValid(displayId))
          return false;

        char name[32] = { };
        SDL_snprintf(name, sizeof(name), "\\\\.\\DISPLAY%d", displayId + 1);

        std::memset(Name, 0, sizeof(Name));
        for (size_t i = 0; i < sizeof(name) && name[i]; i++)
          Name[i] = WCHAR(uint8_t(name[i]));

        return true;
      }

      bool getDesktopCoordinates(HMONITOR hMonitor, RECT* pRect) override {
        const int32_t displayIndex = fromHmonitor(hMonitor);
        SDL_DisplayID displayId = display_id(displayIndex);
        if (!displayId)
          return false;

        SDL_Rect rect = { };
        float density = 1.0f;
        if (!wsiOnMainThread([&] {
          if (!SDL_GetDisplayBounds(displayId, &rect))
            return false;
          const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(displayId);
          if (dm && dm->pixel_density > 0.0f)
            density = dm->pixel_density;
          return true;
        }))
          return false;

        SDL_Rect primary = { };
        wsiOnMainThread([&] { SDL_GetDisplayBounds(mew4g_sdl_primary_display(), &primary); });
        pRect->left   = rect.x - primary.x;
        pRect->top    = rect.y - primary.y;
        pRect->right  = pRect->left + int32_t(double(rect.w) * density + 0.5);
        pRect->bottom = pRect->top  + int32_t(double(rect.h) * density + 0.5);
        return true;
      }

      bool getDisplayMode(HMONITOR hMonitor, uint32_t modeNumber, WsiMode* pMode) override {
        SDL_DisplayID displayId = display_id(fromHmonitor(hMonitor));
        if (!displayId)
          return false;

        if (mew4g_sdl_display_mode) {
          int32_t w = 0, h = 0;
          uint32_t num = 60000, den = 1000, bpp = 32;
          int rc = mew4g_sdl_display_mode(uint32_t(displayId), modeNumber,
                                          &w, &h, &num, &den, &bpp);
          if (rc >= 0) {
            if (rc == 0)
              return false;
            pMode->width        = uint32_t(w);
            pMode->height       = uint32_t(h);
            pMode->refreshRate  = WsiRational{ num, den };
            pMode->bitsPerPixel = bpp;
            pMode->interlaced   = false;
            return true;
          }
        }

        int count = 0;
        SDL_DisplayMode** modes = wsiOnMainThread(
            [&] { return SDL_GetFullscreenDisplayModes(displayId, &count); });
        if (!modes)
          return false;
        bool found = modeNumber < (uint32_t)count;
        if (found)
          convertMode(*modes[modeNumber], pMode);
        SDL_free(modes);
        return found;
      }

      bool getCurrentDisplayMode(HMONITOR hMonitor, WsiMode* pMode) override {
        SDL_DisplayID displayId = display_id(fromHmonitor(hMonitor));
        if (!displayId)
          return false;

        {
          std::lock_guard<std::mutex> lock(m_virtualModeMutex);
          if (m_virtualModeActive && (!m_virtualModeMonitor || m_virtualModeMonitor == hMonitor)) {
            *pMode = m_virtualMode;
            return true;
          }
        }

        const SDL_DisplayMode* mode = wsiOnMainThread([&] {
          const SDL_DisplayMode* result = SDL_GetCurrentDisplayMode(displayId);
          if (!result)
            Logger::err(str::format("SDL_GetCurrentDisplayMode: ", SDL_GetError()));
          return result;
        });
        if (!mode)
          return false;

        convertMode(*mode, pMode);
        return true;
      }

      void getWindowSize(HWND hWindow, uint32_t* pWidth, uint32_t* pHeight) override {
        SDL_Window* window = fromHwnd(hWindow);
        int32_t w = 0, h = 0;
        wsiOnMainThread([&] { SDL_GetWindowSizeInPixels(window, &w, &h); });
        if (pWidth)  *pWidth  = uint32_t(w);
        if (pHeight) *pHeight = uint32_t(h);
      }

      void resizeWindow(HWND hWindow, DxvkWindowState* pState,
                        uint32_t width, uint32_t height) override {
        SDL_Window* window = fromHwnd(hWindow);
        wsiOnMainThread([&] {
          float density = SDL_GetWindowPixelDensity(window);
          if (density <= 0.0f)
            density = 1.0f;
          int32_t lw = int32_t(double(width) / density + 0.5);
          int32_t lh = int32_t(double(height) / density + 0.5);
          SDL_SetWindowSize(window, lw > 0 ? lw : 1, lh > 0 ? lh : 1);
        });
      }

      void saveWindowState(HWND hWindow, DxvkWindowState* pState, bool saveStyle) override {
        if (!pState)
          return;

        SDL_Window* window = fromHwnd(hWindow);
        wsiOnMainThread([&] {
          if (saveStyle)
            pState->win.style = SDL_GetWindowFlags(window);

          SDL_GetWindowPosition(window, &pState->win.rect.left, &pState->win.rect.top);
          SDL_GetWindowSize(window, &pState->win.rect.right, &pState->win.rect.bottom);
          pState->win.rect.right  += pState->win.rect.left;
          pState->win.rect.bottom += pState->win.rect.top;
        });
      }

      void restoreWindowState(HWND hWindow, DxvkWindowState* pState,
                              bool restoreCoordinates) override {
        if (!pState || !restoreCoordinates)
          return;

        SDL_Window* window = fromHwnd(hWindow);
        wsiOnMainThread([&] {
          SDL_SetWindowPosition(window, pState->win.rect.left, pState->win.rect.top);
          SDL_SetWindowSize(window,
            pState->win.rect.right  - pState->win.rect.left,
            pState->win.rect.bottom - pState->win.rect.top);
        });
      }

      bool setWindowMode(HMONITOR hMonitor, HWND hWindow,
                         DxvkWindowState* pState, const WsiMode& mode) override {
        // The requested mode describes the guest backbuffer only. Never
        // change the host display mode or request exclusive fullscreen, but
        // remember the active virtual fullscreen mode so getCurrentDisplayMode
        // reports what the guest actually set instead of the host desktop.
        (void)pState;
        if (mode.width > 0 && mode.height > 0) {
          WsiMode active = mode;
          if (mew4g_sdl_force_60hz && mew4g_sdl_force_60hz()) {
            active.refreshRate = WsiRational{ 60000, 1000 };
          } else if (active.refreshRate.numerator == 0 || active.refreshRate.denominator == 0) {
            SDL_DisplayID displayId = display_id(fromHmonitor(hMonitor));
            WsiMode desktop = { };
            if (displayId) {
              const SDL_DisplayMode* dm = wsiOnMainThread([&] {
                return SDL_GetCurrentDisplayMode(displayId);
              });
              if (dm)
                convertMode(*dm, &desktop);
            }
            active.refreshRate = desktop.refreshRate.denominator
              ? desktop.refreshRate
              : WsiRational{ 60000, 1000 };
          }
          if (active.bitsPerPixel == 0)
            active.bitsPerPixel = 32;

          std::lock_guard<std::mutex> lock(m_virtualModeMutex);
          m_virtualMode        = active;
          m_virtualModeMonitor = hMonitor;
          m_virtualModeActive  = true;
        }
        mew4g_dxvk_window_mode(fromHwnd(hWindow), mode.width, mode.height);
        return true;
      }

      bool enterFullscreenMode(HMONITOR hMonitor, HWND hWindow,
                               DxvkWindowState* pState, bool modeSwitch) override {
        (void)pState; (void)modeSwitch;
        SDL_Window* window = fromHwnd(hWindow);
        SDL_DisplayID target = display_id(fromHmonitor(hMonitor));
        // SDL's default fullscreen mode is desktop fullscreen.
        return wsiOnMainThread([&] {
          if (mew4g_sdl_primary_override() && target && SDL_GetDisplayForWindow(window) != target)
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(target),
                                  SDL_WINDOWPOS_CENTERED_DISPLAY(target));
          if (!mew4g_sdl_set_window_fullscreen(window, 1)) {
            Logger::err(str::format("SDL WSI: SetWindowFullscreen: ", SDL_GetError()));
            return false;
          }
          return true;
        });
      }

      bool leaveFullscreenMode(HWND hWindow, DxvkWindowState* pState) override {
        (void)pState;
        {
          std::lock_guard<std::mutex> lock(m_virtualModeMutex);
          m_virtualModeActive  = false;
          m_virtualModeMonitor = nullptr;
        }
        SDL_Window* window = fromHwnd(hWindow);
        mew4g_dxvk_window_mode(window, 0, 0);
        return wsiOnMainThread([&] {
          if (!mew4g_sdl_set_window_fullscreen(window, 0)) {
            Logger::err(str::format("SDL WSI: SetWindowFullscreen: ", SDL_GetError()));
            return false;
          }

          return true;
        });
      }

      bool restoreDisplayMode() override {
        std::lock_guard<std::mutex> lock(m_virtualModeMutex);
        m_virtualModeActive  = false;
        m_virtualModeMonitor = nullptr;
        return true;
      }

      HMONITOR getWindowMonitor(HWND hWindow) override {
        SDL_DisplayID displayId = wsiOnMainThread(
            [&] { return SDL_GetDisplayForWindow(fromHwnd(hWindow)); });
        return toHmonitor(display_index(displayId));
      }

      bool isWindow(HWND hWindow) override {
        return fromHwnd(hWindow) != nullptr;
      }

      bool isMinimized(HWND hWindow) override {
        return wsiOnMainThread([&] {
          return (SDL_GetWindowFlags(fromHwnd(hWindow)) & SDL_WINDOW_MINIMIZED) != 0;
        });
      }

      bool isOccluded(HWND hWindow) override {
        return false;
      }

      void updateFullscreenWindow(HMONITOR hMonitor, HWND hWindow,
                                  bool forceTopmost) override {
      }

      VkResult createSurface(HWND hWindow,
                             PFN_vkGetInstanceProcAddr pfnVkGetInstanceProcAddr,
                             VkInstance instance, VkSurfaceKHR* pSurface) override {
        return mew4g_sdl_vulkan_create_surface(fromHwnd(hWindow), instance, pSurface)
          ? VK_SUCCESS
          : VK_ERROR_OUT_OF_HOST_MEMORY;
      }

    private:

      std::mutex m_virtualModeMutex;
      bool       m_virtualModeActive  = false;
      HMONITOR   m_virtualModeMonitor = nullptr;
      WsiMode    m_virtualMode        = { };

      static SDL_DisplayID display_id(int32_t index) {
        SDL_DisplayID result = 0;
        wsiOnMainThread([&] {
          int count = 0;
          SDL_DisplayID* displays = SDL_GetDisplays(&count);
          SDL_DisplayID primary = mew4g_sdl_primary_display();
          int primaryIndex = -1;
          for (int i = 0; displays && i < count; ++i)
            if (displays[i] == primary) primaryIndex = i;
          int physical = index;
          if (primaryIndex >= 0) {
            if (index == 0) physical = primaryIndex;
            else if (index == primaryIndex) physical = 0;
          }
          result = displays && physical >= 0 && physical < count ? displays[physical] : 0;
          SDL_free(displays);
        });
        return result;
      }

      static int32_t display_index(SDL_DisplayID id) {
        int32_t result = -1;
        wsiOnMainThread([&] {
          int count = 0;
          SDL_DisplayID* displays = SDL_GetDisplays(&count);
          SDL_DisplayID primary = mew4g_sdl_primary_display();
          int primaryIndex = -1, physical = -1;
          for (int i = 0; displays && i < count; i++) {
            if (displays[i] == primary) primaryIndex = i;
            if (displays[i] == id) physical = i;
          }
          result = physical;
          if (primaryIndex >= 0) {
            if (physical == primaryIndex) result = 0;
            else if (physical == 0) result = primaryIndex;
          }
          SDL_free(displays);
        });
        return result;
      }

      static bool isDisplayValid(int32_t displayId) {
        return displayId >= 0 && display_id(displayId) != 0;
      }

      static uint32_t roundToNextPow2(uint32_t num) {
        if (num-- == 0)
          return 0;
        num |= num >> 1; num |= num >> 2;
        num |= num >> 4; num |= num >> 8;
        num |= num >> 16;
        return ++num;
      }

      // Find an SDL fullscreen mode matching the requested resolution, with
      // the closest refresh rate. Copies the result out because SDL owns the
      // mode list. Returns false when nothing matches.
      static bool findMode(SDL_DisplayID displayId, const WsiMode& requested,
                           SDL_DisplayMode& out) {
        if (!displayId || !requested.width || !requested.height)
          return false;
        int count = 0;
        SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(displayId, &count);
        if (!modes)
          return false;
        bool found = false;
        int best_diff = 0x7fffffff;
        int requested_refresh = requested.refreshRate.denominator
          ? (int)(requested.refreshRate.numerator / requested.refreshRate.denominator)
          : 0;
        for (int i = 0; i < count; i++) {
          const SDL_DisplayMode* m = modes[i];
          if (!m)
            continue;
          float density = m->pixel_density > 0.0f ? m->pixel_density : 1.0f;
          uint32_t mw = uint32_t(double(m->w) * density + 0.5);
          uint32_t mh = uint32_t(double(m->h) * density + 0.5);
          if (mw != requested.width || mh != requested.height)
            continue;
          int diff = requested_refresh
            ? (int)(m->refresh_rate + 0.5f) - requested_refresh : 0;
          if (diff < 0) diff = -diff;
          if (diff < best_diff) {
            best_diff = diff;
            out = *m;
            found = true;
          }
        }
        SDL_free(modes);
        return found;
      }

      static void convertMode(const SDL_DisplayMode& mode, WsiMode* pMode) {
        float density       = mode.pixel_density > 0.0f ? mode.pixel_density : 1.0f;
        pMode->width        = uint32_t(double(mode.w) * density + 0.5);
        pMode->height       = uint32_t(double(mode.h) * density + 0.5);
        if (mew4g_sdl_force_60hz && mew4g_sdl_force_60hz()) {
          pMode->refreshRate = WsiRational{ 60000, 1000 };
        } else {
          pMode->refreshRate = mode.refresh_rate_denominator
            ? WsiRational{ uint32_t(mode.refresh_rate_numerator), uint32_t(mode.refresh_rate_denominator) }
            : WsiRational{ uint32_t(mode.refresh_rate * 1000.0f), 1000 };
        }
        pMode->bitsPerPixel = roundToNextPow2(SDL_BITSPERPIXEL(mode.format));
        pMode->interlaced   = false;
      }

    };

    bool createSdl3Driver(WsiDriver** driver) {
      *driver = new Sdl3WsiDriver();
      return true;
    }

  }

  WsiBootstrap SDL3WSI = { "SDL3", createSdl3Driver };

}
