#include "win32/winmm.h"
#include "win32/waveout.h"
#include "win32/win32.h"
#include "bridge/gamepad.h"
#include "bridge/audio_out.h"
#include "bridge/redbook.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/time.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "core/sync.h"

struct MMTIME {
    u32 wType;
    union {
        u32 ms;
        u32 sample;
        u32 cb;
        u32 ticks;
        struct { u8 hour, min, sec, frame, fps, dummy, pad[2]; } smpte;
        struct { u32 songptrpos; } midi;
    } u;
};

struct TIMECAPS {
    u32 wPeriodMin;
    u32 wPeriodMax;
};

constexpr u32 TIME_MS = 1;

// ── Multimedia / MCI constants ────────────────────────────────────────────
constexpr u32 MMSYSERR_NOERROR   = 0;
constexpr u32 MMSYSERR_BADDEVICEID = 2;
constexpr u32 MMSYSERR_INVALHANDLE = 5;
constexpr u32 MMSYSERR_INVALPARAM = 11;
constexpr u32 MMSYSERR_INVALHANDLE_ = MMSYSERR_INVALHANDLE;

constexpr u32 MCIERR_INVALID_DEVICE_ID    = 257;
constexpr u32 MCIERR_OUT_OF_MEMORY        = 264;
constexpr u32 MCIERR_UNSUPPORTED_FUNCTION = 274;
constexpr u32 MCIERR_INVALID_DEVICE_NAME  = 263;
constexpr u32 MCIERR_UNRECOGNIZED_COMMAND = 289;

constexpr u32 MCI_OPEN    = 0x0803;
constexpr u32 MCI_CLOSE   = 0x0804;
constexpr u32 MCI_PLAY    = 0x0806;
constexpr u32 MCI_SEEK    = 0x0807;
constexpr u32 MCI_STOP    = 0x0808;
constexpr u32 MCI_PAUSE   = 0x0809;
constexpr u32 MCI_SET     = 0x080d;
constexpr u32 MCI_STATUS  = 0x0814;
constexpr u32 MCI_RESUME  = 0x0855;

constexpr u32 MCI_NOTIFY          = 0x00000001;
constexpr u32 MCI_WAIT            = 0x00000002;
constexpr u32 MCI_FROM            = 0x00000004;
constexpr u32 MCI_TO              = 0x00000008;
constexpr u32 MCI_SEEK_TO_START   = 0x00000100;
constexpr u32 MCI_SEEK_TO_END     = 0x00000200;
constexpr u32 MCI_STATUS_ITEM     = 0x00000100;
constexpr u32 MCI_OPEN_ELEMENT    = 0x00000200;
constexpr u32 MCI_OPEN_ALIAS      = 0x00000400;
constexpr u32 MCI_SET_TIME_FORMAT = 0x00000400;
constexpr u32 MCI_OPEN_TYPE_ID    = 0x00001000;
constexpr u32 MCI_OPEN_TYPE       = 0x00002000;

constexpr u32 MCI_DEVTYPE_CD_AUDIO = 516;

constexpr u16 MCI_FORMAT_MILLISECONDS = 0;
constexpr u16 MCI_FORMAT_MSF          = 2;
constexpr u16 MCI_FORMAT_FRAMES       = 3;
constexpr u16 MCI_FORMAT_TMSF         = 10;

constexpr u32 MCI_STATUS_LENGTH            = 1;
constexpr u32 MCI_STATUS_POSITION          = 2;
constexpr u32 MCI_STATUS_NUMBER_OF_TRACKS  = 3;
constexpr u32 MCI_STATUS_MODE              = 4;
constexpr u32 MCI_STATUS_MEDIA_PRESENT     = 5;
constexpr u32 MCI_STATUS_TIME_FORMAT       = 6;
constexpr u32 MCI_STATUS_READY             = 7;
constexpr u32 MCI_STATUS_CURRENT_TRACK     = 8;

constexpr u32 MCI_MODE_STOP  = 525;
constexpr u32 MCI_MODE_PLAY  = 526;
constexpr u32 MCI_MODE_PAUSE = 529;

constexpr u32 MM_MCINOTIFY         = 0x3c9;
constexpr u32 MCI_NOTIFY_SUCCESSFUL = 0x0001;

constexpr u32 AUXCAPS_CDAUDIO  = 1;
constexpr u32 AUXCAPS_VOLUME   = 0x0001;
constexpr u32 AUXCAPS_LRVOLUME = 0x0002;

#define MCI_MAKE_MSF(m, s, f) \
    ((u32)(((u8)(m)) | ((u16)((u8)(s)) << 8) | ((u32)((u8)(f)) << 16)))
#define MCI_MAKE_TMSF(t, m, s, f) \
    ((u32)(((u8)(t)) | ((u16)((u8)(m)) << 8) | \
           ((u32)((u8)(s)) << 16) | ((u32)((u8)(f)) << 24)))
#define MCI_TMSF_TRACK(v) ((u8)(v))
#define MCI_MSF_MINUTE(v) ((u8)(v))
#define MCI_TMSF_MINUTE(v) ((u8)((v) >> 8))

struct MCI_OPEN_PARMSA {
    u32 dwCallback;
    u32 wDeviceID;
    const char* lpstrDeviceType;
    const char* lpstrElementName;
    const char* lpstrAlias;
};

struct MCI_OPEN_PARMSW {
    u32 dwCallback;
    u32 wDeviceID;
    const u16* lpstrDeviceType;
    const u16* lpstrElementName;
    const u16* lpstrAlias;
};

struct MCI_SET_PARMS {
    u32 dwCallback;
    u32 dwTimeFormat;
    u32 dwAudio;
};

struct MCI_PLAY_PARMS {
    u32 dwCallback;
    u32 dwFrom;
    u32 dwTo;
};

struct MCI_SEEK_PARMS {
    u32 dwCallback;
    u32 dwTo;
};

struct MCI_STATUS_PARMS {
    u32 dwCallback;
    u32 dwReturn;
    u32 dwItem;
    u32 dwTrack;
};

struct AUXCAPSA {
    u16 wMid;
    u16 wPid;
    u32 vDriverVersion;
    char szPname[32];
    u16 wTechnology;
    u16 wReserved1;
    u32 dwSupport;
};

extern "C" i32 MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);

// ── Device / playback state ───────────────────────────────────────────────
constexpr u32 kMaxMciDevices = 8;

struct MciDevice {
    bool open;
    u32 id;
    u16 time_format;
    char alias[64];
};

static MciDevice g_mci_devices[kMaxMciDevices];
static u32 g_mci_next_id = 1;
static int g_mci_current_track = 0;
static u32 g_aux_volume = 0xffffffffu;
static mew4g_mutex_t g_mci_lock = MEW4G_MUTEX_INITIALIZER;

static MciDevice* mci_find_id(u32 id) {
    for (u32 i = 0; i < kMaxMciDevices; i++) {
        if (g_mci_devices[i].open && g_mci_devices[i].id == id)
            return &g_mci_devices[i];
    }
    return nullptr;
}

static MciDevice* mci_first_open(void) {
    for (u32 i = 0; i < kMaxMciDevices; i++) {
        if (g_mci_devices[i].open)
            return &g_mci_devices[i];
    }
    return nullptr;
}

static MciDevice* mci_find_name(const char* name) {
    if (!name || !*name)
        return mci_first_open();
    char* end = nullptr;
    unsigned long id = strtoul(name, &end, 10);
    if (end && *end == 0)
        return mci_find_id((u32)id);
    for (u32 i = 0; i < kMaxMciDevices; i++) {
        if (g_mci_devices[i].open && strcasecmp(g_mci_devices[i].alias, name) == 0)
            return &g_mci_devices[i];
    }
    // MCI also accepts the device-type name in place of the alias; it resolves
    // to the default (first opened) CD audio device.
    if (strcasecmp(name, "cdaudio") == 0 || strcasecmp(name, "cd") == 0)
        return mci_first_open();
    return nullptr;
}

static MciDevice* mci_alloc_device(const char* alias) {
    for (u32 i = 0; i < kMaxMciDevices; i++) {
        if (!g_mci_devices[i].open) {
            memset(&g_mci_devices[i], 0, sizeof(g_mci_devices[i]));
            g_mci_devices[i].open = true;
            g_mci_devices[i].id = g_mci_next_id++;
            g_mci_devices[i].time_format = MCI_FORMAT_TMSF;
            if (alias && *alias)
                strncpy(g_mci_devices[i].alias, alias,
                        sizeof(g_mci_devices[i].alias) - 1);
            return &g_mci_devices[i];
        }
    }
    return nullptr;
}

static void mci_close_device(MciDevice* dev) {
    if (!dev)
        return;
    redbook_stop();
    g_mci_current_track = 0;
    memset(dev, 0, sizeof(*dev));
}

static bool host_file_ok(const char* path, char* out, usize cap) {
    if (!path || !*path)
        return false;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        strncpy(out, path, cap - 1);
        out[cap - 1] = 0;
        return true;
    }
    char ci[1024];
    if (vfs_case_insensitive_lookup(path, ci, sizeof(ci)) &&
        stat(ci, &st) == 0 && S_ISREG(st.st_mode)) {
        strncpy(out, ci, cap - 1);
        out[cap - 1] = 0;
        return true;
    }
    return false;
}

