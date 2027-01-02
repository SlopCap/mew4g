// Graphics backend selection.
//
// mew4g ships DXVK (Vulkan) and DXVK-Sarek's dxgl OpenGL backend, and can use
// a WineD3D pair (d3d9.dll + wined3d.dll) dropped next to the executable when
// dxgl is disabled. The choice used to be explicit (--opengl or
// MEW4G_OPENGL/MEW4G_VULKAN); now it is detected once at startup: if there is
// an accelerated Vulkan physical device, use DXVK, otherwise fall back to
// OpenGL (dxgl when built in, else WineD3D). MEW4G_DISABLE_GL_FALLBACK skips
// the probe and keeps DXVK even when only a CPU Vulkan device is present.
// MEW4G_FORCE_GL / MEW4G_FORCE_OPENGL and MEW4G_FORCE_VK /
// MEW4G_FORCE_VULKAN still override the probe.

#include "bridge/gfx_backend.h"

#include "config.h"
#include "core/common.h"
#include "core/log.h"
#include "module/module.h"
#include "pe/pe_path.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <vulkan/vulkan.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef MEW4G_STATIC_MUSL
#include "bridge/sdl_dlopen.h"
#endif

static Mew4gGfxBackend g_backend = MEW4G_GFX_VULKAN;
// Resolved MEW4G_GL_FALLBACK_EXE, empty when the fallback boots the same exe.
static char g_alternate_exe[PATH_MAX];