static void dir_name(const char* path, char* out, usize cap) {
    usize n = path ? strlen(path) : 0;
    while (n > 0 && path[n - 1] != '/' && path[n - 1] != '\\')
        n--;
    if (n == 0) {
        snprintf(out, cap, ".");
        return;
    }
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

static bool try_host_dir(const char* base, const char* rel,
                         char* out, usize cap) {
    char candidate[1024];
    snprintf(candidate, sizeof(candidate), "%s/%s", base, rel);
    return host_file_ok(candidate, out, cap);
}

static bool try_vfs_path(const char* win_path, char* out, usize cap) {
    char host[1024];
    if (!vfs_resolve(win_path, host, sizeof(host), false))
        return false;
    return host_file_ok(host, out, cap);
}

static bool find_redbook_track(int track, char* out, usize cap) {
    char rel[64];
    snprintf(rel, sizeof(rel), "MUSIC/track%02d.flac", track);

    Module* main_mod = module_main();
    if (main_mod && main_mod->path[0]) {
        char base[512];
        dir_name(main_mod->path, base, sizeof(base));
        if (try_host_dir(base, rel, out, cap))
            return true;
    }

    char cwd[512];
    if (getcwd(cwd, sizeof(cwd)) && try_host_dir(cwd, rel, out, cap))
        return true;

    char win_path[512];
    snprintf(win_path, sizeof(win_path), "C:\\gamedir\\%s", rel);
    // convert forward slashes for the VFS
    for (char* p = win_path; *p; p++)
        if (*p == '/') *p = '\\';
    if (try_vfs_path(win_path, out, cap))
        return true;

    snprintf(win_path, sizeof(win_path), "%s", rel);
    for (char* p = win_path; *p; p++)
        if (*p == '/') *p = '\\';
    return try_vfs_path(win_path, out, cap);
}

static u32 mci_time_value(u16 format, int track, int ms) {
    if (ms < 0)
        ms = 0;
    int total_frames = ms * 75 / 1000;
    int frames = total_frames % 75;
    int total_seconds = total_frames / 75;
    int seconds = total_seconds % 60;
    int minutes = total_seconds / 60;

    switch (format) {
    case MCI_FORMAT_MILLISECONDS:
        return (u32)ms;
    case MCI_FORMAT_FRAMES:
        return (u32)total_frames;
    case MCI_FORMAT_MSF:
        return MCI_MAKE_MSF(minutes, seconds, frames);
    case MCI_FORMAT_TMSF:
    default:
        return MCI_MAKE_TMSF(track, minutes, seconds, frames);
    }
}

static u32 mci_status(MciDevice* dev, u32 item, u32* value) {
    if (!dev || !value)
        return MCIERR_INVALID_DEVICE_ID;

    switch (item) {
    case MCI_STATUS_MODE:
        if (redbook_is_paused())
            *value = MCI_MODE_PAUSE;
        else if (redbook_is_playing())
            *value = MCI_MODE_PLAY;
        else
            *value = MCI_MODE_STOP;
        return MMSYSERR_NOERROR;

    case MCI_STATUS_CURRENT_TRACK:
        *value = (u32)(g_mci_current_track > 0 ? g_mci_current_track : 1);
        return MMSYSERR_NOERROR;

    case MCI_STATUS_NUMBER_OF_TRACKS:
        *value = 99;
        return MMSYSERR_NOERROR;

    case MCI_STATUS_POSITION:
        *value = mci_time_value(dev->time_format,
                                g_mci_current_track > 0 ? g_mci_current_track : 1,
                                redbook_position_ms());
        return MMSYSERR_NOERROR;

    case MCI_STATUS_LENGTH:
        *value = mci_time_value(dev->time_format,
                                g_mci_current_track > 0 ? g_mci_current_track : 1,
                                redbook_duration_ms());
        return MMSYSERR_NOERROR;

    case MCI_STATUS_MEDIA_PRESENT:
    case MCI_STATUS_READY:
        *value = 1;
        return MMSYSERR_NOERROR;

    case MCI_STATUS_TIME_FORMAT:
        *value = dev->time_format;
        return MMSYSERR_NOERROR;

    default:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
}

static void mci_notify(u32 callback, u32 device_id) {
    if (callback)
        PostMessageA(callback, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, device_id);
}

static int mci_parse_track(u32 value) {
    int candidate = MCI_TMSF_TRACK(value);
    if (candidate >= 1 && candidate <= 99)
        return candidate;
    return g_mci_current_track > 0 ? g_mci_current_track : 1;
}

static u32 mci_play(MciDevice* dev, u32 flags, u32 from, u32 to, u32 callback) {
    if (!dev)
        return MCIERR_INVALID_DEVICE_ID;

    int track = (flags & MCI_FROM) ? mci_parse_track(from) :
                (g_mci_current_track > 0 ? g_mci_current_track : 1);
    bool loop = (flags & MCI_TO) == 0;

    char path[1024];
    if (!find_redbook_track(track, path, sizeof(path)))
        return MCIERR_UNSUPPORTED_FUNCTION;

    if (!redbook_play_file(path, loop ? -1 : 0))
        return MCIERR_UNSUPPORTED_FUNCTION;

    g_mci_current_track = track;
    LOG_DEBUG("winmm: redbook track %d -> %s", track, path);
    if (flags & MCI_NOTIFY)
        mci_notify(callback, dev->id);
    return MMSYSERR_NOERROR;
}

static u32 mci_seek(MciDevice* dev, u32 flags, u32 to) {
    if (!dev)
        return MCIERR_INVALID_DEVICE_ID;

    int target = g_mci_current_track > 0 ? g_mci_current_track : 1;
    if (flags & MCI_TO)
        target = mci_parse_track(to);

    char path[1024];
    if (!find_redbook_track(target, path, sizeof(path)))
        return MCIERR_UNSUPPORTED_FUNCTION;

    if (!redbook_play_file(path, -1))
        return MCIERR_UNSUPPORTED_FUNCTION;
    g_mci_current_track = target;
    return MMSYSERR_NOERROR;
}

// ── mciSendCommandA ───────────────────────────────────────────────────────
static u32 mci_send_command(u32 device_id, u32 msg, u32 param1, u32 param2) {
    switch (msg) {
    case MCI_OPEN: {
        MCI_OPEN_PARMSA* p = (MCI_OPEN_PARMSA*)(uptr)param2;
        if (!p)
            return MCIERR_OUT_OF_MEMORY;

        if (param1 & MCI_OPEN_TYPE) {
            if (param1 & MCI_OPEN_TYPE_ID) {
                u16 devtype = (u16)(uptr)p->lpstrDeviceType;
                if (devtype != MCI_DEVTYPE_CD_AUDIO)
                    return MCIERR_UNSUPPORTED_FUNCTION;
            } else if (!p->lpstrDeviceType ||
                       strcasecmp(p->lpstrDeviceType, "cdaudio") != 0) {
                return MCIERR_UNSUPPORTED_FUNCTION;
            }
        }

        const char* alias = (param1 & MCI_OPEN_ALIAS) ? p->lpstrAlias : nullptr;
        MciDevice* dev = mci_alloc_device(alias);
        if (!dev)
            return MCIERR_OUT_OF_MEMORY;
        p->wDeviceID = dev->id;
        return MMSYSERR_NOERROR;
    }

    case MCI_CLOSE: {
        MciDevice* dev = mci_find_id(device_id);
        if (!dev)
            return MCIERR_INVALID_DEVICE_ID;
        mci_close_device(dev);
        return MMSYSERR_NOERROR;
    }

    case MCI_SET: {
        MciDevice* dev = mci_find_id(device_id);
        MCI_SET_PARMS* p = (MCI_SET_PARMS*)(uptr)param2;
        if (!dev)
            return MCIERR_INVALID_DEVICE_ID;
        if (p && (param1 & MCI_SET_TIME_FORMAT))
            dev->time_format = (u16)p->dwTimeFormat;
        return MMSYSERR_NOERROR;
    }

    case MCI_PLAY: {
        MciDevice* dev = mci_find_id(device_id);
        MCI_PLAY_PARMS* p = (MCI_PLAY_PARMS*)(uptr)param2;
        if (!dev)
            return MCIERR_INVALID_DEVICE_ID;
        if (!p)
            return MMSYSERR_INVALPARAM;
        return mci_play(dev, param1, p->dwFrom, p->dwTo, p->dwCallback);
    }

    case MCI_STOP: {
        if (!mci_find_id(device_id))
            return MCIERR_INVALID_DEVICE_ID;
        redbook_stop();
        return MMSYSERR_NOERROR;
    }

    case MCI_PAUSE: {
        if (!mci_find_id(device_id))
            return MCIERR_INVALID_DEVICE_ID;
        redbook_pause();
        return MMSYSERR_NOERROR;
    }

    case MCI_RESUME: {
        if (!mci_find_id(device_id))
            return MCIERR_INVALID_DEVICE_ID;
        if (redbook_is_paused())
            redbook_resume();
        else if (!redbook_is_playing() && g_mci_current_track > 0) {
            char path[1024];
            if (find_redbook_track(g_mci_current_track, path, sizeof(path)))
                redbook_play_file(path, -1);
        }
        return MMSYSERR_NOERROR;
    }

    case MCI_SEEK: {
        MciDevice* dev = mci_find_id(device_id);
        MCI_SEEK_PARMS* p = (MCI_SEEK_PARMS*)(uptr)param2;
        if (!dev)
            return MCIERR_INVALID_DEVICE_ID;
        if (param1 & MCI_SEEK_TO_END)
            return MMSYSERR_NOERROR;
        if (param1 & MCI_TO)
            return mci_seek(dev, param1, p ? p->dwTo : 0);
        if (param1 & MCI_SEEK_TO_START)
            return mci_seek(dev, 0, 0);
        return MMSYSERR_NOERROR;
    }

    case MCI_STATUS: {
        MciDevice* dev = mci_find_id(device_id);
        MCI_STATUS_PARMS* p = (MCI_STATUS_PARMS*)(uptr)param2;
        if (!dev)
            return MCIERR_INVALID_DEVICE_ID;
        if (!p || !(param1 & MCI_STATUS_ITEM))
            return MCIERR_UNSUPPORTED_FUNCTION;
        u32 value = 0;
        u32 err = mci_status(dev, p->dwItem, &value);
        if (err == MMSYSERR_NOERROR)
            p->dwReturn = value;
        return err;
    }

    default:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
}

extern "C" u32 MEW4GAPI mciSendCommandA(u32 device_id, u32 msg,
                                      u32 param1, u32 param2) {
    mew4g_mutex_lock(&g_mci_lock);
    u32 result = mci_send_command(device_id, msg, param1, param2);
    mew4g_mutex_unlock(&g_mci_lock);
    return result;
}

// ── mciSendCommandW ───────────────────────────────────────────────────────
// Only MCI_OPEN carries strings, so everything else shares the ANSI path.
static u32 mci_send_command_w(u32 device_id, u32 msg, u32 param1, u32 param2) {
    if (msg != MCI_OPEN)
        return mci_send_command(device_id, msg, param1, param2);

    MCI_OPEN_PARMSW* pw = (MCI_OPEN_PARMSW*)(uptr)param2;
    if (!pw)
        return MCIERR_OUT_OF_MEMORY;

    char devtype[64] = {};
    char element[1024] = {};
    char alias[64] = {};

    MCI_OPEN_PARMSA pa = {};
    pa.dwCallback = pw->dwCallback;
    // MCI_OPEN_TYPE_ID smuggles the device-type constant through the pointer.
    // Only dereference string pointers when their corresponding flags are set.
    if (param1 & MCI_OPEN_TYPE_ID) {
        pa.lpstrDeviceType = (const char*)pw->lpstrDeviceType;
    } else if ((param1 & MCI_OPEN_TYPE) && pw->lpstrDeviceType) {
        utf16_to_utf8(pw->lpstrDeviceType, -1, devtype, sizeof(devtype));
        pa.lpstrDeviceType = devtype;
    }
    if ((param1 & MCI_OPEN_ELEMENT) && !(param1 & 0x00000800u /* MCI_OPEN_ELEMENT_ID */) &&
        pw->lpstrElementName) {
        utf16_to_utf8(pw->lpstrElementName, -1, element, sizeof(element));
        pa.lpstrElementName = element;
    } else if (param1 & 0x00000800u /* MCI_OPEN_ELEMENT_ID */) {
        pa.lpstrElementName = (const char*)pw->lpstrElementName;
    }
    if ((param1 & MCI_OPEN_ALIAS) && pw->lpstrAlias) {
        utf16_to_utf8(pw->lpstrAlias, -1, alias, sizeof(alias));
        pa.lpstrAlias = alias;
    }

    u32 result = mci_send_command(device_id, msg, param1, (u32)(uptr)&pa);
    pw->wDeviceID = pa.wDeviceID;
    return result;
}

extern "C" u32 MEW4GAPI mciSendCommandW(u32 device_id, u32 msg,
                                      u32 param1, u32 param2) {
    mew4g_mutex_lock(&g_mci_lock);
    u32 result = mci_send_command_w(device_id, msg, param1, param2);
    mew4g_mutex_unlock(&g_mci_lock);
    return result;
}

// ── Minimal mciSendStringA parser ─────────────────────────────────────────
static int mci_next_token(const char** cursor, char* out, usize cap) {
    const char* p = *cursor;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p) {
        *cursor = p;
        return 0;
    }
    usize n = 0;
    if (*p == '"' || *p == '\'') {
        char quote = *p++;
        while (*p && *p != quote) {
            if (n + 1 < cap)
                out[n++] = *p;
            p++;
        }
        if (*p == quote)
            p++;
    } else {
        while (*p && *p != ' ' && *p != '\t') {
            if (n + 1 < cap)
                out[n++] = *p;
            p++;
        }
    }
    out[n] = 0;
    *cursor = p;
    return 1;
}

static u16 mci_parse_time_format(const char* text) {
    if (!text)
        return MCI_FORMAT_TMSF;
    if (strcasecmp(text, "msf") == 0)
        return MCI_FORMAT_MSF;
    if (strcasecmp(text, "tmsf") == 0)
        return MCI_FORMAT_TMSF;
    if (strcasecmp(text, "milliseconds") == 0 || strcasecmp(text, "ms") == 0)
        return MCI_FORMAT_MILLISECONDS;
    if (strcasecmp(text, "frames") == 0)
        return MCI_FORMAT_FRAMES;
    return MCI_FORMAT_TMSF;
}

static int mci_parse_track_text(const char* text, u16 format) {
    if (!text)
        return 0;
    if (format == MCI_FORMAT_TMSF) {
        const char* colon = strchr(text, ':');
        if (colon) {
            char first[16];
            usize n = (usize)(colon - text);
            if (n >= sizeof(first))
                n = sizeof(first) - 1;
            memcpy(first, text, n);
            first[n] = 0;
            return atoi(first);
        }
    }
    return atoi(text);
}

static void mci_format_status_text(u32 item, u32 value, u16 format,
                                   char* out, usize cap) {
    switch (item) {
    case MCI_STATUS_MODE:
        if (value == MCI_MODE_PLAY)
            snprintf(out, cap, "playing");
        else if (value == MCI_MODE_PAUSE)
            snprintf(out, cap, "paused");
        else if (value == MCI_MODE_STOP)
            snprintf(out, cap, "stopped");
        else
            snprintf(out, cap, "%u", value);
        break;
    case MCI_STATUS_POSITION:
    case MCI_STATUS_LENGTH:
        if (format == MCI_FORMAT_TMSF) {
            snprintf(out, cap, "%u:%02u:%02u:%02u",
                     (unsigned)(value & 0xff),
                     (unsigned)((value >> 8) & 0xff),
                     (unsigned)((value >> 16) & 0xff),
                     (unsigned)((value >> 24) & 0xff));
        } else if (format == MCI_FORMAT_MSF) {
            snprintf(out, cap, "%02u:%02u:%02u",
                     (unsigned)(value & 0xff),
                     (unsigned)((value >> 8) & 0xff),
                     (unsigned)((value >> 16) & 0xff));
        } else {
            snprintf(out, cap, "%u", value);
        }
        break;
    default:
        snprintf(out, cap, "%u", value);
        break;
    }
}

static u32 mci_send_string(const char* command, char* ret, u32 ret_len, u32 callback) {
    if (ret && ret_len)
        ret[0] = 0;
    if (!command)
        return MCIERR_UNRECOGNIZED_COMMAND;

    const char* cursor = command;
    char verb[32], dev_name[64], arg1[64], arg2[64], arg3[64];
    if (!mci_next_token(&cursor, verb, sizeof(verb)))
        return MCIERR_UNRECOGNIZED_COMMAND;

    if (strcasecmp(verb, "open") == 0) {
        if (!mci_next_token(&cursor, arg1, sizeof(arg1)))
            return MCIERR_UNRECOGNIZED_COMMAND;
        char alias[64] = {};
        if (mci_next_token(&cursor, arg2, sizeof(arg2))) {
            if (strcasecmp(arg2, "alias") == 0)
                mci_next_token(&cursor, alias, sizeof(alias));
        }
        if (strcasecmp(arg1, "cdaudio") != 0 && atoi(arg1) != (int)MCI_DEVTYPE_CD_AUDIO)
            return MCIERR_UNSUPPORTED_FUNCTION;
        MciDevice* dev = mci_alloc_device(alias);
        return dev ? MMSYSERR_NOERROR : MCIERR_OUT_OF_MEMORY;
    }

    if (strcasecmp(verb, "close") == 0) {
        if (!mci_next_token(&cursor, dev_name, sizeof(dev_name)))
            return MCIERR_INVALID_DEVICE_NAME;
        if (strcasecmp(dev_name, "all") == 0) {
            for (u32 i = 0; i < kMaxMciDevices; i++) {
                if (g_mci_devices[i].open)
                    mci_close_device(&g_mci_devices[i]);
            }
            return MMSYSERR_NOERROR;
        }
        MciDevice* dev = mci_find_name(dev_name);
        if (!dev)
            return MCIERR_INVALID_DEVICE_NAME;
        mci_close_device(dev);
        return MMSYSERR_NOERROR;
    }

    if (!mci_next_token(&cursor, dev_name, sizeof(dev_name)))
        return MCIERR_INVALID_DEVICE_NAME;
    MciDevice* dev = mci_find_name(dev_name);
    if (!dev)
        return MCIERR_INVALID_DEVICE_NAME;

    if (strcasecmp(verb, "play") == 0) {
        u32 flags = 0;
        u32 from = 0;
        bool has_to = false;
        u32 to = 0;
        while (mci_next_token(&cursor, arg1, sizeof(arg1))) {
            if (strcasecmp(arg1, "from") == 0) {
                if (mci_next_token(&cursor, arg2, sizeof(arg2))) {
                    from = mci_time_value(dev->time_format,
                                          mci_parse_track_text(arg2, dev->time_format), 0);
                    flags |= MCI_FROM;
                }
            } else if (strcasecmp(arg1, "to") == 0) {
                if (mci_next_token(&cursor, arg2, sizeof(arg2))) {
                    to = mci_time_value(dev->time_format,
                                        mci_parse_track_text(arg2, dev->time_format), 0);
                    has_to = true;
                }
            } else if (strcasecmp(arg1, "notify") == 0) {
                flags |= MCI_NOTIFY;
            }
        }
        if (has_to)
            flags |= MCI_TO;
        return mci_play(dev, flags, from, to, callback);
    }

    if (strcasecmp(verb, "stop") == 0) {
        redbook_stop();
        return MMSYSERR_NOERROR;
    }
    if (strcasecmp(verb, "pause") == 0) {
        redbook_pause();
        return MMSYSERR_NOERROR;
    }
    if (strcasecmp(verb, "resume") == 0) {
        if (redbook_is_paused())
            redbook_resume();
        else if (!redbook_is_playing() && g_mci_current_track > 0) {
            char path[1024];
            if (find_redbook_track(g_mci_current_track, path, sizeof(path)))
                redbook_play_file(path, -1);
        }
        return MMSYSERR_NOERROR;
    }

    if (strcasecmp(verb, "set") == 0) {
        if (!mci_next_token(&cursor, arg1, sizeof(arg1)))
            return MCIERR_UNRECOGNIZED_COMMAND;
        if (strcasecmp(arg1, "time") == 0) {
            if (mci_next_token(&cursor, arg2, sizeof(arg2)) &&
                strcasecmp(arg2, "format") == 0 &&
                mci_next_token(&cursor, arg3, sizeof(arg3))) {
                dev->time_format = mci_parse_time_format(arg3);
            }
        }
        return MMSYSERR_NOERROR;
    }

    if (strcasecmp(verb, "seek") == 0) {
        if (!mci_next_token(&cursor, arg1, sizeof(arg1)))
            return MCIERR_UNRECOGNIZED_COMMAND;
        if (strcasecmp(arg1, "to") == 0) {
            if (!mci_next_token(&cursor, arg2, sizeof(arg2)))
                return MCIERR_UNRECOGNIZED_COMMAND;
            if (strcasecmp(arg2, "start") == 0)
                return mci_seek(dev, 0, 0);
            if (strcasecmp(arg2, "end") == 0)
                return MMSYSERR_NOERROR;
            u32 target = mci_time_value(dev->time_format,
                                        mci_parse_track_text(arg2, dev->time_format), 0);
            return mci_seek(dev, MCI_TO, target);
        }
        return MMSYSERR_NOERROR;
    }

    if (strcasecmp(verb, "status") == 0) {
        if (!mci_next_token(&cursor, arg1, sizeof(arg1)))
            return MCIERR_UNRECOGNIZED_COMMAND;
        u32 item = 0;
        if (strcasecmp(arg1, "mode") == 0) {
            item = MCI_STATUS_MODE;
        } else if (strcasecmp(arg1, "position") == 0) {
            item = MCI_STATUS_POSITION;
        } else if (strcasecmp(arg1, "length") == 0) {
            item = MCI_STATUS_LENGTH;
        } else if (strcasecmp(arg1, "ready") == 0) {
            item = MCI_STATUS_READY;
        } else if (strcasecmp(arg1, "current") == 0) {
            if (!mci_next_token(&cursor, arg2, sizeof(arg2)) ||
                strcasecmp(arg2, "track") != 0)
                return MCIERR_UNRECOGNIZED_COMMAND;
            item = MCI_STATUS_CURRENT_TRACK;
        } else if (strcasecmp(arg1, "number") == 0) {
            if (!mci_next_token(&cursor, arg2, sizeof(arg2)) ||
                strcasecmp(arg2, "of") != 0 ||
                !mci_next_token(&cursor, arg3, sizeof(arg3)) ||
                strcasecmp(arg3, "tracks") != 0)
                return MCIERR_UNRECOGNIZED_COMMAND;
            item = MCI_STATUS_NUMBER_OF_TRACKS;
        } else if (strcasecmp(arg1, "time") == 0) {
            if (!mci_next_token(&cursor, arg2, sizeof(arg2)) ||
                strcasecmp(arg2, "format") != 0)
                return MCIERR_UNRECOGNIZED_COMMAND;
            item = MCI_STATUS_TIME_FORMAT;
        } else {
            return MCIERR_UNRECOGNIZED_COMMAND;
        }

        u32 value = 0;
        u32 err = mci_status(dev, item, &value);
        if (err != MMSYSERR_NOERROR)
            return err;
        if (ret && ret_len)
            mci_format_status_text(item, value, dev->time_format, ret, ret_len);
        return MMSYSERR_NOERROR;
    }

    return MCIERR_UNRECOGNIZED_COMMAND;
}

extern "C" u32 MEW4GAPI mciSendStringA(const char* command, char* ret,
                                     u32 ret_len, u32 callback) {
    mew4g_mutex_lock(&g_mci_lock);
    // The callback is the window that receives MM_MCINOTIFY for the "notify"
    // flag, exactly as mciSendCommand's MCI_NOTIFY does.
    u32 result = mci_send_string(command, ret, ret_len, callback);
    mew4g_mutex_unlock(&g_mci_lock);
    return result;
}

extern "C" u32 MEW4GAPI mciSendStringW(const u16* command, u16* ret,
                                     u32 ret_len, u32 callback) {
    char cmd_utf8[1024];
    char ret_utf8[512] = {};
    if (!command)
        return MCIERR_UNRECOGNIZED_COMMAND;
    utf16_to_utf8(command, -1, cmd_utf8, sizeof(cmd_utf8));

    mew4g_mutex_lock(&g_mci_lock);
    u32 result = mci_send_string(cmd_utf8, ret_utf8, sizeof(ret_utf8), callback);
    mew4g_mutex_unlock(&g_mci_lock);

    if (ret && ret_len)
        utf8_to_utf16(ret_utf8, -1, ret, (i32)ret_len);
    return result;
}

extern "C" i32 MEW4GAPI mciGetErrorStringA(u32 error, char* buffer, u32 length) {
    const char* text = nullptr;
    switch (error) {
    case MMSYSERR_NOERROR: text = "No error"; break;
    case MCIERR_INVALID_DEVICE_ID: text = "Invalid MCI device ID"; break;
    case MCIERR_OUT_OF_MEMORY: text = "Out of memory"; break;
    case MCIERR_UNSUPPORTED_FUNCTION: text = "Unsupported MCI function"; break;
    case MCIERR_INVALID_DEVICE_NAME: text = "Invalid MCI device name"; break;
    case MCIERR_UNRECOGNIZED_COMMAND: text = "Unrecognized MCI command"; break;
    default: return 0;
    }
    if (buffer && length) {
        strncpy(buffer, text, length - 1);
        buffer[length - 1] = 0;
    }
    return 1;
}

extern "C" i32 MEW4GAPI mciGetErrorStringW(u32 error, u16* buffer, u32 length) {
    char text[256] = {};
    i32 ok = mciGetErrorStringA(error, text, sizeof(text));
    if (ok && buffer && length)
        utf8_to_utf16(text, -1, buffer, (i32)length);
    return ok;
}

// ── AUX / CD volume ───────────────────────────────────────────────────────
extern "C" u32 MEW4GAPI auxGetNumDevs(void) {
    return 1;
}

extern "C" u32 MEW4GAPI auxGetDevCapsA(u32 device_id, AUXCAPSA* caps, u32 size) {
    if (!caps)
        return MMSYSERR_INVALPARAM;
    if (device_id != 0)
        return MMSYSERR_BADDEVICEID;
    AUXCAPSA info = {};
    info.wMid = 1;
    info.wPid = 1;
    info.vDriverVersion = 1;
    strncpy(info.szPname, "CD Drive", sizeof(info.szPname) - 1);
    info.wTechnology = AUXCAPS_CDAUDIO;
    info.dwSupport = AUXCAPS_VOLUME | AUXCAPS_LRVOLUME;
    u32 copy = size < sizeof(info) ? size : (u32)sizeof(info);
    memcpy(caps, &info, copy);
    return MMSYSERR_NOERROR;
}

extern "C" u32 MEW4GAPI auxSetVolume(u32 device_id, u32 volume) {
    (void)device_id;
    g_aux_volume = volume;
    redbook_set_volume((u16)(volume & 0xffff), (u16)(volume >> 16));
    return MMSYSERR_NOERROR;
}

extern "C" u32 MEW4GAPI auxGetVolume(u32 device_id, u32* volume) {
    (void)device_id;
    if (!volume)
        return MMSYSERR_INVALPARAM;
    *volume = g_aux_volume;
    return MMSYSERR_NOERROR;
}


// ── Joystick / gamepad ────────────────────────────────────────────────────
constexpr u32 JOYERR_NOERROR   = 0;
constexpr u32 JOYERR_PARMS     = 165;
constexpr u32 JOYERR_NOCANDO   = 166;
constexpr u32 JOYERR_UNPLUGGED = 167;

constexpr u32 JOY_POVCENTERED = 0x0000ffff;

constexpr u32 JOY_RETURNX         = 0x00000001;
constexpr u32 JOY_RETURNY         = 0x00000002;
constexpr u32 JOY_RETURNZ         = 0x00000004;
constexpr u32 JOY_RETURNR         = 0x00000008;
constexpr u32 JOY_RETURNU         = 0x00000010;
constexpr u32 JOY_RETURNV         = 0x00000020;
constexpr u32 JOY_RETURNPOV       = 0x00000040;
constexpr u32 JOY_RETURNBUTTONS   = 0x00000080;

constexpr u16 JOY_BUTTON1  = 0x0001;
constexpr u16 JOY_BUTTON2  = 0x0002;
constexpr u16 JOY_BUTTON3  = 0x0004;
constexpr u16 JOY_BUTTON4  = 0x0008;
constexpr u16 JOY_BUTTON5  = 0x0010;
constexpr u16 JOY_BUTTON6  = 0x0020;
constexpr u16 JOY_BUTTON7  = 0x0040;
constexpr u16 JOY_BUTTON8  = 0x0080;
constexpr u16 JOY_BUTTON9  = 0x0100;
constexpr u16 JOY_BUTTON10 = 0x0200;
constexpr u16 JOY_BUTTON11 = 0x0400;
constexpr u16 JOY_BUTTON12 = 0x0800;
constexpr u16 JOY_BUTTON13 = 0x1000;

constexpr u32 JOYCAPS_HASZ    = 0x0001;
constexpr u32 JOYCAPS_HASR    = 0x0002;
constexpr u32 JOYCAPS_HASU    = 0x0004;
constexpr u32 JOYCAPS_HASV    = 0x0008;
constexpr u32 JOYCAPS_HASPOV  = 0x0010;
constexpr u32 JOYCAPS_POV4DIR = 0x0020;

constexpr u32 MAXPNAMELEN = 32;
constexpr u32 MAX_JOYSTICKOEMVXDNAME = 260;

struct JOYINFO {
    u32 wXpos;
    u32 wYpos;
    u32 wZpos;
    u32 wButtons;
};

struct JOYINFOEX {
    u32 dwSize;
    u32 dwFlags;
    u32 dwXpos;
    u32 dwYpos;
    u32 dwZpos;
    u32 dwRpos;
    u32 dwUpos;
    u32 dwVpos;
    u32 dwButtons;
    u32 dwButtonNumber;
    u32 dwPOV;
    u32 dwReserved1;
    u32 dwReserved2;
};

struct JOYCAPSA {
    u16 wMid;
    u16 wPid;
    char szPname[MAXPNAMELEN];
    u32 wXmin, wXmax;
    u32 wYmin, wYmax;
    u32 wZmin, wZmax;
    u32 wNumButtons;
    u32 wPeriodMin, wPeriodMax;
    u32 wRmin, wRmax;
    u32 wUmin, wUmax;
    u32 wVmin, wVmax;
    u32 wCaps;
    u32 wMaxAxes;
    u32 wNumAxes;
    u32 wMaxButtons;
    char szRegKey[MAXPNAMELEN];
    char szOEMVxD[MAX_JOYSTICKOEMVXDNAME];
};

struct JOYCAPSW {
    u16 wMid;
    u16 wPid;
    u16 szPname[MAXPNAMELEN];
    u32 wXmin, wXmax;
    u32 wYmin, wYmax;
    u32 wZmin, wZmax;
    u32 wNumButtons;
    u32 wPeriodMin, wPeriodMax;
    u32 wRmin, wRmax;
    u32 wUmin, wUmax;
    u32 wVmin, wVmax;
    u32 wCaps;
    u32 wMaxAxes;
    u32 wNumAxes;
    u32 wMaxButtons;
    u16 szRegKey[MAXPNAMELEN];
    u16 szOEMVxD[MAX_JOYSTICKOEMVXDNAME];
};

constexpr i32 kJoyStickDeadzone = 8000;

static i32 apply_joy_deadzone(i32 value) {
    if (value > -kJoyStickDeadzone && value < kJoyStickDeadzone)
        return 0;
    if (value > 0)
        return (value - kJoyStickDeadzone) * 32767 / (32767 - kJoyStickDeadzone);
    return (value + kJoyStickDeadzone) * 32768 / (32768 - kJoyStickDeadzone);
}

static u32 joy_scale_axis(i32 value) {
    return (u32)(apply_joy_deadzone(value) + 32768);
}

static u32 joy_trigger_axis(u8 value) {
    return 32768u + (u32)value * 32767u / 255u;
}

static void joy_snapshot_data(const GamepadSnapshot& gp, u32* out_x, u32* out_y,
                              u32* out_z, u32* out_r, u32* out_u, u32* out_v,
                              u32* out_buttons, u32* out_pov) {
    u32 x = 32768, y = 32768, z = 32768, r = 32768;
    u32 uu = 32768, vv = 32768;
    u16 buttons = 0;
    u32 pov = JOY_POVCENTERED;

    if (gp.connected) {
        x = joy_scale_axis(gp.lx);
        y = joy_scale_axis(-(i32)gp.ly);
        z = joy_scale_axis(gp.rx);
        r = joy_scale_axis(-(i32)gp.ry);
        uu = joy_trigger_axis(gp.left_trigger);
        vv = joy_trigger_axis(gp.right_trigger);

        bool up = (gp.buttons & 0x0001) != 0;
        bool down = (gp.buttons & 0x0002) != 0;
        bool left = (gp.buttons & 0x0004) != 0;
        bool right = (gp.buttons & 0x0008) != 0;

        if (left) x = 0;
        if (right) x = 65535;
        if (up) y = 0;
        if (down) y = 65535;

        if (up && right) pov = 4500;
        else if (down && right) pov = 13500;
        else if (down && left) pov = 22500;
        else if (up && left) pov = 31500;
        else if (up) pov = 0;
        else if (right) pov = 9000;
        else if (down) pov = 18000;
        else if (left) pov = 27000;

        if (gp.buttons & 0x8000) buttons |= JOY_BUTTON1;  // Y
        if (gp.buttons & 0x2000) buttons |= JOY_BUTTON2;  // B
        if (gp.buttons & 0x4000) buttons |= JOY_BUTTON3;  // X
        if (gp.buttons & 0x1000) buttons |= JOY_BUTTON4;  // A
        if (gp.buttons & 0x0200) buttons |= JOY_BUTTON5;  // RB
        if (gp.buttons & 0x0100) buttons |= JOY_BUTTON6;  // LB
        if (gp.buttons & 0x0010) buttons |= JOY_BUTTON7;  // Start
        if (gp.left_trigger > 160) buttons |= JOY_BUTTON8;  // LT
        if (gp.right_trigger > 160) buttons |= JOY_BUTTON9; // RT
        if (gp.buttons & 0x0020) buttons |= JOY_BUTTON10; // Back
        if (gp.buttons & 0x0040) buttons |= JOY_BUTTON11; // LS
        if (gp.buttons & 0x0080) buttons |= JOY_BUTTON12; // RS
    }

    *out_x = x;
    *out_y = y;
    *out_z = z;
    *out_r = r;
    *out_u = uu;
    *out_v = vv;
    *out_buttons = buttons;
    *out_pov = pov;
}

static void fill_joy_caps(JOYCAPSA* caps, const char* name) {
    memset(caps, 0, sizeof(*caps));
    caps->wMid = 1;  // MM_MICROSOFT
    caps->wPid = 12; // MM_PCJOY
    const char* pad_name = name && *name ? name : "SDL Game Controller";
    usize pad_name_len = strlen(pad_name);
    if (pad_name_len >= sizeof(caps->szPname))
        pad_name_len = sizeof(caps->szPname) - 1;
    memcpy(caps->szPname, pad_name, pad_name_len);
    caps->szPname[pad_name_len] = 0;
    caps->wXmin = 0; caps->wXmax = 65535;
    caps->wYmin = 0; caps->wYmax = 65535;
    caps->wZmin = 0; caps->wZmax = 65535;
    caps->wRmin = 0; caps->wRmax = 65535;
    caps->wUmin = 0; caps->wUmax = 65535;
    caps->wVmin = 0; caps->wVmax = 65535;
    caps->wNumButtons = 12;
    caps->wPeriodMin = 1;
    caps->wPeriodMax = 1000;
    caps->wCaps = JOYCAPS_HASZ | JOYCAPS_HASR | JOYCAPS_HASU |
                  JOYCAPS_HASV | JOYCAPS_HASPOV | JOYCAPS_POV4DIR;
    caps->wMaxAxes = 6;
    caps->wNumAxes = 6;
    caps->wMaxButtons = 32;
}

static u32 joy_connected(u32 id, GamepadSnapshot* gp_out) {
    GamepadSnapshot gp = {};
    if (id >= kGamepadMaxSlots) {
        if (gp_out)
            *gp_out = gp;
        return JOYERR_UNPLUGGED;
    }
    bool connected = gamepad_get_snapshot(id, &gp);
    if (gp_out)
        *gp_out = gp;
    if (!connected)
        return JOYERR_UNPLUGGED;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyGetNumDevs(void) {
    // Report all gamepad slots so a guest that probes at startup can still pick
    // up controllers that are connected later (hotplug).
    return kGamepadMaxSlots;
}

extern "C" u32 MEW4GAPI joyGetPos(u32 id, JOYINFO* info) {
    if (id >= kGamepadMaxSlots || !info)
        return JOYERR_PARMS;
    GamepadSnapshot gp = {};
    u32 err = joy_connected(id, &gp);
    if (err != JOYERR_NOERROR)
        return err;

    u32 x, y, z, r, u, v, buttons, pov;
    joy_snapshot_data(gp, &x, &y, &z, &r, &u, &v, &buttons, &pov);
    info->wXpos = x;
    info->wYpos = y;
    info->wZpos = z;
    info->wButtons = buttons;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyGetPosEx(u32 id, JOYINFOEX* info) {
    if (id >= kGamepadMaxSlots || !info)
        return JOYERR_PARMS;
    if (info->dwSize < sizeof(JOYINFOEX))
        return JOYERR_PARMS;
    GamepadSnapshot gp = {};
    u32 err = joy_connected(id, &gp);
    if (err != JOYERR_NOERROR)
        return err;

    u32 x, y, z, r, u, v, buttons, pov;
    joy_snapshot_data(gp, &x, &y, &z, &r, &u, &v, &buttons, &pov);

    if (info->dwFlags & JOY_RETURNX) info->dwXpos = x;
    if (info->dwFlags & JOY_RETURNY) info->dwYpos = y;
    if (info->dwFlags & JOY_RETURNZ) info->dwZpos = z;
    if (info->dwFlags & JOY_RETURNR) info->dwRpos = r;
    if (info->dwFlags & JOY_RETURNU) info->dwUpos = u;
    if (info->dwFlags & JOY_RETURNV) info->dwVpos = v;
    if (info->dwFlags & JOY_RETURNBUTTONS) info->dwButtons = buttons;
    if (info->dwFlags & JOY_RETURNPOV) info->dwPOV = pov;

    u32 count = 0;
    for (u32 bits = buttons; bits; bits >>= 1)
        count += bits & 1;
    info->dwButtonNumber = count;
    info->dwReserved1 = 0;
    info->dwReserved2 = 0;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyGetDevCapsA(u32 id, JOYCAPSA* caps, u32 size) {
    if (!caps)
        return MMSYSERR_INVALPARAM;
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;

    GamepadSnapshot gp = {};
    if (!gamepad_get_snapshot(id, &gp))
        return JOYERR_UNPLUGGED;
    JOYCAPSA local;
    fill_joy_caps(&local, gp.name);
    u32 copy = size < sizeof(local) ? size : (u32)sizeof(local);
    memcpy(caps, &local, copy);
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyGetDevCapsW(u32 id, JOYCAPSW* caps, u32 size) {
    if (!caps)
        return MMSYSERR_INVALPARAM;
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;

    GamepadSnapshot gp = {};
    if (!gamepad_get_snapshot(id, &gp))
        return JOYERR_UNPLUGGED;
    JOYCAPSA a;
    fill_joy_caps(&a, gp.name);

    JOYCAPSW w = {};
    w.wMid = a.wMid;
    w.wPid = a.wPid;
    utf8_to_utf16(a.szPname, -1, w.szPname, MAXPNAMELEN);
    w.wXmin = a.wXmin; w.wXmax = a.wXmax;
    w.wYmin = a.wYmin; w.wYmax = a.wYmax;
    w.wZmin = a.wZmin; w.wZmax = a.wZmax;
    w.wNumButtons = a.wNumButtons;
    w.wPeriodMin = a.wPeriodMin; w.wPeriodMax = a.wPeriodMax;
    w.wRmin = a.wRmin; w.wRmax = a.wRmax;
    w.wUmin = a.wUmin; w.wUmax = a.wUmax;
    w.wVmin = a.wVmin; w.wVmax = a.wVmax;
    w.wCaps = a.wCaps;
    w.wMaxAxes = a.wMaxAxes;
    w.wNumAxes = a.wNumAxes;
    w.wMaxButtons = a.wMaxButtons;
    utf8_to_utf16(a.szRegKey, -1, w.szRegKey, MAXPNAMELEN);
    utf8_to_utf16(a.szOEMVxD, -1, w.szOEMVxD, MAX_JOYSTICKOEMVXDNAME);

    u32 copy = size < sizeof(w) ? size : (u32)sizeof(w);
    memcpy(caps, &w, copy);
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joySetCapture(u32 hwnd, u32 id, u32 period, i32 changed) {
    (void)hwnd; (void)period; (void)changed;
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyReleaseCapture(u32 id) {
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyGetThreshold(u32 id, u32* threshold) {
    if (!threshold)
        return MMSYSERR_INVALPARAM;
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;
    *threshold = 0;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joySetThreshold(u32 id, u32 threshold) {
    (void)threshold;
    if (id >= kGamepadMaxSlots)
        return JOYERR_PARMS;
    return JOYERR_NOERROR;
}

extern "C" u32 MEW4GAPI joyConfigChanged(u32 flags) {
    (void)flags;
    return JOYERR_NOERROR;
}

// ── Timing functions ──────────────────────────────────────────────────────
extern "C" {

u32 MEW4GAPI timeGetTime(void) {
    return time_get_tick_count();
}

constexpr u32 TIMERR_NOCANDO_ = 97;
constexpr u32 kMinPeriod = 1;
constexpr u32 kMaxPeriod = 1000;

u32 MEW4GAPI timeBeginPeriod(u32 period) {
    return period >= kMinPeriod && period <= kMaxPeriod ? 0 : TIMERR_NOCANDO_;
}

u32 MEW4GAPI timeEndPeriod(u32 period) {
    return period >= kMinPeriod && period <= kMaxPeriod ? 0 : TIMERR_NOCANDO_;
}

u32 MEW4GAPI timeGetSystemTime(MMTIME* time, u32 size) {
    if (!time)
        return TIMERR_NOCANDO_;
    if (size >= sizeof(*time)) {
        time->wType = TIME_MS;
        time->u.ms = time_get_tick_count();
    }
    return 0;
}

u32 MEW4GAPI timeGetDevCaps(TIMECAPS* caps, u32 size) {
    if (!caps || size < sizeof(*caps))
        return TIMERR_NOCANDO_;
    caps->wPeriodMin = kMinPeriod;
    caps->wPeriodMax = kMaxPeriod;
    return 0;
}

extern "C" BOOL MEW4GAPI SetEvent(u32 handle);
extern "C" BOOL MEW4GAPI PulseEvent(u32 handle);

constexpr u32 TIME_PERIODIC_ = 0x0001;
constexpr u32 TIME_CALLBACK_EVENT_SET_ = 0x0010;
constexpr u32 TIME_CALLBACK_EVENT_PULSE_ = 0x0020;

// Multimedia timers run on their own thread: the callback is documented to be
// called from a driver thread, and it must be a guest thread so it can run
// guest code.
struct MmTimerObj {
    u32 id;
    u32 period;
    u32 user;
    u32 type;
    void* callback;
    GuestThread thread;
    volatile u32 state; // 1 running, 2 stop requested, 0 finished
    bool reaping;       // a caller exclusively owns the join and slot
};

static mew4g_mutex_t g_mm_timer_lock = MEW4G_MUTEX_INITIALIZER;
static MmTimerObj g_mm_timers[16];
static u32 g_mm_timer_next_id = 1;

static void* mm_timer_thread(void* arg) {
    MmTimerObj* t = (MmTimerObj*)arg;
    while (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == 1) {
        // Sleep in short slices so timeKillEvent takes effect promptly.
        u32 remaining = t->period ? t->period : 1;
        while (remaining > 0) {
            if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != 1)
                break;
            u32 slice = remaining > 5 ? 5 : remaining;
            struct timespec ts;
            ts.tv_sec = slice / 1000;
            ts.tv_nsec = (long)(slice % 1000) * 1000000L;
            nanosleep(&ts, nullptr);
            remaining -= slice;
        }
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != 1)
            break;
        u32 kind = t->type & 0x30;
        if (kind == TIME_CALLBACK_EVENT_SET_) {
            SetEvent((u32)(uptr)t->callback);
        } else if (kind == TIME_CALLBACK_EVENT_PULSE_) {
            PulseEvent((u32)(uptr)t->callback);
        } else if (t->callback) {
            typedef void(MEW4GAPI *TimeProc)(u32, u32, u32, u32, u32);
            GuestCallFp fp;
            ((TimeProc)(uptr)t->callback)(t->id, 0 /* uMsg is reserved */, t->user, 0, 0);
        }
        if (!(t->type & TIME_PERIODIC_))
            break;
    }
    __atomic_store_n(&t->state, 0, __ATOMIC_RELEASE);
    return nullptr;
}

u32 MEW4GAPI timeSetEvent(u32 delay, u32 resolution, void* callback, u32 user, u32 event_type) {
    (void)resolution;
    if (!delay || !callback)
        return 0;
    MmTimerObj* slot = nullptr;
    for (;;) {
        mew4g_mutex_lock(&g_mm_timer_lock);
        for (u32 i = 0; i < ARRAY_SIZE(g_mm_timers); i++) {
            if (!g_mm_timers[i].reaping &&
                __atomic_load_n(&g_mm_timers[i].state, __ATOMIC_ACQUIRE) == 0) {
                slot = &g_mm_timers[i];
                break;
            }
        }
        if (!slot) {
            mew4g_mutex_unlock(&g_mm_timer_lock);
            return 0;
        }
        // Claim the slot before dropping the lock; join can overlap other
        // timer calls but no other caller may join or reuse this thread.
        slot->reaping = true;
        mew4g_mutex_unlock(&g_mm_timer_lock);
        bool joined = !slot->thread.host || guest_thread_join(&slot->thread);
        mew4g_mutex_lock(&g_mm_timer_lock);
        if (!joined) {
            slot->reaping = false;
            mew4g_mutex_unlock(&g_mm_timer_lock);
            return 0;
        }
        memset(&slot->thread, 0, sizeof(slot->thread));
        break;
    }
    slot->id = g_mm_timer_next_id++;
    if (!slot->id)
        slot->id = g_mm_timer_next_id++;
    slot->period = delay;
    slot->user = user;
    slot->type = event_type;
    slot->callback = callback;
    __atomic_store_n(&slot->state, 1, __ATOMIC_RELEASE);
    // The thread stays joinable: timeKillEvent waits for it so that no callback
    // runs after that call returns, as documented for timeKillEvent.
    bool ok = guest_thread_create(128 * 1024, mm_timer_thread, slot, &slot->thread, false);
    if (!ok) {
        __atomic_store_n(&slot->state, 0, __ATOMIC_RELEASE);
        memset(&slot->thread, 0, sizeof(slot->thread));
    }
    slot->reaping = false;
    u32 id = ok ? slot->id : 0;
    mew4g_mutex_unlock(&g_mm_timer_lock);
    return id;
}

u32 MEW4GAPI timeKillEvent(u32 id) {
    if (!id)
        return MMSYSERR_INVALPARAM;
    MmTimerObj* found = nullptr;
    mew4g_mutex_lock(&g_mm_timer_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_mm_timers); i++) {
        MmTimerObj* t = &g_mm_timers[i];
        if (t->id == id && !t->reaping &&
            __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == 1) {
            __atomic_store_n(&t->state, 2, __ATOMIC_RELEASE);
            found = t;
            break;
        }
    }
    if (!found) {
        mew4g_mutex_unlock(&g_mm_timer_lock);
        return MMSYSERR_INVALPARAM;
    }
    // A callback that kills its own timer cannot join itself; in that case the
    // thread observes state 2 right after the callback and exits.
    bool self = guest_thread_current_id() == found->thread.id;
    if (!self)
        found->reaping = true;
    mew4g_mutex_unlock(&g_mm_timer_lock);
    if (!self) {
        bool joined = guest_thread_join(&found->thread);
        mew4g_mutex_lock(&g_mm_timer_lock);
        if (joined)
            memset(&found->thread, 0, sizeof(found->thread));
        found->reaping = false;
        mew4g_mutex_unlock(&g_mm_timer_lock);
        if (!joined)
            return TIMERR_NOCANDO_;
    }
    return 0;
}

// Play a synchronous PCM WAV through the same output backend as waveOut.
// Alias, resource, memory, looping and asynchronous playback need their own
// lifetime management and must not be reported as successful here.
BOOL MEW4GAPI PlaySoundA(const char* sound, u32 module, u32 flags) {
    (void)module;
    if (!sound) return TRUE_; // no asynchronous PlaySound stream to stop
    constexpr u32 supported = 0x00020000u | 0x0002u; // SND_FILENAME | SND_NODEFAULT
    if (flags & ~supported) return FALSE_;
    char path[1024];
    if (!vfs_resolve(sound, path, sizeof(path), false)) return FALSE_;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return FALSE_;
    struct stat st;
    u8 header[12];
    if (fstat(fd, &st) || st.st_size < 12 ||
        pread(fd, header, sizeof(header), 0) != (ssize_t)sizeof(header) ||
        memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4)) {
        close(fd); return FALSE_;
    }
    u32 riff_size;
    memcpy(&riff_size, header + 4, sizeof(riff_size));
    u64 riff_end = (u64)riff_size + 8;
    if (riff_end > (u64)st.st_size || riff_end < 12) { close(fd); return FALSE_; }
    u8 fmt[16] = {};
    bool have_fmt = false;
    u64 data_offset = 0;
    u32 data_size = 0;
    for (u64 pos = 12; pos + 8 <= riff_end;) {
        u8 chunk[8];
        if (pread(fd, chunk, sizeof(chunk), (off_t)pos) != (ssize_t)sizeof(chunk)) break;
        u32 n;
        memcpy(&n, chunk + 4, sizeof(n));
        u64 end = pos + 8 + (u64)n;
        if (end > riff_end) break;
        if (!memcmp(chunk, "fmt ", 4) && n >= sizeof(fmt))
            have_fmt = pread(fd, fmt, sizeof(fmt), (off_t)(pos + 8)) == (ssize_t)sizeof(fmt);
        if (!memcmp(chunk, "data", 4)) { data_offset = pos + 8; data_size = n; }
        pos = end + (n & 1u);
    }
    u16 tag, channels, bits, align;
    u32 rate;
    memcpy(&tag, fmt, 2); memcpy(&channels, fmt + 2, 2); memcpy(&rate, fmt + 4, 4);
    memcpy(&align, fmt + 12, 2); memcpy(&bits, fmt + 14, 2);
    u16 format = tag == 1 && bits == 8 ? AUDIO_OUT_U8 :
                 tag == 1 && bits == 16 ? AUDIO_OUT_S16LSB :
                 tag == 1 && bits == 32 ? AUDIO_OUT_S32LSB :
                 tag == 3 && bits == 32 ? AUDIO_OUT_F32LSB : 0;
    if (!have_fmt || !data_offset || !data_size || !format || !channels || channels > 8 ||
        rate < 8000 || rate > 192000 || !align ||
        align != (u32)channels * bits / 8 || data_size % align || data_size > 0x7fffffffu) {
        close(fd); return FALSE_;
    }
    u8* data = (u8*)malloc(data_size);
    if (!data) { close(fd); return FALSE_; }
    u32 done = 0;
    while (done < data_size) {
        ssize_t n = pread(fd, data + done, data_size - done, (off_t)(data_offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += (u32)n;
    }
    close(fd);
    AudioOut* out = done == data_size ? audio_out_open(format, channels, rate, 0) : nullptr;
    bool ok = out && audio_out_queue(out, data, data_size) && audio_out_flush(out);
    free(data);
    if (ok) {
        audio_out_pause(out, false);
        u64 deadline = time_get_tick_count64() + ((u64)data_size * 1000 / align / rate) + 5000;
        while (audio_out_queued_frames(out, rate)) {
            if (time_get_tick_count64() >= deadline) { ok = false; break; }
            time_sleep_ms(5);
        }
    }
    audio_out_close(out);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PlaySoundW(const u16* sound, u32 module, u32 flags) {
    if (!sound) return PlaySoundA(nullptr, module, flags);
    char path[1024];
    i32 n = utf16_to_utf8(sound, -1, path, sizeof(path));
    if (n < 0 || n >= (i32)sizeof(path)) return FALSE_;
    return PlaySoundA(path, module, flags);
}

// MIDI output needs a synthesizer backend mew4g does not provide. Report the
// absent driver instead of pretending the device opened, so callers fall back
// to digital audio paths.
constexpr u32 MMSYSERR_NODRIVER_ = 6;

u32 MEW4GAPI midiOutOpen(u32* handle, u32 device, u32 callback, u32 instance, u32 flags) {
    (void)device;
    (void)callback;
    (void)instance;
    (void)flags;
    if (handle)
        *handle = 0;
    return MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI midiOutClose(u32 handle) {
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI midiOutPrepareHeader(u32 handle, void* header, u32 size) {
    (void)header;
    (void)size;
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI midiOutUnprepareHeader(u32 handle, void* header, u32 size) {
    (void)header;
    (void)size;
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI midiOutShortMsg(u32 handle, u32 msg) {
    (void)msg;
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI midiOutLongMsg(u32 handle, const void* header, u32 size) {
    (void)header;
    (void)size;
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI midiOutReset(u32 handle) {
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}

u32 MEW4GAPI mixerGetNumDevs(void) {
    return 0;
}
u32 MEW4GAPI mixerOpen(u32* handle, u32 device, u32 callback, u32 instance, u32 flags) {
    (void)device;
    (void)callback;
    (void)instance;
    (void)flags;
    if (handle)
        *handle = 0;
    return MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI mixerClose(u32 handle) {
    return handle ? MMSYSERR_INVALHANDLE_ : MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI mixerGetLineInfoA(u32 handle, void* info, u32 flags) {
    (void)handle;
    (void)info;
    (void)flags;
    return MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI mixerGetLineControlsA(u32 handle, void* controls, u32 flags) {
    (void)handle;
    (void)controls;
    (void)flags;
    return MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI mixerGetControlDetailsA(u32 handle, void* details, u32 flags) {
    (void)handle;
    (void)details;
    (void)flags;
    return MMSYSERR_NODRIVER_;
}
u32 MEW4GAPI mixerSetControlDetails(u32 handle, const void* details, u32 flags) {
    (void)handle;
    (void)details;
    (void)flags;
    return MMSYSERR_NODRIVER_;
}

} // extern "C"

// ── RIFF / MMIO ──────────────────────────────────────────────────────────
//
// Games read their music and sound banks through the mmio stream API, which
// hides a buffered file behind MMIOINFO. The guest structures are 32-bit and
// are laid out by hand; offsets match mmsystem.h exactly.

constexpr u32 MMIO_READ = 0x00000000;
constexpr u32 MMIO_WRITE = 0x00000001;
constexpr u32 MMIO_READWRITE = 0x00000002;
constexpr u32 MMIO_ALLOCBUF = 0x00010000;
constexpr u32 MMIO_DIRTY = 0x10000000;

constexpr u32 MMIO_FINDCHUNK = 0x0010;
constexpr u32 MMIO_FINDRIFF = 0x0020;
constexpr u32 MMIO_FINDLIST = 0x0040;

constexpr u32 MMIOERR_FILENOTFOUND = 257;
constexpr u32 MMIOERR_CANNOTOPEN = 259;
constexpr u32 MMIOERR_CANNOTREAD = 261;
constexpr u32 MMIOERR_CANNOTWRITE = 262;
constexpr u32 MMIOERR_CANNOTSEEK = 263;
constexpr u32 MMIOERR_CHUNKNOTFOUND = 265;
constexpr u32 MMIOERR_INVALIDFILE = 272;

constexpr u32 MMIO_DEFAULT_BUFSIZE = 4096;

struct MMIOINFO_ {
    u32 dwFlags;
    u32 fccIOProc;
    u32 pIOProc;
    u32 wErrorRet;
    u32 htask;
    i32 cchBuffer;
    u32 pchBuffer;
    u32 pchNext;
    u32 pchEndRead;
    u32 pchEndWrite;
    i32 lBufOffset;
    i32 lDiskOffset;
    u32 adwInfo[3];
    u32 dwReserved1;
    u32 dwReserved2;
    u32 hmmio;
};
static_assert(sizeof(MMIOINFO_) == 72, "MMIOINFO guest layout");

struct MMCKINFO_ {
    u32 ckid;
    u32 cksize;
    u32 fccType;
    u32 dwDataOffset;
    u32 dwFlags;
};
static_assert(sizeof(MMCKINFO_) == 20, "MMCKINFO guest layout");

constexpr u32 fourcc(const char* s) {
    return (u32)(u8)s[0] | ((u32)(u8)s[1] << 8) | ((u32)(u8)s[2] << 16) |
           ((u32)(u8)s[3] << 24);
}
constexpr u32 kFourccRiff = fourcc("RIFF");
constexpr u32 kFourccList = fourcc("LIST");
constexpr u32 kFourccMem = fourcc("MEM ");

struct MmioObj {
    u32 magic;
    int fd;
    bool is_mem;
    bool writable;
    bool readable;
    bool owns_buffer;
    bool dirty;
    u8* buffer;
    u32 buf_size;
    u32 buf_file_off; // file offset of buffer[0]
    u32 buf_len;      // valid bytes for reading
    u8* pch_next;
    i64 file_size;
    u32 flags;
};

constexpr u32 kMmioMagic = 0x4d4d494f; // 'MMIO'

static MmioObj* mmio_obj(void* h) {
    MmioObj* m = (MmioObj*)h;
    if (!m || m->magic != kMmioMagic)
        return nullptr;
    return m;
}

static u32 mmio_avail(MmioObj* m) {
    return m->buf_len - (u32)(m->pch_next - m->buffer);
}

static i64 mmio_tell(MmioObj* m) {
    return (i64)m->buf_file_off + (m->pch_next - m->buffer);
}

// Emits bytes the guest wrote into the buffer. On success the buffer becomes
// empty and buf_file_off points just past the flushed data.
static bool mmio_flush_write(MmioObj* m) {
    if (!m->dirty)
        return true;
    if (m->is_mem) {
        m->dirty = false;
        return true;
    }
    u32 count = (u32)(m->pch_next - m->buffer);
    u32 done = 0;
    while (done < count) {
        ssize_t n = pwrite(m->fd, m->buffer + done, count - done,
                           (off_t)(m->buf_file_off + done));
        if (n <= 0)
            return false;
        done += (u32)n;
    }
    m->buf_file_off += count;
    if ((i64)m->buf_file_off > m->file_size)
        m->file_size = m->buf_file_off;
    m->pch_next = m->buffer;
    m->buf_len = 0;
    m->dirty = false;
    return true;
}

// Refills the read buffer from an absolute file offset.
static bool mmio_fill(MmioObj* m, i64 pos) {
    if (!mmio_flush_write(m))
        return false;
    if (pos < 0)
        pos = 0;
    if (m->is_mem) {
        if (pos > m->file_size)
            pos = m->file_size;
        m->buf_file_off = 0;
        m->buf_len = (u32)m->file_size;
        m->pch_next = m->buffer + pos;
        m->dirty = false;
        return true;
    }
    ssize_t n = m->readable ? pread(m->fd, m->buffer, m->buf_size, (off_t)pos) : 0;
    if (n < 0)
        return false;
    m->buf_file_off = (u32)pos;
    m->buf_len = (u32)n;
    m->pch_next = m->buffer;
    m->dirty = false;
    return true;
}

static bool mmio_seek_obj(MmioObj* m, i64 off, u32 origin) {
    i64 base = 0;
    if (origin == 1) // SEEK_CUR
        base = mmio_tell(m);
    else if (origin == 2) // SEEK_END
        base = m->file_size;
    i64 pos = base + off;
    if (pos < 0) {
        errno = EINVAL;
        return false;
    }
    return mmio_fill(m, pos);
}

static i64 mmio_read_bytes(MmioObj* m, void* dst, u32 count) {
    u8* out = (u8*)dst;
    u32 done = 0;
    while (done < count) {
        u32 avail = mmio_avail(m);
        if (!avail) {
            i64 pos = (i64)m->buf_file_off + m->buf_len;
            if (!mmio_fill(m, pos))
                return done ? (i64)done : -1;
            avail = mmio_avail(m);
            if (!avail)
                break;
        }
        u32 take = avail < count - done ? avail : count - done;
        memcpy(out + done, m->pch_next, take);
        m->pch_next += take;
        done += take;
    }
    return (i64)done;
}

static i64 mmio_write_bytes(MmioObj* m, const void* src, u32 count) {
    if (!m->writable || !mmio_flush_write(m))
        return -1;
    if (m->is_mem) {
        u32 pos = (u32)mmio_tell(m);
        if (pos >= m->buf_size)
            return 0;
        u32 avail = m->buf_size - pos;
        u32 take = count < avail ? count : avail;
        memcpy(m->buffer + pos, src, take);
        m->pch_next = m->buffer + pos + take;
        if ((i64)(pos + take) > m->file_size) {
            m->file_size = pos + take;
            m->buf_len = (u32)m->file_size;
        }
        return (i64)take;
    }
    const u8* in = (const u8*)src;
    u32 pos = (u32)mmio_tell(m);
    u32 done = 0;
    while (done < count) {
        ssize_t n = pwrite(m->fd, in + done, count - done, (off_t)(pos + done));
        if (n <= 0) {
            m->buf_file_off = pos + done;
            m->pch_next = m->buffer;
            m->buf_len = 0;
            if ((i64)m->buf_file_off > m->file_size)
                m->file_size = m->buf_file_off;
            return done ? (i64)done : -1;
        }
        done += (u32)n;
    }
    m->buf_file_off = pos + count;
    if ((i64)m->buf_file_off > m->file_size)
        m->file_size = m->buf_file_off;
    m->pch_next = m->buffer;
    m->buf_len = 0;
    return (i64)count;
}

static void mmio_fill_info(MmioObj* m, MMIOINFO_* info) {
    memset(info, 0, sizeof(*info));
    info->dwFlags = m->flags;
    info->cchBuffer = (i32)m->buf_size;
    info->pchBuffer = (u32)(uptr)m->buffer;
    info->pchNext = (u32)(uptr)m->pch_next;
    info->pchEndRead = (u32)(uptr)(m->buffer + m->buf_len);
    info->pchEndWrite = (u32)(uptr)(m->buffer + m->buf_size);
    info->lBufOffset = (i32)m->buf_file_off;
    info->lDiskOffset = (i32)(m->buf_file_off + m->buf_len);
    info->hmmio = (u32)(uptr)m;
}

static void* mmio_open_common(const char* path, MMIOINFO_* info, u32 flags) {
    u32 access = flags & 3;
    bool writable = access == MMIO_WRITE || access == MMIO_READWRITE;

    if (!path) {
        if (!info || info->fccIOProc != kFourccMem)
            return nullptr;
        MmioObj* m = (MmioObj*)calloc(1, sizeof(MmioObj));
        if (!m) {
            info->wErrorRet = MMIOERR_CANNOTOPEN;
            return nullptr;
        }
        m->magic = kMmioMagic;
        m->fd = -1;
        m->is_mem = true;
        m->writable = writable;
        m->readable = access != MMIO_WRITE;
        m->flags = flags;
        if (info->pchBuffer && info->cchBuffer > 0) {
            m->buffer = (u8*)(uptr)info->pchBuffer;
            m->buf_size = (u32)info->cchBuffer;
            m->owns_buffer = false;
        } else {
            u32 cap = info->cchBuffer > 0 ? (u32)info->cchBuffer : MMIO_DEFAULT_BUFSIZE;
            m->buffer = (u8*)calloc(1, cap);
            if (!m->buffer) {
                free(m);
                info->wErrorRet = MMIOERR_CANNOTOPEN;
                return nullptr;
            }
            m->buf_size = cap;
            m->owns_buffer = true;
        }
        m->buf_file_off = 0;
        m->buf_len = m->buf_size;
        m->file_size = m->buf_size;
        m->pch_next = m->buffer;
        mmio_fill_info(m, info);
        return m;
    }
    if (flags & 0x00004000u) { // MMIO_EXIST: probe existence without keeping an open handle
        char host[1024];
        if (!vfs_resolve(path, host, sizeof(host), false) || ::access(host, F_OK) != 0) {
            if (info)
                info->wErrorRet = MMIOERR_FILENOTFOUND;
            return nullptr;
        }
        return (void*)(uptr)1u;
    }
    int oflags = O_RDONLY;
    if (access == MMIO_WRITE)
        oflags = O_WRONLY;
    else if (access == MMIO_READWRITE)
        oflags = O_RDWR;
    if (flags & 0x00001000) // MMIO_CREATE
        oflags |= O_CREAT | O_TRUNC;

    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), writable)) {
        if (info)
            info->wErrorRet = MMIOERR_CANNOTOPEN;
        return nullptr;
    }
    int fd = open(host, oflags, 0666);
    if (fd < 0) {
        if (info)
            info->wErrorRet = MMIOERR_CANNOTOPEN;
        return nullptr;
    }

    u8* user_buf = nullptr;
    i32 user_cap = 0;
    if (info && info->pchBuffer && info->cchBuffer > 0) {
        user_buf = (u8*)(uptr)info->pchBuffer;
        user_cap = info->cchBuffer;
    }

    MmioObj* m = (MmioObj*)calloc(1, sizeof(MmioObj));
    if (!m) {
        close(fd);
        if (info)
            info->wErrorRet = MMIOERR_CANNOTOPEN;
        return nullptr;
    }
    m->magic = kMmioMagic;
    m->fd = fd;
    m->writable = writable;
    m->readable = access != MMIO_WRITE;
    m->owns_buffer = user_buf == nullptr;
    m->flags = flags;
    m->buffer = user_buf ? user_buf : (u8*)malloc(MMIO_DEFAULT_BUFSIZE);
    m->buf_size = user_buf ? (u32)user_cap : MMIO_DEFAULT_BUFSIZE;
    if (!m->buffer) {
        close(fd);
        free(m);
        if (info)
            info->wErrorRet = MMIOERR_CANNOTOPEN;
        return nullptr;
    }
    m->pch_next = m->buffer;
    off_t end = lseek(fd, 0, SEEK_END);
    m->file_size = end >= 0 ? (i64)end : 0;
    if (!mmio_fill(m, 0)) {
        close(fd);
        if (user_buf == nullptr)
            free(m->buffer);
        free(m);
        if (info)
            info->wErrorRet = MMIOERR_CANNOTREAD;
        return nullptr;
    }
    if (info)
        mmio_fill_info(m, info);
    return m;
}

void* MEW4GAPI mmioOpenA(const char* path, MMIOINFO_* info, u32 flags) {
    return mmio_open_common(path, info, flags);
}

void* MEW4GAPI mmioOpenW(const u16* path, MMIOINFO_* info, u32 flags) {
    if (!path)
        return mmio_open_common(nullptr, info, flags);
    char buf[1024];
    utf16_to_utf8(path, -1, buf, sizeof(buf));
    return mmio_open_common(buf, info, flags);
}

u32 MEW4GAPI mmioClose(void* h, u32 flags) {
    (void)flags;
    MmioObj* m = mmio_obj(h);
    if (!m)
        return MMIOERR_INVALIDFILE;
    if (!mmio_flush_write(m)) {
        if (m->fd >= 0)
            close(m->fd);
        if (m->owns_buffer)
            free(m->buffer);
        m->magic = 0;
        free(m);
        return MMIOERR_CANNOTWRITE;
    }
    if (m->fd >= 0)
        close(m->fd);
    if (m->owns_buffer)
        free(m->buffer);
    m->magic = 0;
    free(m);
    return MMSYSERR_NOERROR;
}

i32 MEW4GAPI mmioRead(void* h, void* buf, i32 count) {
    MmioObj* m = mmio_obj(h);
    if (!m || !buf || count < 0)
        return -1;
    i64 n = mmio_read_bytes(m, buf, (u32)count);
    return n < 0 ? -1 : (i32)n;
}

i32 MEW4GAPI mmioWrite(void* h, const void* buf, i32 count) {
    MmioObj* m = mmio_obj(h);
    if (!m || !buf || count < 0)
        return -1;
    i64 n = mmio_write_bytes(m, buf, (u32)count);
    return n < 0 ? -1 : (i32)n;
}

i32 MEW4GAPI mmioSeek(void* h, i32 offset, i32 origin) {
    MmioObj* m = mmio_obj(h);
    if (!m || origin < 0 || origin > 2)
        return -1;
    if (!mmio_seek_obj(m, offset, (u32)origin))
        return -1;
    return (i32)mmio_tell(m);
}

u32 MEW4GAPI mmioGetInfo(void* h, MMIOINFO_* info, u32 flags) {
    (void)flags;
    MmioObj* m = mmio_obj(h);
    if (!m || !info)
        return MMIOERR_INVALIDFILE;
    mmio_fill_info(m, info);
    return MMSYSERR_NOERROR;
}

u32 MEW4GAPI mmioSetInfo(void* h, const MMIOINFO_* info, u32 flags) {
    (void)flags;
    MmioObj* m = mmio_obj(h);
    if (!m || !info)
        return MMIOERR_INVALIDFILE;
    u32 next = info->pchNext;
    u8* base = (u8*)(uptr)info->pchBuffer;
    if (base != m->buffer)
        return MMIOERR_INVALIDFILE; // caller replaced the buffer
    if (m->writable && (info->dwFlags & MMIO_DIRTY)) {
        if (next >= info->pchBuffer && next <= info->pchBuffer + m->buf_size) {
            m->pch_next = (u8*)(uptr)next;
            m->dirty = m->pch_next > m->buffer;
        }
        if (!mmio_flush_write(m))
            return MMIOERR_CANNOTWRITE;
    } else if (next >= info->pchBuffer && next <= info->pchBuffer + m->buf_len) {
        m->pch_next = (u8*)(uptr)next;
    } else if (next == info->pchBuffer) {
        m->pch_next = m->buffer;
    }
    return MMSYSERR_NOERROR;
}

u32 MEW4GAPI mmioAdvance(void* h, MMIOINFO_* info, u32 flags) {
    MmioObj* m = mmio_obj(h);
    if (!m)
        return MMIOERR_INVALIDFILE;
    if (m->is_mem) {
        if (info)
            mmio_fill_info(m, info);
        return MMSYSERR_NOERROR;
    }
    // Consume the caller's updated pchNext and MMIO_DIRTY flag before flushing.
    if (info) {
        if (info->pchNext) {
            u8* next = (u8*)(uptr)info->pchNext;
            if (next >= m->buffer && next <= m->buffer + m->buf_size) {
                m->pch_next = next;
                u32 used = (u32)(next - m->buffer);
                if (used > m->buf_len)
                    m->buf_len = used;
            }
        }
        if (info->dwFlags & 0x10000000u) // MMIO_DIRTY
            m->dirty = true;
    }
    if (!mmio_flush_write(m))
        return MMIOERR_CANNOTWRITE;
    if (flags & MMIO_WRITE) {
        // Start a fresh write window at the current position.
        m->pch_next = m->buffer;
        m->buf_len = 0;
        m->dirty = false;
    } else {
        i64 pos = (i64)m->buf_file_off + m->buf_len;
        if (!mmio_fill(m, pos))
            return MMIOERR_CANNOTREAD;
    }
    if (info)
        mmio_fill_info(m, info);
    return MMSYSERR_NOERROR;
}

// Reads a chunk header at an absolute position and returns its data offset.
static bool mmio_chunk_at(MmioObj* m, i64 pos, u32* id, u32* size, u32* type,
                          u32* data_off, i64 limit) {
    if (pos + 8 > limit)
        return false;
    u32 hdr[2];
    if (!mmio_seek_obj(m, pos, 0) || mmio_read_bytes(m, hdr, 8) != 8)
        return false;
    u32 ckid = hdr[0];
    u32 cksize = hdr[1];
    u32 fccType = 0;
    u32 off = (u32)(pos + 8);
    if (pos + 8 + (i64)cksize > limit)
        return false;
    if (ckid == kFourccRiff || ckid == kFourccList) {
        if (cksize < 4 || pos + 12 > limit)
            return false;
        if (mmio_read_bytes(m, &fccType, 4) != 4)
            return false;
        off = (u32)(pos + 12);
    }
    *id = ckid;
    *size = cksize;
    *type = fccType;
    *data_off = off;
    return true;
}

u32 MEW4GAPI mmioDescend(void* h, MMCKINFO_* ck, const MMCKINFO_* parent, u32 flags) {
    MmioObj* m = mmio_obj(h);
    if (!m || !ck)
        return MMIOERR_INVALIDFILE;
    i64 pos = mmio_tell(m);
    i64 limit = m->file_size;
    if (parent) {
        bool container = parent->ckid == kFourccRiff || parent->ckid == kFourccList;
        if (container && parent->cksize < 4)
            return MMIOERR_CHUNKNOTFOUND;
        limit = (i64)parent->dwDataOffset + parent->cksize - (container ? 4 : 0);
        if (limit > m->file_size)
            limit = m->file_size;
    }
    bool find = (flags & (MMIO_FINDCHUNK | MMIO_FINDRIFF | MMIO_FINDLIST)) != 0;
    for (;;) {
        u32 id = 0, size = 0, type = 0, data_off = 0;
        if (!mmio_chunk_at(m, pos, &id, &size, &type, &data_off, limit))
            return MMIOERR_CHUNKNOTFOUND;
        bool match = true;
        if (flags & MMIO_FINDRIFF)
            match = id == kFourccRiff;
        else if (flags & MMIO_FINDLIST)
            match = id == kFourccList;
        else if (flags & MMIO_FINDCHUNK)
            match = id == ck->ckid;
        if (match && (flags & (MMIO_FINDRIFF | MMIO_FINDLIST)) && ck->fccType &&
            type != ck->fccType)
            match = false;
        if (match) {
            ck->ckid = id;
            ck->cksize = size;
            ck->fccType = type;
            ck->dwDataOffset = data_off;
            ck->dwFlags = flags;
            if (!mmio_seek_obj(m, data_off, 0))
                return MMIOERR_CANNOTSEEK;
            return MMSYSERR_NOERROR;
        }
        if (!find)
            return MMIOERR_CHUNKNOTFOUND;
        pos += 8 + (i64)size;
        if (pos & 1)
            pos++; // RIFF chunks are word aligned
    }
}

// Writes a chunk header at the current file position and leaves the position
// at the chunk's data. RIFF and LIST chunks carry their form type in the
// first four data bytes, which cksize already accounts for.
u32 MEW4GAPI mmioCreateChunk(void* h, MMCKINFO_* ck, u32 flags) {
    MmioObj* m = mmio_obj(h);
    if (!m || !ck)
        return MMIOERR_INVALIDFILE;
    if (!m->writable)
        return MMIOERR_CANNOTWRITE;
    u32 id = ck->ckid;
    bool riff = (flags & MMIO_FINDRIFF) != 0;   // MMIO_CREATERIFF
    bool list = (flags & MMIO_FINDLIST) != 0;   // MMIO_CREATELIST
    u32 hdr[3];
    u32 count = 8;
    if (riff) {
        id = kFourccRiff;
        hdr[2] = ck->fccType;
        count = 12;
    } else if (list) {
        id = kFourccList;
        hdr[2] = ck->fccType;
        count = 12;
    }
    i64 pos = mmio_tell(m);
    hdr[0] = id;
    hdr[1] = ck->cksize;
    if (mmio_write_bytes(m, hdr, count) != (i64)count)
        return MMIOERR_CANNOTWRITE;
    ck->ckid = id;
    ck->dwDataOffset = (u32)(pos + count);
    ck->dwFlags = MMIO_DIRTY;
    return MMSYSERR_NOERROR;
}

u32 MEW4GAPI mmioAscend(void* h, MMCKINFO_* ck, u32 flags) {
    (void)flags;
    MmioObj* m = mmio_obj(h);
    if (!m || !ck)
        return MMIOERR_INVALIDFILE;
    bool container = ck->ckid == kFourccRiff || ck->ckid == kFourccList;
    if (ck->dwFlags & MMIO_DIRTY) {
        i64 pos = mmio_tell(m);
        i64 start = (i64)ck->dwDataOffset - (container ? 4 : 0);
        if (!m->writable || start < 8 || pos < start || pos - start > 0xffffffffll)
            return MMIOERR_CANNOTWRITE;
        u32 size = (u32)(pos - start);
        if ((size & 1) && mmio_write_bytes(m, "\0", 1) != 1)
            return MMIOERR_CANNOTWRITE;
        i64 end = mmio_tell(m);
        if (!mmio_seek_obj(m, start - 4, 0))
            return MMIOERR_CANNOTSEEK;
        if (mmio_write_bytes(m, &size, sizeof(size)) != sizeof(size))
            return MMIOERR_CANNOTWRITE;
        if (!mmio_seek_obj(m, end, 0))
            return MMIOERR_CANNOTSEEK;
        ck->cksize = size;
        ck->dwFlags &= ~MMIO_DIRTY;
        return MMSYSERR_NOERROR;
    }
    i64 end = (i64)ck->dwDataOffset + ck->cksize;
    if (container)
        end -= 4; // cksize includes the four-byte form type before dwDataOffset
    end = (end + 1) & ~1ll;
    if (!mmio_seek_obj(m, end, 0))
        return MMIOERR_CANNOTSEEK;
    return MMSYSERR_NOERROR;
}

static const ModuleExport g_winmm_exports[] = {
    {"timeGetTime", 0, (void*)(uptr)&timeGetTime, nullptr},
    {"timeBeginPeriod", 0, (void*)(uptr)&timeBeginPeriod, nullptr},
    {"timeEndPeriod", 0, (void*)(uptr)&timeEndPeriod, nullptr},
    {"timeGetSystemTime", 0, (void*)(uptr)&timeGetSystemTime, nullptr},
    {"timeGetDevCaps", 0, (void*)(uptr)&timeGetDevCaps, nullptr},
    {"timeSetEvent", 0, (void*)(uptr)&timeSetEvent, nullptr},
    {"timeKillEvent", 0, (void*)(uptr)&timeKillEvent, nullptr},
    {"PlaySoundW", 0, (void*)(uptr)&PlaySoundW, nullptr},
    {"PlaySoundA", 0, (void*)(uptr)&PlaySoundA, nullptr},
    {"midiOutOpen", 0, (void*)(uptr)&midiOutOpen, nullptr},
    {"midiOutClose", 0, (void*)(uptr)&midiOutClose, nullptr},
    {"midiOutPrepareHeader", 0, (void*)(uptr)&midiOutPrepareHeader, nullptr},
    {"midiOutUnprepareHeader", 0, (void*)(uptr)&midiOutUnprepareHeader, nullptr},
    {"midiOutShortMsg", 0, (void*)(uptr)&midiOutShortMsg, nullptr},
    {"midiOutLongMsg", 0, (void*)(uptr)&midiOutLongMsg, nullptr},
    {"midiOutReset", 0, (void*)(uptr)&midiOutReset, nullptr},
    {"mixerGetNumDevs", 0, (void*)(uptr)&mixerGetNumDevs, nullptr},
    {"mixerOpen", 0, (void*)(uptr)&mixerOpen, nullptr},
    {"mixerClose", 0, (void*)(uptr)&mixerClose, nullptr},
    {"mixerGetLineInfoA", 0, (void*)(uptr)&mixerGetLineInfoA, nullptr},
    {"mixerGetLineControlsA", 0, (void*)(uptr)&mixerGetLineControlsA, nullptr},
    {"mixerGetControlDetailsA", 0, (void*)(uptr)&mixerGetControlDetailsA, nullptr},
    {"mixerSetControlDetails", 0, (void*)(uptr)&mixerSetControlDetails, nullptr},
    {"mciSendCommandA", 0, (void*)(uptr)&mciSendCommandA, nullptr},
    {"mciSendCommandW", 0, (void*)(uptr)&mciSendCommandW, nullptr},
    {"mciSendStringA", 0, (void*)(uptr)&mciSendStringA, nullptr},
    {"mciSendStringW", 0, (void*)(uptr)&mciSendStringW, nullptr},
    {"mciGetErrorStringA", 0, (void*)(uptr)&mciGetErrorStringA, nullptr},
    {"mciGetErrorStringW", 0, (void*)(uptr)&mciGetErrorStringW, nullptr},
    {"auxGetNumDevs", 0, (void*)(uptr)&auxGetNumDevs, nullptr},
    {"auxGetDevCapsA", 0, (void*)(uptr)&auxGetDevCapsA, nullptr},
    {"auxSetVolume", 0, (void*)(uptr)&auxSetVolume, nullptr},
    {"auxGetVolume", 0, (void*)(uptr)&auxGetVolume, nullptr},
    {"joyGetNumDevs", 0, (void*)(uptr)&joyGetNumDevs, nullptr},
    {"joyGetPos", 0, (void*)(uptr)&joyGetPos, nullptr},
    {"joyGetPosEx", 0, (void*)(uptr)&joyGetPosEx, nullptr},
    {"joyGetDevCapsA", 0, (void*)(uptr)&joyGetDevCapsA, nullptr},
    {"joyGetDevCapsW", 0, (void*)(uptr)&joyGetDevCapsW, nullptr},
    {"joySetCapture", 0, (void*)(uptr)&joySetCapture, nullptr},
    {"joyReleaseCapture", 0, (void*)(uptr)&joyReleaseCapture, nullptr},
    {"joyGetThreshold", 0, (void*)(uptr)&joyGetThreshold, nullptr},
    {"joySetThreshold", 0, (void*)(uptr)&joySetThreshold, nullptr},
    {"joyConfigChanged", 0, (void*)(uptr)&joyConfigChanged, nullptr},
    {"mmioOpenA", 0, (void*)(uptr)&mmioOpenA, nullptr},
    {"mmioOpenW", 0, (void*)(uptr)&mmioOpenW, nullptr},
    {"mmioClose", 0, (void*)(uptr)&mmioClose, nullptr},
    {"mmioRead", 0, (void*)(uptr)&mmioRead, nullptr},
    {"mmioWrite", 0, (void*)(uptr)&mmioWrite, nullptr},
    {"mmioSeek", 0, (void*)(uptr)&mmioSeek, nullptr},
    {"mmioGetInfo", 0, (void*)(uptr)&mmioGetInfo, nullptr},
    {"mmioSetInfo", 0, (void*)(uptr)&mmioSetInfo, nullptr},
    {"mmioAdvance", 0, (void*)(uptr)&mmioAdvance, nullptr},
    {"mmioDescend", 0, (void*)(uptr)&mmioDescend, nullptr},
    {"mmioAscend", 0, (void*)(uptr)&mmioAscend, nullptr},
    {"mmioCreateChunk", 0, (void*)(uptr)&mmioCreateChunk, nullptr},
};

void winmm_init(void) {
    Module* m = module_find("winmm.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_winmm_exports); i++) {
        if (module_set_export_fn(m, g_winmm_exports[i].name, g_winmm_exports[i].fn) ||
            module_add_export(m, g_winmm_exports[i].name, g_winmm_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("winmm: installed %u timing/MCI/joystick exports", installed);
    waveout_install(m);
}