static bool str_eq(const char* a, const char* b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static bool env_truthy(const char* name) {
    const char* v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

static void dirname_of(const char* path, char* out, usize cap) {
    const char* slash = strrchr(path, '/');
    if (!slash) {
        snprintf(out, cap, ".");
        return;
    }
    usize n = (usize)(slash - path);
    if (n == 0)
        n = 1;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

// Resolve MEW4G_GL_FALLBACK_EXE. A bare name lands next to the original
// executable (games keep their per-D3D-version builds together) or in the
// startup directory.
static bool resolve_alternate_exe(const char* exe_path, char* out, usize cap) {
    const char* name = mew4g_configured_gl_exe.path;
    if (!name[0])
        return false;
    char candidate[PATH_MAX];
    if (pe_path_lookup(name, candidate, sizeof(candidate))) {
        snprintf(out, cap, "%s", candidate);
        return true;
    }
    if (strchr(name, '/')) {
        if (realpath(name, candidate)) {
            snprintf(out, cap, "%s", candidate);
            return true;
        }
        return false;
    }
    if (exe_path && *exe_path) {
        char dir[512];
        dirname_of(exe_path, dir, sizeof(dir));
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, name);
        if (access(candidate, R_OK) == 0) {
            snprintf(out, cap, "%s", candidate);
            return true;
        }
    }
    if (realpath(name, candidate)) {
        snprintf(out, cap, "%s", candidate);
        return true;
    }
    return false;
}

static bool has_dll_file(const char* exe_path, const char* name) {
    char path[PATH_MAX];
    if (pe_path_lookup(name, path, sizeof(path)))
        return true;
    if (!exe_path)
        return false;
    char dir[512];
    dirname_of(exe_path, dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return access(path, R_OK) == 0;
}

// WineD3D is only usable when both DLLs are available to the loader. This
// matches the old --opengl auto-selection: the pair next to the executable or
// in MEW4G_PE_PATH.
static bool has_wined3d_pair(const char* exe_path) {
    if (!exe_path)
        return false;
    return has_dll_file(exe_path, "d3d9.dll") &&
           has_dll_file(exe_path, "wined3d.dll");
}

// Load the Vulkan loader through SDL, create a throwaway instance and check
// whether any enumerated physical device is not a CPU (llvmpipe, lavapipe and
// other software implementations report VK_PHYSICAL_DEVICE_TYPE_CPU).
static bool has_accelerated_vulkan(void) {
    // SDL_Vulkan_LoadLibrary requires the video subsystem (it also loads the
    // platform's Vulkan WSI library). ui_bridge_ensure_sdl() re-inits later
    // with gamepad support; SDL_Init is idempotent.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOG_WARN("gfx: SDL video init failed: %s", SDL_GetError());
        return false;
    }

    if (!SDL_Vulkan_LoadLibrary(NULL)) {
        LOG_WARN("gfx: Vulkan loader unavailable: %s", SDL_GetError());
        return false;
    }

    PFN_vkGetInstanceProcAddr gipa =
        (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    if (!gipa) {
        LOG_WARN("gfx: SDL returned no Vulkan vkGetInstanceProcAddr");
        SDL_Vulkan_UnloadLibrary();
        return false;
    }

    constexpr uint32_t kMaxProbeExts = 1024;
    VkExtensionProperties* exts =
        (VkExtensionProperties*)malloc(kMaxProbeExts * sizeof(VkExtensionProperties));

    VkApplicationInfo app;
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "mew4g";
    app.apiVersion = VK_API_VERSION_1_0;

    VkInstanceCreateInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;

    VkInstance instance = VK_NULL_HANDLE;
    VkResult create_result = VK_ERROR_INITIALIZATION_FAILED;
    uint32_t device_count = 0;
    bool accelerated = false;
    char device_names[8][VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint32_t device_types[8];
    uint32_t kept = 0;

    // These are host (glibc) entry points. In the static-musl build the whole
    // call block must run with the host %gs; no runtime/musl code is called
    // from inside it.
#ifdef MEW4G_STATIC_MUSL
    sdl_host_enter();
#endif
    PFN_vkCreateInstance create_instance =
        (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    if (create_instance)
        create_result = create_instance(&info, NULL, &instance);

    if (create_result == VK_SUCCESS && instance) {
        PFN_vkEnumeratePhysicalDevices enumerate_devices =
            (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
        PFN_vkGetPhysicalDeviceProperties get_properties =
            (PFN_vkGetPhysicalDeviceProperties)gipa(instance, "vkGetPhysicalDeviceProperties");
        PFN_vkEnumerateDeviceExtensionProperties enumerate_extensions =
            (PFN_vkEnumerateDeviceExtensionProperties)gipa(
                instance, "vkEnumerateDeviceExtensionProperties");

        if (enumerate_devices && get_properties) {
            if (enumerate_devices(instance, &device_count, NULL) != VK_SUCCESS)
                device_count = 0;
            VkPhysicalDevice devices[32];
            uint32_t count = device_count < ARRAY_SIZE(devices) ? device_count
                                                               : ARRAY_SIZE(devices);
            // VK_INCOMPLETE still fills the array with the first `count`
            // devices; those are enough to decide whether acceleration exists.
            VkResult devices_result =
                count ? enumerate_devices(instance, &count, devices) : VK_SUCCESS;
            if (devices_result == VK_SUCCESS || devices_result == VK_INCOMPLETE) {
                for (uint32_t i = 0; i < count && kept < ARRAY_SIZE(device_names); i++) {
                    VkPhysicalDeviceProperties props;
                    memset(&props, 0, sizeof(props));
                    get_properties(devices[i], &props);
                    for (usize c = 0; c < VK_MAX_PHYSICAL_DEVICE_NAME_SIZE; c++) {
                        device_names[kept][c] = props.deviceName[c];
                        if (!props.deviceName[c])
                            break;
                    }
                    device_names[kept][VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1] = 0;
                    device_types[kept] = (uint32_t)props.deviceType;

                    // It must also be able to present. A compute-only device
                    // without VK_KHR_swapchain cannot back a game window.
                    bool has_swapchain = false;
                    if (enumerate_extensions && exts) {
                        uint32_t ext_count = 0;
                        if (enumerate_extensions(devices[i], NULL, &ext_count, NULL) != VK_SUCCESS)
                            ext_count = 0;
                        uint32_t n = ext_count < kMaxProbeExts ? ext_count
                                                               : kMaxProbeExts;
                        VkResult ext_result =
                            n ? enumerate_extensions(devices[i], NULL, &n, exts)
                              : VK_SUCCESS;
                        if (ext_result == VK_SUCCESS || ext_result == VK_INCOMPLETE) {
                            for (uint32_t e = 0; e < n; e++) {
                                if (str_eq(exts[e].extensionName, "VK_KHR_swapchain")) {
                                    has_swapchain = true;
                                    break;
                                }
                            }
                        }
                    }

                    kept++;
                    if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU &&
                        has_swapchain)
                        accelerated = true;
                }
            }
        }

        PFN_vkDestroyInstance destroy_instance =
            (PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance");
        if (destroy_instance)
            destroy_instance(instance, NULL);
    }
#ifdef MEW4G_STATIC_MUSL
    sdl_host_leave();
#endif
    free(exts);
    SDL_Vulkan_UnloadLibrary();

    if (create_result != VK_SUCCESS) {
        LOG_WARN("gfx: vkCreateInstance failed (%d)", (int)create_result);
        return false;
    }

    for (uint32_t i = 0; i < kept; i++)
        LOG_DEBUG("gfx: Vulkan device %u: %s (type %u)", i, device_names[i],
                 device_types[i]);

    if (!accelerated)
        LOG_WARN("gfx: no accelerated Vulkan physical device (%u found)",
                 device_count);
    return accelerated;
}

void gfx_backend_init(const char* exe_path) {
    bool force_gl = env_truthy("MEW4G_FORCE_GL") ||
                    env_truthy("MEW4G_FORCE_OPENGL");
    bool force_vk = env_truthy("MEW4G_FORCE_VK") ||
                    env_truthy("MEW4G_FORCE_VULKAN");

#ifdef MEW4G_DISABLE_DXVK
    if (force_vk)
        LOG_WARN("gfx: FORCE_VK ignored because DXVK is disabled at build time");
    force_gl = true;
    force_vk = false;
#endif

    if (force_gl && force_vk) {
        LOG_WARN("gfx: both FORCE_GL and FORCE_VK set; preferring OpenGL");
        force_vk = false;
    }

    if (force_gl) {
        g_backend = MEW4G_GFX_OPENGL;
#ifdef MEW4G_DISABLE_DXVK
        LOG_INFO("gfx: using OpenGL (DXVK disabled at build time)");
#else
        LOG_INFO("gfx: OpenGL backend forced by MEW4G_FORCE_GL");
#endif
    } else if (force_vk) {
        g_backend = MEW4G_GFX_VULKAN;
        LOG_INFO("gfx: Vulkan backend forced by MEW4G_FORCE_VK");
    } else if (!MEW4G_DISABLE_GL_FALLBACK && has_accelerated_vulkan()) {
        g_backend = MEW4G_GFX_VULKAN;
        LOG_INFO("gfx: using Vulkan (DXVK)");
    } else if (MEW4G_DISABLE_GL_FALLBACK) {
        // No automatic fallback: keep DXVK even when the only provider is a
        // CPU/software one. has_accelerated_vulkan() is not even probed here.
        g_backend = MEW4G_GFX_VULKAN;
        LOG_INFO("gfx: using Vulkan (DXVK); OpenGL fallback disabled");
    } else {
        g_backend = MEW4G_GFX_OPENGL;
#ifdef MEW4G_DXGL
        LOG_WARN("gfx: no accelerated Vulkan device; using OpenGL (dxgl)");
#else
        LOG_WARN("gfx: no accelerated Vulkan device; using OpenGL (WineD3D)");
#endif
    }

    if (g_backend != MEW4G_GFX_OPENGL)
        return;

    if (MEW4G_DLL_OVERRIDES[0]) {
        // An explicit override wins; the caller knows which DLLs to use.
        LOG_INFO("gfx: OpenGL backend keeps the configured DLL overrides");
#ifdef MEW4G_DXGL
    } else {
        // The built-in DXVK-Sarek OpenGL backend runs on the runtime's
        // opengl32/gdi32/user32 implementations; no WineD3D DLLs are needed.
        LOG_INFO("gfx: using the built-in OpenGL backend (dxgl)");
    }
#else
    } else if (has_wined3d_pair(exe_path)) {
        module_add_native_override("d3d9");
        LOG_INFO("gfx: using the WineD3D DLLs next to the executable");
    } else if (force_gl) {
        LOG_ERROR("gfx: OpenGL forced but no WineD3D d3d9.dll/wined3d.dll "
                  "next to the executable");
    } else {
        LOG_WARN("gfx: no WineD3D d3d9.dll/wined3d.dll for the OpenGL fallback; "
                 "keeping DXVK");
        g_backend = MEW4G_GFX_VULKAN;
        g_alternate_exe[0] = 0;
        return;
    }
#endif

    // Any OpenGL path - forced or automatic - boots MEW4G_GL_FALLBACK_EXE if
    // it is configured. Games that ship separate DX9 and DX10/11 executables
    // need the DX9 one for the WineD3D backend regardless of why it was chosen.
    if (mew4g_configured_gl_exe.path[0]) {
        if (resolve_alternate_exe(exe_path, g_alternate_exe, sizeof(g_alternate_exe)))
            LOG_INFO("gfx: OpenGL boots the alternate executable %s", g_alternate_exe);
        else
            LOG_WARN("gfx: MEW4G_GL_FALLBACK_EXE \"%s\" not found; booting the "
                     "same executable", MEW4G_GL_FALLBACK_EXE);
    }

    //prefer_x11_for_opengl(); PORCAMADONNA I DIDN'T WANT THIS, FUCKING AGENTS
}

Mew4gGfxBackend gfx_backend(void) {
    return g_backend;
}

bool gfx_backend_is_opengl(void) {
    return g_backend == MEW4G_GFX_OPENGL;
}

bool gfx_backend_is_vulkan(void) {
    return g_backend == MEW4G_GFX_VULKAN;
}

const char* gfx_backend_alternate_exe(void) {
    return g_alternate_exe[0] ? g_alternate_exe : nullptr;
}
