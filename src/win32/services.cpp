#include "win32/services.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/teb.h"
#include "module/module.h"

#include <strings.h>

constexpr u32 SERVICE_WIN32_OWN_PROCESS = 0x00000010;
constexpr u32 SERVICE_WIN32_SHARE_PROCESS = 0x00000020;
constexpr u32 SERVICE_WIN32 = 0x00000030;
constexpr u32 SERVICE_DRIVER = 0x0000000B;
constexpr u32 SERVICE_KERNEL_DRIVER = 0x00000001;
constexpr u32 SERVICE_FILE_SYSTEM_DRIVER = 0x00000002;
constexpr u32 SERVICE_INTERACTIVE_PROCESS = 0x00000100;

constexpr u32 SERVICE_STOPPED = 1;
constexpr u32 SERVICE_START_PENDING = 2;
constexpr u32 SERVICE_STOP_PENDING = 3;
constexpr u32 SERVICE_RUNNING = 4;
constexpr u32 SERVICE_CONTINUE_PENDING = 5;
constexpr u32 SERVICE_PAUSE_PENDING = 6;
constexpr u32 SERVICE_PAUSED = 7;

constexpr u32 SERVICE_CONTROL_STOP = 1;
constexpr u32 SERVICE_CONTROL_PAUSE = 2;
constexpr u32 SERVICE_CONTROL_CONTINUE = 3;
constexpr u32 SERVICE_CONTROL_INTERROGATE = 4;
constexpr u32 SERVICE_CONTROL_SHUTDOWN = 5;
constexpr u32 SERVICE_CONTROL_PARAMCHANGE = 6;
constexpr u32 SERVICE_CONTROL_NETBINDCHANGE = 7;

constexpr u32 SERVICE_ACCEPT_STOP = 0x00000001;
constexpr u32 SERVICE_ACCEPT_PAUSE_CONTINUE = 0x00000002;
constexpr u32 SERVICE_ACCEPT_SHUTDOWN = 0x00000004;
constexpr u32 SERVICE_ACCEPT_PARAMCHANGE = 0x00000008;
constexpr u32 SERVICE_ACCEPT_NETBINDCHANGE = 0x00000010;
constexpr u32 SERVICE_ACCEPT_HARDWAREPROFILECHANGE = 0x00000020;
constexpr u32 SERVICE_ACCEPT_POWEREVENT = 0x00000040;
constexpr u32 SERVICE_ACCEPT_SESSIONCHANGE = 0x00000080;

constexpr u32 SERVICE_DEMAND_START = 3;
constexpr u32 SERVICE_DISABLED = 4;
constexpr u32 SERVICE_ERROR_NORMAL = 1;
constexpr u32 SERVICE_NO_CHANGE = 0xFFFFFFFF;

constexpr u32 SC_STATUS_PROCESS_INFO = 0;

constexpr u32 ERROR_DEPENDENT_SERVICES_RUNNING = 1051;
constexpr u32 ERROR_INVALID_SERVICE_CONTROL = 1052;
constexpr u32 ERROR_SERVICE_ALREADY_RUNNING = 1056;
constexpr u32 ERROR_SERVICE_DATABASE_LOCKED = 1055;
constexpr u32 ERROR_SERVICE_DISABLED = 1058;
constexpr u32 ERROR_SERVICE_DOES_NOT_EXIST = 1060;
constexpr u32 ERROR_SERVICE_CANNOT_ACCEPT_CTRL = 1061;
constexpr u32 ERROR_SERVICE_NOT_ACTIVE = 1062;
constexpr u32 ERROR_FAILED_SERVICE_CONTROLLER_CONNECT = 1063;
constexpr u32 ERROR_SERVICE_MARKED_FOR_DELETE = 1072;
constexpr u32 ERROR_SERVICE_EXISTS = 1073;
constexpr u32 ERROR_INVALID_SERVICE_NAME = 1213;
constexpr u32 ERROR_MORE_DATA_LOCAL = 234;
constexpr u32 ERROR_INVALID_LEVEL_LOCAL = 124;
constexpr u32 ERROR_INVALID_NAME_LOCAL = 123;
constexpr u32 ERROR_NOT_ENOUGH_MEMORY_LOCAL = 8;

struct SERVICE_STATUS {
    u32 dwServiceType;
    u32 dwCurrentState;
    u32 dwControlsAccepted;
    u32 dwWin32ExitCode;
    u32 dwServiceSpecificExitCode;
    u32 dwCheckPoint;
    u32 dwWaitHint;
};
static_assert(sizeof(SERVICE_STATUS) == 28, "SERVICE_STATUS must be 28 bytes");

struct SERVICE_STATUS_PROCESS {
    SERVICE_STATUS status;
    u32 dwProcessId;
    u32 dwServiceFlags;
};
static_assert(sizeof(SERVICE_STATUS_PROCESS) == 36, "SERVICE_STATUS_PROCESS must be 36 bytes");

struct QUERY_SERVICE_CONFIGA {
    u32 dwServiceType;
    u32 dwStartType;
    u32 dwErrorControl;
    char* lpBinaryPathName;
    char* lpLoadOrderGroup;
    u32 dwTagId;
    char* lpDependencies;
    char* lpServiceStartName;
    char* lpDisplayName;
};
static_assert(sizeof(QUERY_SERVICE_CONFIGA) == 36, "QUERY_SERVICE_CONFIGA must be 36 bytes");

struct QUERY_SERVICE_CONFIGW {
    u32 dwServiceType;
    u32 dwStartType;
    u32 dwErrorControl;
    u16* lpBinaryPathName;
    u16* lpLoadOrderGroup;
    u32 dwTagId;
    u16* lpDependencies;
    u16* lpServiceStartName;
    u16* lpDisplayName;
};

struct ENUM_SERVICE_STATUSA {
    char* lpServiceName;
    char* lpDisplayName;
    SERVICE_STATUS ServiceStatus;
};
static_assert(sizeof(ENUM_SERVICE_STATUSA) == 36, "ENUM_SERVICE_STATUSA must be 36 bytes");

struct ENUM_SERVICE_STATUS_PROCESSW {
    u16* lpServiceName;
    u16* lpDisplayName;
    SERVICE_STATUS_PROCESS ServiceStatus;
};
static_assert(sizeof(ENUM_SERVICE_STATUS_PROCESSW) == 44,
              "ENUM_SERVICE_STATUS_PROCESSW must be 44 bytes");

struct SERVICE_LOCK_STATUSA {
    u32 fIsLocked;
    char* lpLockOwner;
    u32 dwLockDuration;
};

struct SERVICE_LOCK_STATUSW {
    u32 fIsLocked;
    u16* lpLockOwner;
    u32 dwLockDuration;
};

struct SERVICE_DESCRIPTIONA {
    char* lpDescription;
};

struct SERVICE_DESCRIPTIONW {
    u16* lpDescription;
};

// Services are runtime objects of the emulated SCM. Nothing is launched, so a
// started service simply reports SERVICE_RUNNING for the lifetime of mew4g.
struct ServiceRecord {
    ServiceRecord* next;
    u32 refs;
    char name[64];
    char display_name[128];
    char binary_path[512];
    char load_order[64];
    char dependencies[256];
    u32 dependencies_len;
    char account[128];
    char password[128];
    char description[256];
    u32 type;
    u32 start_type;
    u32 error_control;
    u32 tag_id;
    u32 state;
    u32 controls_accepted;
    u32 exit_code;
    u32 checkpoint;
    u32 wait_hint;
    u32 process_id;
    bool delayed_auto_start;
    bool delete_pending;
    // Service-side handler, used when ControlService is called in-process.
    void* handler_fn;
    void* handler_context;
    u32 handler_kind; // 0 none, 1 handler, 2 handler ex
};

struct ScmObj {
    u32 tag;
};

struct ServiceObj {
    ServiceRecord* rec;
};

struct StatusHandle {
    u32 magic;
    ServiceRecord* rec;
};
constexpr u32 kStatusHandleMagic = 0x53544154; // "STAT"

static ServiceRecord* g_services = nullptr;
static u32 g_tag_counter = 0;
static u32 g_scm_lock_count = 0;
// Thread holding the service database lock. Other threads get
// ERROR_SERVICE_DATABASE_LOCKED; the owner may nest locks.
static u32 g_scm_lock_owner = 0;
static mew4g_mutex_t g_service_lock = MEW4G_MUTEX_INITIALIZER;

static void copy_a(char* dst, u32 cap, const char* src) {
    if (!dst || cap == 0)
        return;
    if (!src)
        src = "";
    u32 i = 0;
    for (; src[i] && i + 1 < cap; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

static void copy_w_to_a(const u16* src, char* dst, u32 cap) {
    if (!dst || cap == 0)
        return;
    if (!src) {
        dst[0] = 0;
        return;
    }
    if (utf16_to_utf8(src, -1, dst, (i32)cap) < 0)
        dst[cap - 1] = 0;
}

static u32 a_to_w_length(const char* s) {
    return (u32)utf8_to_utf16(s ? s : "", -1, nullptr, 0) + 1;
}

static void copy_a_to_w(const char* src, u16* dst, u32 cap) {
    if (!dst || cap == 0)
        return;
    utf8_to_utf16(src ? src : "", -1, dst, (i32)cap);
}

// SERVICE dependencies are a double-NUL-terminated list, not a C string.
// Preserve every name instead of stopping at the first NUL.
static void copy_dependencies_a(char* dst, u32 cap, const char* src, u32* out_len) {
    if (!dst || cap < 2) {
        if (out_len) *out_len = 0;
        return;
    }
    if (!src) {
        dst[0] = 0;
        dst[1] = 0;
        if (out_len) *out_len = 2;
        return;
    }
    u32 i = 0;
    while (i + 2 < cap) {
        char c = src[i];
        dst[i++] = c;
        if (c == 0 && i >= 2 && dst[i - 2] == 0)
            break;
    }
    if (i < 2 || dst[i - 1] != 0 || dst[i - 2] != 0) {
        if (i + 2 > cap) i = cap - 2;
        dst[i++] = 0;
        dst[i++] = 0;
    }
    if (out_len) *out_len = i;
}

static void copy_dependencies_w(const u16* src, char* dst, u32 cap, u32* out_len) {
    if (!dst || cap < 2) {
        if (out_len) *out_len = 0;
        return;
    }
    if (!src) {
        copy_dependencies_a(dst, cap, nullptr, out_len);
        return;
    }
    u32 units = 0;
    while (units < 512) {
        if (src[units] == 0 && (units == 0 || src[units - 1] == 0)) {
            ++units;
            break;
        }
        ++units;
    }
    i32 n = utf16_to_utf8(src, (i32)units, dst, (i32)cap);
    u32 len = n > 0 ? (u32)n : 0;
    if (len + 2 > cap) len = cap - 2;
    if (len < 2 || dst[len - 1] != 0 || dst[len - 2] != 0) {
        dst[len++] = 0;
        dst[len++] = 0;
    }
    if (out_len) *out_len = len;
}

static u32 dependencies_size_a(const ServiceRecord* rec) {
    return rec->dependencies_len < 2 ? 2 : rec->dependencies_len;
}

static u32 dependencies_size_w(const char* deps, u32 len) {
    i32 n = (deps && len) ? utf8_to_utf16(deps, (i32)len, nullptr, 0) : 0;
    return ((u32)(n > 0 ? n : 0) + 1) * 2;
}

static ServiceRecord* service_find(const char* name) {
    if (!name)
        return nullptr;
    for (ServiceRecord* r = g_services; r; r = r->next) {
        if (strcasecmp(r->name, name) == 0)
            return r;
    }
    return nullptr;
}

static ServiceRecord* service_find_display(const char* display) {
    if (!display)
        return nullptr;
    for (ServiceRecord* r = g_services; r; r = r->next) {
        if (strcasecmp(r->display_name, display) == 0)
            return r;
    }
    return nullptr;
}

static ServiceRecord* service_new(void) {
    ServiceRecord* r = (ServiceRecord*)calloc(1, sizeof(ServiceRecord));
    if (!r)
        return nullptr;
    r->refs = 1; // the service database owns one reference
    r->type = SERVICE_WIN32_OWN_PROCESS;
    r->start_type = SERVICE_DEMAND_START;
    r->error_control = SERVICE_ERROR_NORMAL;
    r->state = SERVICE_STOPPED;
    return r;
}

// Lock held.
static void service_unlink_and_free(ServiceRecord* rec) {
    ServiceRecord** link = &g_services;
    while (*link && *link != rec)
        link = &(*link)->next;
    if (*link == rec)
        *link = rec->next;
    free(rec);
}

// Lock held.
static void service_release(ServiceRecord* rec) {
    if (!rec)
        return;
    if (--rec->refs == 0)
        service_unlink_and_free(rec);
}

static bool scm_valid(u32 handle) {
    ScmObj* s = (ScmObj*)handle_get(handle, HANDLE_SCM);
    return s && s->tag == 0x53434D31; // "SCM1"
}

static ServiceObj* service_from(u32 handle) {
    return (ServiceObj*)handle_get(handle, HANDLE_SERVICE);
}

static void fill_status(const ServiceRecord* rec, SERVICE_STATUS* out) {
    out->dwServiceType = rec->type;
    out->dwCurrentState = rec->state;
    out->dwControlsAccepted = rec->controls_accepted;
    out->dwWin32ExitCode = rec->exit_code;
    out->dwServiceSpecificExitCode = 0;
    out->dwCheckPoint = rec->checkpoint;
    out->dwWaitHint = rec->wait_hint;
}

static void fill_status_process(const ServiceRecord* rec, SERVICE_STATUS_PROCESS* out) {
    fill_status(rec, &out->status);
    out->dwProcessId = rec->process_id;
    out->dwServiceFlags = 0;
}

static bool valid_service_name(const char* name) {
    if (!name || !*name)
        return false;
    for (const char* p = name; *p; p++) {
        if (*p == '/' || *p == '\\')
            return false;
    }
    return true;
}

static u32 alloc_service_handle(ServiceRecord* rec) {
    ServiceObj* obj = (ServiceObj*)calloc(1, sizeof(ServiceObj));
    if (!obj)
        return 0;
    obj->rec = rec;
    u32 h = handle_alloc(HANDLE_SERVICE, obj);
    if (!h) {
        free(obj);
        return 0;
    }
    rec->refs++;
    return h;
}

static bool enum_matches(const ServiceRecord* rec, u32 type, u32 state) {
    if ((rec->type & type) == 0)
        return false;
    if (state == 0x3) // SERVICE_STATE_ALL
        return true;
    if ((state & 0x1) && rec->state != SERVICE_STOPPED)
        return true;
    if ((state & 0x2) && rec->state == SERVICE_STOPPED)
        return true;
    return (state & rec->state) != 0;
}

static u32 enum_struct_size(bool process_info) {
    return process_info ? (u32)sizeof(ENUM_SERVICE_STATUS_PROCESSW)
                        : (u32)sizeof(ENUM_SERVICE_STATUSA);
}

static u32 enum_strings_size(const ServiceRecord* rec, bool wide) {
    u32 name = wide ? a_to_w_length(rec->name) * 2 : (u32)strlen(rec->name) + 1;
    u32 display = wide ? a_to_w_length(rec->display_name) * 2
                       : (u32)strlen(rec->display_name) + 1;
    return (name + display + 3) & ~3u;
}

static u32 enum_entry_size(const ServiceRecord* rec, bool wide, bool process_info) {
    return enum_struct_size(process_info) + enum_strings_size(rec, wide);
}

static void enum_write_entry(const ServiceRecord* rec, u8* struct_dst, u8* str_dst,
                             bool wide, bool process_info) {
    if (wide) {
        u32 name_wlen = a_to_w_length(rec->name);
        u32 disp_wlen = a_to_w_length(rec->display_name);
        u16* name = (u16*)str_dst;
        u16* display = (u16*)(str_dst + name_wlen * 2);
        copy_a_to_w(rec->name, name, name_wlen);
        copy_a_to_w(rec->display_name, display, disp_wlen);
        if (process_info) {
            ENUM_SERVICE_STATUS_PROCESSW* e = (ENUM_SERVICE_STATUS_PROCESSW*)struct_dst;
            e->lpServiceName = name;
            e->lpDisplayName = display;
            fill_status_process(rec, &e->ServiceStatus);
        } else {
            struct EntryW {
                u16* name;
                u16* display;
                SERVICE_STATUS status;
            };
            EntryW* e = (EntryW*)struct_dst;
            e->name = name;
            e->display = display;
            fill_status(rec, &e->status);
        }
        return;
    }
    u32 name_len = (u32)strlen(rec->name) + 1;
    u32 disp_len = (u32)strlen(rec->display_name) + 1;
    char* name = (char*)str_dst;
    char* display = name + name_len;
    copy_a(name, name_len, rec->name);
    copy_a(display, disp_len, rec->display_name);
    if (process_info) {
        struct EntryA {
            char* name;
            char* display;
            SERVICE_STATUS_PROCESS status;
        };
        EntryA* e = (EntryA*)struct_dst;
        e->name = name;
        e->display = display;
        fill_status_process(rec, &e->status);
    } else {
        ENUM_SERVICE_STATUSA* e = (ENUM_SERVICE_STATUSA*)struct_dst;
        e->lpServiceName = name;
        e->lpDisplayName = display;
        fill_status(rec, &e->ServiceStatus);
    }
}

extern "C" {

u32 MEW4GAPI OpenSCManagerA(const char* machine, const char* database, u32 access) {
    (void)machine; (void)database; (void)access;
    ScmObj* s = (ScmObj*)calloc(1, sizeof(ScmObj));
    if (!s) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    s->tag = 0x53434D31;
    u32 h = handle_alloc(HANDLE_SCM, s);
    if (!h) {
        free(s);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    return h;
}

u32 MEW4GAPI OpenSCManagerW(const u16* machine, const u16* database, u32 access) {
    char ma[256], db[128];
    copy_w_to_a(machine, ma, sizeof(ma));
    copy_w_to_a(database, db, sizeof(db));
    return OpenSCManagerA(machine ? ma : nullptr, database ? db : nullptr, access);
}

u32 MEW4GAPI CreateServiceA(u32 scm, const char* name, const char* display, u32 access,
                            u32 type, u32 start, u32 error_control, const char* binary,
                            const char* load_order, u32* tag, const char* dependencies,
                            const char* account, const char* password) {
    (void)access;
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (!valid_service_name(name)) {
        teb_set_last_error(ERROR_INVALID_NAME_LOCAL);
        return 0;
    }
    if (type == SERVICE_NO_CHANGE || start == SERVICE_NO_CHANGE ||
        error_control == SERVICE_NO_CHANGE) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_service_lock);
    if (service_find(name)) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_EXISTS);
        return 0;
    }
    ServiceRecord* rec = service_new();
    if (!rec) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    copy_a(rec->name, sizeof(rec->name), name);
    copy_a(rec->display_name, sizeof(rec->display_name), display ? display : name);
    copy_a(rec->binary_path, sizeof(rec->binary_path), binary);
    copy_a(rec->load_order, sizeof(rec->load_order), load_order);
    copy_dependencies_a(rec->dependencies, sizeof(rec->dependencies), dependencies,
                        &rec->dependencies_len);
    copy_a(rec->account, sizeof(rec->account), account);
    copy_a(rec->password, sizeof(rec->password), password);
    rec->type = type;
    rec->start_type = start;
    rec->error_control = error_control;
    rec->tag_id = ++g_tag_counter;
    u32 h = alloc_service_handle(rec);
    if (!h) {
        free(rec);
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    rec->next = g_services;
    g_services = rec;
    mew4g_mutex_unlock(&g_service_lock);
    if (tag)
        *tag = rec->tag_id;
    return h;
}

u32 MEW4GAPI CreateServiceW(u32 scm, const u16* name, const u16* display, u32 access,
                            u32 type, u32 start, u32 error_control, const u16* binary,
                            const u16* load_order, u32* tag, const u16* dependencies,
                            const u16* account, const u16* password) {
    char na[128], di[256], bi[512], lo[128], de[256], ac[128], pw[128];
    copy_w_to_a(name, na, sizeof(na));
    copy_w_to_a(display, di, sizeof(di));
    copy_w_to_a(binary, bi, sizeof(bi));
    copy_w_to_a(load_order, lo, sizeof(lo));
    copy_dependencies_w(dependencies, de, sizeof(de), nullptr);
    copy_w_to_a(account, ac, sizeof(ac));
    copy_w_to_a(password, pw, sizeof(pw));
    return CreateServiceA(scm, name ? na : nullptr, display ? di : nullptr, access, type,
                          start, error_control, binary ? bi : nullptr,
                          load_order ? lo : nullptr, tag,
                          dependencies ? de : nullptr, account ? ac : nullptr,
                          password ? pw : nullptr);
}

u32 MEW4GAPI OpenServiceA(u32 scm, const char* name, u32 access) {
    (void)access;
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    mew4g_mutex_lock(&g_service_lock);
    ServiceRecord* rec = service_find(name);
    u32 h = 0;
    if (rec)
        h = alloc_service_handle(rec);
    mew4g_mutex_unlock(&g_service_lock);
    if (!rec) {
        teb_set_last_error(ERROR_SERVICE_DOES_NOT_EXIST);
        return 0;
    }
    if (!h)
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
    return h;
}

u32 MEW4GAPI OpenServiceW(u32 scm, const u16* name, u32 access) {
    char na[128];
    copy_w_to_a(name, na, sizeof(na));
    return OpenServiceA(scm, name ? na : nullptr, access);
}

BOOL MEW4GAPI CloseServiceHandle(u32 handle) {
    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    mew4g_mutex_lock(&g_service_lock);
    HandleType actual = HANDLE_NONE;
    if (!handle_get_any(handle, &actual) ||
        (actual != HANDLE_SERVICE && actual != HANDLE_SCM && actual != HANDLE_OTHER)) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (actual == HANDLE_OTHER) {
        StatusHandle* sh = (StatusHandle*)handle_get(handle, HANDLE_OTHER);
        if (!sh || sh->magic != kStatusHandleMagic) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
    }
    if (!handle_close(handle, &ptr, &type, HANDLE_NONE, false, actual)) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (type == HANDLE_SERVICE && ptr) {
        ServiceObj* obj = (ServiceObj*)ptr;
        service_release(obj->rec);
        free(obj);
    } else if (type == HANDLE_SCM && ptr) {
        free(ptr);
    } else if (type == HANDLE_OTHER && ptr) {
        StatusHandle* sh = (StatusHandle*)ptr;
        service_release(sh->rec);
        free(sh);
    }
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI DeleteService(u32 service) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    if (rec->delete_pending) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_MARKED_FOR_DELETE);
        return FALSE_;
    }
    rec->delete_pending = true;
    // Drop the database reference; open handles keep the record alive.
    service_release(rec);
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI StartServiceA(u32 service, u32 argc, const char** argv) {
    (void)argc; (void)argv;
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    if (rec->delete_pending) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_MARKED_FOR_DELETE);
        return FALSE_;
    }
    if (rec->start_type == SERVICE_DISABLED) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_DISABLED);
        return FALSE_;
    }
    if (rec->state == SERVICE_RUNNING || rec->state == SERVICE_START_PENDING ||
        rec->state == SERVICE_CONTINUE_PENDING) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_ALREADY_RUNNING);
        return FALSE_;
    }
    rec->state = SERVICE_RUNNING;
    rec->controls_accepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PAUSE_CONTINUE |
                             SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_PARAMCHANGE |
                             SERVICE_ACCEPT_NETBINDCHANGE |
                             SERVICE_ACCEPT_HARDWAREPROFILECHANGE |
                             SERVICE_ACCEPT_POWEREVENT | SERVICE_ACCEPT_SESSIONCHANGE;
    rec->process_id = 1; // the only emulated process
    rec->exit_code = 0;
    rec->checkpoint = 0;
    rec->wait_hint = 0;
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI StartServiceW(u32 service, u32 argc, const u16** argv) {
    (void)argv;
    return StartServiceA(service, argc, nullptr);
}

BOOL MEW4GAPI ControlService(u32 service, u32 control, SERVICE_STATUS* status) {
    void* handler = nullptr;
    void* context = nullptr;
    u32 kind = 0;
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN: {
        if (rec->state != SERVICE_RUNNING && rec->state != SERVICE_PAUSED) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_NOT_ACTIVE);
            return FALSE_;
        }
        u32 required = (control == SERVICE_CONTROL_SHUTDOWN) ? SERVICE_ACCEPT_SHUTDOWN : SERVICE_ACCEPT_STOP;
        if (!(rec->controls_accepted & required)) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_CANNOT_ACCEPT_CTRL);
            return FALSE_;
        }
        rec->state = SERVICE_STOPPED;
        rec->controls_accepted = 0;
        rec->process_id = 0;
        rec->checkpoint = 0;
        rec->wait_hint = 0;
        break;
    }
    case SERVICE_CONTROL_PAUSE:
        if (rec->state != SERVICE_RUNNING) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_NOT_ACTIVE);
            return FALSE_;
        }
        if (!(rec->controls_accepted & SERVICE_ACCEPT_PAUSE_CONTINUE)) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_CANNOT_ACCEPT_CTRL);
            return FALSE_;
        }
        rec->state = SERVICE_PAUSED;
        break;
    case SERVICE_CONTROL_CONTINUE:
        if (rec->state != SERVICE_PAUSED) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_NOT_ACTIVE);
            return FALSE_;
        }
        if (!(rec->controls_accepted & SERVICE_ACCEPT_PAUSE_CONTINUE)) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_CANNOT_ACCEPT_CTRL);
            return FALSE_;
        }
        rec->state = SERVICE_RUNNING;
        break;
    case SERVICE_CONTROL_INTERROGATE:
    case SERVICE_CONTROL_PARAMCHANGE:
    case SERVICE_CONTROL_NETBINDCHANGE:
        if (rec->state == SERVICE_STOPPED) {
            mew4g_mutex_unlock(&g_service_lock);
            teb_set_last_error(ERROR_SERVICE_NOT_ACTIVE);
            return FALSE_;
        }
        break;
    default:
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_SERVICE_CONTROL);
        return FALSE_;
    }
    if (status)
        fill_status(rec, status);
    handler = rec->handler_fn;
    context = rec->handler_context;
    kind = rec->handler_kind;
    mew4g_mutex_unlock(&g_service_lock);
    if (handler && kind == 1) {
        GuestCallFp fp;
        ((void(MEW4GAPI*)(u32))handler)(control);
    } else if (handler && kind == 2) {
        GuestCallFp fp;
        ((u32(MEW4GAPI*)(u32, u32, void*, void*))handler)(control, 0, nullptr, context);
    }
    return TRUE_;
}

BOOL MEW4GAPI QueryServiceStatus(u32 service, SERVICE_STATUS* status) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !status) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    fill_status(obj->rec, status);
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI QueryServiceStatusEx(u32 service, u32 level, void* buffer, u32 length,
                                  u32* needed) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !needed) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (level != SC_STATUS_PROCESS_INFO) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_LEVEL_LOCAL);
        return FALSE_;
    }
    u32 need = (u32)sizeof(SERVICE_STATUS_PROCESS);
    *needed = need;
    if (!buffer || length < need) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    fill_status_process(obj->rec, (SERVICE_STATUS_PROCESS*)buffer);
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

static bool write_config_a(ServiceRecord* rec, void* buffer, u32 length, u32* needed) {
    u32 need = (u32)sizeof(QUERY_SERVICE_CONFIGA);
    need += (u32)strlen(rec->binary_path) + 1;
    need += (u32)strlen(rec->load_order) + 1;
    need += dependencies_size_a(rec);
    need += (u32)strlen(rec->account) + 1;
    need += (u32)strlen(rec->display_name) + 1;
    *needed = need;
    if (!buffer || length < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return false;
    }
    QUERY_SERVICE_CONFIGA* cfg = (QUERY_SERVICE_CONFIGA*)buffer;
    cfg->dwServiceType = rec->type;
    cfg->dwStartType = rec->start_type;
    cfg->dwErrorControl = rec->error_control;
    u8* p = (u8*)buffer + sizeof(QUERY_SERVICE_CONFIGA);
    cfg->lpBinaryPathName = (char*)p;
    copy_a(cfg->lpBinaryPathName, (u32)strlen(rec->binary_path) + 1, rec->binary_path);
    p += strlen(rec->binary_path) + 1;
    cfg->lpLoadOrderGroup = (char*)p;
    copy_a(cfg->lpLoadOrderGroup, (u32)strlen(rec->load_order) + 1, rec->load_order);
    p += strlen(rec->load_order) + 1;
    cfg->dwTagId = rec->tag_id;
    cfg->lpDependencies = (char*)p;
    memcpy(cfg->lpDependencies, rec->dependencies, dependencies_size_a(rec));
    p += dependencies_size_a(rec);
    cfg->lpServiceStartName = (char*)p;
    copy_a(cfg->lpServiceStartName, (u32)strlen(rec->account) + 1, rec->account);
    p += strlen(rec->account) + 1;
    cfg->lpDisplayName = (char*)p;
    copy_a(cfg->lpDisplayName, (u32)strlen(rec->display_name) + 1, rec->display_name);
    return true;
}

static bool write_config_w(ServiceRecord* rec, void* buffer, u32 length, u32* needed) {
    u32 need = (u32)sizeof(QUERY_SERVICE_CONFIGW);
    need += a_to_w_length(rec->binary_path) * 2;
    need += a_to_w_length(rec->load_order) * 2;
    need += dependencies_size_w(rec->dependencies, rec->dependencies_len);
    need += a_to_w_length(rec->account) * 2;
    need += a_to_w_length(rec->display_name) * 2;
    *needed = need;
    if (!buffer || length < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return false;
    }
    QUERY_SERVICE_CONFIGW* cfg = (QUERY_SERVICE_CONFIGW*)buffer;
    cfg->dwServiceType = rec->type;
    cfg->dwStartType = rec->start_type;
    cfg->dwErrorControl = rec->error_control;
    u8* p = (u8*)buffer + sizeof(QUERY_SERVICE_CONFIGW);
    cfg->lpBinaryPathName = (u16*)p;
    copy_a_to_w(rec->binary_path, cfg->lpBinaryPathName, a_to_w_length(rec->binary_path));
    p += a_to_w_length(rec->binary_path) * 2;
    cfg->lpLoadOrderGroup = (u16*)p;
    copy_a_to_w(rec->load_order, cfg->lpLoadOrderGroup, a_to_w_length(rec->load_order));
    p += a_to_w_length(rec->load_order) * 2;
    cfg->dwTagId = rec->tag_id;
    cfg->lpDependencies = (u16*)p;
    {
        u32 units = dependencies_size_w(rec->dependencies, rec->dependencies_len) / 2;
        utf8_to_utf16(rec->dependencies, (i32)rec->dependencies_len, cfg->lpDependencies,
                      (i32)units);
        cfg->lpDependencies[units - 1] = 0;
    }
    p += dependencies_size_w(rec->dependencies, rec->dependencies_len);
    cfg->lpServiceStartName = (u16*)p;
    copy_a_to_w(rec->account, cfg->lpServiceStartName, a_to_w_length(rec->account));
    p += a_to_w_length(rec->account) * 2;
    cfg->lpDisplayName = (u16*)p;
    copy_a_to_w(rec->display_name, cfg->lpDisplayName, a_to_w_length(rec->display_name));
    return true;
}

BOOL MEW4GAPI QueryServiceConfigA(u32 service, void* buffer, u32 length, u32* needed) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !needed) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    bool ok = write_config_a(obj->rec, buffer, length, needed);
    mew4g_mutex_unlock(&g_service_lock);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI QueryServiceConfigW(u32 service, void* buffer, u32 length, u32* needed) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !needed) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    bool ok = write_config_w(obj->rec, buffer, length, needed);
    mew4g_mutex_unlock(&g_service_lock);
    return ok ? TRUE_ : FALSE_;
}

static void update_string(u32 field, char* dst, u32 cap, const char* value) {
    if (field != SERVICE_NO_CHANGE && value)
        copy_a(dst, cap, value);
}

BOOL MEW4GAPI ChangeServiceConfigA(u32 service, u32 type, u32 start, u32 error_control,
                                  const char* binary, const char* load_order, u32* tag,
                                  const char* dependencies, const char* account,
                                  const char* password, const char* display) {
    (void)tag;
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    if (rec->delete_pending) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_MARKED_FOR_DELETE);
        return FALSE_;
    }
    if (type != SERVICE_NO_CHANGE)
        rec->type = type;
    if (start != SERVICE_NO_CHANGE)
        rec->start_type = start;
    if (error_control != SERVICE_NO_CHANGE)
        rec->error_control = error_control;
    update_string(0, rec->binary_path, sizeof(rec->binary_path), binary);
    update_string(0, rec->load_order, sizeof(rec->load_order), load_order);
    if (dependencies)
        copy_dependencies_a(rec->dependencies, sizeof(rec->dependencies), dependencies,
                            &rec->dependencies_len);
    update_string(0, rec->account, sizeof(rec->account), account);
    update_string(0, rec->password, sizeof(rec->password), password);
    update_string(0, rec->display_name, sizeof(rec->display_name), display);
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI ChangeServiceConfigW(u32 service, u32 type, u32 start, u32 error_control,
                                  const u16* binary, const u16* load_order, u32* tag,
                                  const u16* dependencies, const u16* account,
                                  const u16* password, const u16* display) {
    char bi[512], lo[128], de[256], ac[128], pw[128], di[256];
    copy_w_to_a(binary, bi, sizeof(bi));
    copy_w_to_a(load_order, lo, sizeof(lo));
    copy_dependencies_w(dependencies, de, sizeof(de), nullptr);
    copy_w_to_a(account, ac, sizeof(ac));
    copy_w_to_a(password, pw, sizeof(pw));
    copy_w_to_a(display, di, sizeof(di));
    return ChangeServiceConfigA(service, type, start, error_control,
                                binary ? bi : nullptr, load_order ? lo : nullptr, tag,
                                dependencies ? de : nullptr, account ? ac : nullptr,
                                password ? pw : nullptr, display ? di : nullptr);
}

BOOL MEW4GAPI ChangeServiceConfig2A(u32 service, u32 level, void* info) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !info) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    bool ok = true;
    if (level == 1) { // SERVICE_CONFIG_DESCRIPTION
        SERVICE_DESCRIPTIONA* desc = (SERVICE_DESCRIPTIONA*)info;
        copy_a(rec->description, sizeof(rec->description), desc->lpDescription);
    } else if (level == 3) { // SERVICE_CONFIG_DELAYED_AUTO_START_INFO
        rec->delayed_auto_start = *(u32*)info != 0;
    } else if (level == 2 || level == 4 || level == 5 || level == 6) {
        // Failure actions, failure flag, SID type and required privileges are
        // accepted but not used by the emulated SCM.
    } else {
        ok = false;
    }
    mew4g_mutex_unlock(&g_service_lock);
    if (!ok) {
        teb_set_last_error(ERROR_INVALID_LEVEL_LOCAL);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI ChangeServiceConfig2W(u32 service, u32 level, void* info) {
    ServiceObj* obj = service_from(service);
    if (!obj || !info) {
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (level == 1) {
        SERVICE_DESCRIPTIONW* desc = (SERVICE_DESCRIPTIONW*)info;
        char tmp[256];
        copy_w_to_a(desc->lpDescription, tmp, sizeof(tmp));
        SERVICE_DESCRIPTIONA a{tmp};
        return ChangeServiceConfig2A(service, level, &a);
    }
    return ChangeServiceConfig2A(service, level, info);
}

BOOL MEW4GAPI QueryServiceConfig2A(u32 service, u32 level, void* buffer, u32 length,
                                  u32* needed) {
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !needed) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    ServiceRecord* rec = obj->rec;
    u32 need = 0;
    switch (level) {
    case 1: need = (u32)sizeof(SERVICE_DESCRIPTIONA) + (u32)strlen(rec->description) + 1; break;
    case 2: need = 20; break; // SERVICE_FAILURE_ACTIONS (no actions)
    case 3: need = 4; break;  // SERVICE_DELAYED_AUTO_START_INFO
    case 4: need = 4; break;  // SERVICE_FAILURE_ACTIONS_FLAG
    case 5: need = 4; break;  // SERVICE_SID_INFO
    case 6: need = 8; break;  // SERVICE_REQUIRED_PRIVILEGES_INFO
    default:
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_LEVEL_LOCAL);
        return FALSE_;
    }
    *needed = need;
    if (!buffer || length < need) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    memset(buffer, 0, need);
    if (level == 1) {
        SERVICE_DESCRIPTIONA* desc = (SERVICE_DESCRIPTIONA*)buffer;
        desc->lpDescription = (char*)((u8*)buffer + sizeof(SERVICE_DESCRIPTIONA));
        copy_a(desc->lpDescription, (u32)strlen(rec->description) + 1, rec->description);
    } else if (level == 3) {
        *(u32*)buffer = rec->delayed_auto_start ? 1 : 0;
    }
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI QueryServiceConfig2W(u32 service, u32 level, void* buffer, u32 length,
                                  u32* needed) {
    if (level != 1)
        return QueryServiceConfig2A(service, level, buffer, length, needed);
    mew4g_mutex_lock(&g_service_lock);
    ServiceObj* obj = service_from(service);
    if (!obj || !needed) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(obj ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 wchars = a_to_w_length(obj->rec->description);
    u32 need = (u32)sizeof(SERVICE_DESCRIPTIONW) + wchars * 2;
    *needed = need;
    if (!buffer || length < need) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    SERVICE_DESCRIPTIONW* desc = (SERVICE_DESCRIPTIONW*)buffer;
    desc->lpDescription = (u16*)((u8*)buffer + sizeof(SERVICE_DESCRIPTIONW));
    copy_a_to_w(obj->rec->description, desc->lpDescription, wchars);
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

static BOOL enum_services(u32 scm, u32 type, u32 state, bool process_info, void* buffer,
                          u32 length, u32* needed, u32* returned, u32* resume,
                          bool wide) {
    if (!needed || !returned) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_service_lock);
    u32 skip = resume ? *resume : 0;
    u32 match_index = 0;
    u32 total = 0;
    u32 remaining = 0;
    u32 fit_count = 0;
    u32 fit_bytes = 0;
    bool fitting = buffer != nullptr;
    for (ServiceRecord* rec = g_services; rec; rec = rec->next) {
        if (!enum_matches(rec, type, state))
            continue;
        if (match_index++ < skip)
            continue;
        u32 entry_bytes = enum_entry_size(rec, wide, process_info);
        remaining++;
        total += entry_bytes;
        if (fitting && fit_bytes + entry_bytes <= length) {
            fit_bytes += entry_bytes;
            fit_count++;
        } else {
            fitting = false;
        }
    }
    *needed = (fit_count < remaining) ? (total - fit_bytes) : 0;
    if (remaining > 0 && fit_count == 0) {
        mew4g_mutex_unlock(&g_service_lock);
        *returned = 0;
        teb_set_last_error(ERROR_MORE_DATA_LOCAL);
        return FALSE_;
    }
    u8* base = (u8*)buffer;
    u32 struct_sz = enum_struct_size(process_info);
    u8* str_ptr = base + fit_count * struct_sz;
    u32 written = 0;
    u32 index = 0;
    for (ServiceRecord* rec = g_services; rec && written < fit_count; rec = rec->next) {
        if (!enum_matches(rec, type, state))
            continue;
        if (index++ < skip)
            continue;
        enum_write_entry(rec, base + written * struct_sz, str_ptr, wide, process_info);
        str_ptr += enum_strings_size(rec, wide);
        written++;
    }
    mew4g_mutex_unlock(&g_service_lock);
    *returned = written;
    if (written < remaining) {
        if (resume)
            *resume = skip + written;
        teb_set_last_error(ERROR_MORE_DATA_LOCAL);
        return FALSE_;
    }
    if (resume)
        *resume = 0;
    return TRUE_;
}

BOOL MEW4GAPI EnumServicesStatusA(u32 scm, u32 type, u32 state, void* buffer, u32 length,
                                 u32* needed, u32* returned, u32* resume) {
    return enum_services(scm, type, state, false, buffer, length, needed, returned, resume,
                         false);
}

BOOL MEW4GAPI EnumServicesStatusW(u32 scm, u32 type, u32 state, void* buffer, u32 length,
                                 u32* needed, u32* returned, u32* resume) {
    return enum_services(scm, type, state, false, buffer, length, needed, returned, resume,
                         true);
}

BOOL MEW4GAPI EnumServicesStatusExA(u32 scm, u32 level, u32 type, u32 state, void* buffer,
                                   u32 length, u32* needed, u32* returned, u32* resume,
                                   const char* group) {
    (void)group;
    if (level != SC_STATUS_PROCESS_INFO) {
        teb_set_last_error(ERROR_INVALID_LEVEL_LOCAL);
        return FALSE_;
    }
    return enum_services(scm, type, state, true, buffer, length, needed, returned, resume,
                         false);
}

BOOL MEW4GAPI EnumServicesStatusExW(u32 scm, u32 level, u32 type, u32 state, void* buffer,
                                   u32 length, u32* needed, u32* returned, u32* resume,
                                   const u16* group) {
    (void)group;
    if (level != SC_STATUS_PROCESS_INFO) {
        teb_set_last_error(ERROR_INVALID_LEVEL_LOCAL);
        return FALSE_;
    }
    return enum_services(scm, type, state, true, buffer, length, needed, returned, resume,
                         true);
}

BOOL MEW4GAPI EnumDependentServicesA(u32 service, u32 state, void* buffer, u32 length,
                                    u32* needed, u32* returned) {
    (void)state; (void)buffer; (void)length;
    if (!service_from(service)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!needed || !returned) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *needed = 0;
    *returned = 0;
    return TRUE_;
}

BOOL MEW4GAPI EnumDependentServicesW(u32 service, u32 state, void* buffer, u32 length,
                                    u32* needed, u32* returned) {
    return EnumDependentServicesA(service, state, buffer, length, needed, returned);
}

static BOOL service_name_api(u32 scm, const char* in, char* out, u32* size, bool display) {
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!in || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_service_lock);
    ServiceRecord* rec = display ? service_find(in) : service_find_display(in);
    u32 len = rec ? (u32)(display ? strlen(rec->display_name) : strlen(rec->name)) : 0;
    if (rec && (!out || *size < len + 1)) {
        *size = len;
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    if (rec) {
        copy_a(out, len + 1, display ? rec->display_name : rec->name);
        *size = len;
    }
    mew4g_mutex_unlock(&g_service_lock);
    if (!rec) {
        teb_set_last_error(ERROR_SERVICE_DOES_NOT_EXIST);
        return FALSE_;
    }
    return TRUE_;
}

static BOOL service_name_api_w(u32 scm, const u16* in, u16* out, u32* size, bool display) {
    char name[128];
    copy_w_to_a(in, name, sizeof(name));
    if (!in || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_service_lock);
    ServiceRecord* rec = display ? service_find(name) : service_find_display(name);
    const char* value = rec ? (display ? rec->display_name : rec->name) : "";
    u32 need = rec ? a_to_w_length(value) : 0;
    u32 chars = need > 0 ? need - 1 : 0;
    if (rec && (!out || *size < need)) {
        *size = chars;
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    if (rec) {
        copy_a_to_w(value, out, need);
        *size = chars;
    }
    mew4g_mutex_unlock(&g_service_lock);
    if (!rec) {
        teb_set_last_error(ERROR_SERVICE_DOES_NOT_EXIST);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetServiceDisplayNameA(u32 scm, const char* name, char* display, u32* size) {
    return service_name_api(scm, name, display, size, true);
}

BOOL MEW4GAPI GetServiceDisplayNameW(u32 scm, const u16* name, u16* display, u32* size) {
    return service_name_api_w(scm, name, display, size, true);
}

BOOL MEW4GAPI GetServiceKeyNameA(u32 scm, const char* display, char* name, u32* size) {
    return service_name_api(scm, display, name, size, false);
}

BOOL MEW4GAPI GetServiceKeyNameW(u32 scm, const u16* display, u16* name, u32* size) {
    return service_name_api_w(scm, display, name, size, false);
}

constexpr u32 kScmLockMagic = 0x53434C4B; // 'SCLK'

u32 MEW4GAPI LockServiceDatabase(u32 scm) {
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    u32* lock = (u32*)calloc(1, sizeof(u32));
    if (!lock) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    *lock = kScmLockMagic;
    u32 handle = handle_alloc(HANDLE_OTHER, lock);
    if (!handle) {
        free(lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    mew4g_mutex_lock(&g_service_lock);
    u32 tid = guest_thread_current_id();
    if (g_scm_lock_count && g_scm_lock_owner != tid) {
        mew4g_mutex_unlock(&g_service_lock);
        handle_close(handle, nullptr, nullptr);
        free(lock);
        teb_set_last_error(ERROR_SERVICE_DATABASE_LOCKED);
        return 0;
    }
    g_scm_lock_owner = tid;
    g_scm_lock_count++;
    mew4g_mutex_unlock(&g_service_lock);
    return handle;
}

BOOL MEW4GAPI UnlockServiceDatabase(u32 lock) {
    mew4g_mutex_lock(&g_service_lock);
    u32* magic = (u32*)handle_get(lock, HANDLE_OTHER);
    if (!magic || *magic != kScmLockMagic) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    void* ptr = nullptr;
    if (!handle_close(lock, &ptr, nullptr)) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    free(ptr);
    if (g_scm_lock_count)
        g_scm_lock_count--;
    if (!g_scm_lock_count)
        g_scm_lock_owner = 0;
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

static BOOL query_lock_status(u32 scm, void* buffer, u32 length, u32* needed, bool wide) {
    if (!scm_valid(scm)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!needed) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    const char* owner = "mew4g";
    mew4g_mutex_lock(&g_service_lock);
    bool locked = g_scm_lock_count != 0;
    u32 need = wide ? (u32)(4 + 4 + 4 + a_to_w_length(owner) * 2)
                    : (u32)(4 + 4 + 4 + strlen(owner) + 1);
    *needed = need;
    if (!buffer || length < need) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    memset(buffer, 0, need);
    u8* p = (u8*)buffer + 12;
    if (wide) {
        SERVICE_LOCK_STATUSW* st = (SERVICE_LOCK_STATUSW*)buffer;
        st->fIsLocked = locked ? 1 : 0;
        st->lpLockOwner = (u16*)p;
        copy_a_to_w(owner, st->lpLockOwner, a_to_w_length(owner));
        st->dwLockDuration = locked ? 1 : 0;
    } else {
        SERVICE_LOCK_STATUSA* st = (SERVICE_LOCK_STATUSA*)buffer;
        st->fIsLocked = locked ? 1 : 0;
        st->lpLockOwner = (char*)p;
        copy_a(st->lpLockOwner, (u32)strlen(owner) + 1, owner);
        st->dwLockDuration = locked ? 1 : 0;
    }
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

BOOL MEW4GAPI QueryServiceLockStatusA(u32 scm, void* buffer, u32 length, u32* needed) {
    return query_lock_status(scm, buffer, length, needed, false);
}

BOOL MEW4GAPI QueryServiceLockStatusW(u32 scm, void* buffer, u32 length, u32* needed) {
    return query_lock_status(scm, buffer, length, needed, true);
}

// Services are never launched: CreateProcess is a stub, so an executable that
// calls the dispatcher was not started by the emulated SCM and gets the same
// error Windows reports when a service image is run from a console.
BOOL MEW4GAPI StartServiceCtrlDispatcherA(const void* table) {
    if (!table) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    teb_set_last_error(ERROR_FAILED_SERVICE_CONTROLLER_CONNECT);
    return FALSE_;
}

BOOL MEW4GAPI StartServiceCtrlDispatcherW(const void* table) {
    return StartServiceCtrlDispatcherA(table);
}

static u32 register_handler(const char* name, void* fn, void* context, u32 kind) {
    if (!name || !fn) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_service_lock);
    ServiceRecord* rec = service_find(name);
    if (!rec) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_SERVICE_DOES_NOT_EXIST);
        return 0;
    }
    rec->handler_fn = fn;
    rec->handler_context = context;
    rec->handler_kind = kind;
    rec->refs++;
    mew4g_mutex_unlock(&g_service_lock);
    StatusHandle* sh = (StatusHandle*)calloc(1, sizeof(StatusHandle));
    if (!sh) {
        mew4g_mutex_lock(&g_service_lock);
        service_release(rec);
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    sh->magic = kStatusHandleMagic;
    sh->rec = rec;
    u32 h = handle_alloc(HANDLE_OTHER, sh);
    if (!h) {
        free(sh);
        mew4g_mutex_lock(&g_service_lock);
        service_release(rec);
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY_LOCAL);
        return 0;
    }
    return h;
}

u32 MEW4GAPI RegisterServiceCtrlHandlerA(const char* name, void* handler) {
    return register_handler(name, handler, nullptr, 1);
}

u32 MEW4GAPI RegisterServiceCtrlHandlerW(const u16* name, void* handler) {
    char na[128];
    copy_w_to_a(name, na, sizeof(na));
    return register_handler(name ? na : nullptr, handler, nullptr, 1);
}

u32 MEW4GAPI RegisterServiceCtrlHandlerExA(const char* name, void* handler, void* context) {
    return register_handler(name, handler, context, 2);
}

u32 MEW4GAPI RegisterServiceCtrlHandlerExW(const u16* name, void* handler, void* context) {
    char na[128];
    copy_w_to_a(name, na, sizeof(na));
    return register_handler(name ? na : nullptr, handler, context, 2);
}

BOOL MEW4GAPI SetServiceStatus(u32 status_handle, const SERVICE_STATUS* status) {
    mew4g_mutex_lock(&g_service_lock);
    StatusHandle* sh = (StatusHandle*)handle_get(status_handle, HANDLE_OTHER);
    if (!sh || sh->magic != kStatusHandleMagic) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!status) {
        mew4g_mutex_unlock(&g_service_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    ServiceRecord* rec = sh->rec;
    rec->state = status->dwCurrentState;
    rec->controls_accepted = status->dwControlsAccepted;
    rec->exit_code = status->dwWin32ExitCode;
    rec->checkpoint = status->dwCheckPoint;
    rec->wait_hint = status->dwWaitHint;
    if (rec->state == SERVICE_STOPPED)
        rec->process_id = 0;
    mew4g_mutex_unlock(&g_service_lock);
    return TRUE_;
}

} // extern "C"

void services_close_object(void* ptr, u32 type) {
    if (!ptr)
        return;
    if (type == HANDLE_SERVICE) {
        ServiceObj* obj = (ServiceObj*)ptr;
        mew4g_mutex_lock(&g_service_lock);
        service_release(obj->rec);
        mew4g_mutex_unlock(&g_service_lock);
        free(obj);
    } else if (type == HANDLE_SCM) {
        free(ptr);
    }
}

static const ModuleExport g_service_exports[] = {
    {"OpenSCManagerA", 0, (void*)(uptr)&OpenSCManagerA, nullptr},
    {"OpenSCManagerW", 0, (void*)(uptr)&OpenSCManagerW, nullptr},
    {"CreateServiceA", 0, (void*)(uptr)&CreateServiceA, nullptr},
    {"CreateServiceW", 0, (void*)(uptr)&CreateServiceW, nullptr},
    {"OpenServiceA", 0, (void*)(uptr)&OpenServiceA, nullptr},
    {"OpenServiceW", 0, (void*)(uptr)&OpenServiceW, nullptr},
    {"CloseServiceHandle", 0, (void*)(uptr)&CloseServiceHandle, nullptr},
    {"DeleteService", 0, (void*)(uptr)&DeleteService, nullptr},
    {"StartServiceA", 0, (void*)(uptr)&StartServiceA, nullptr},
    {"StartServiceW", 0, (void*)(uptr)&StartServiceW, nullptr},
    {"ControlService", 0, (void*)(uptr)&ControlService, nullptr},
    {"QueryServiceStatus", 0, (void*)(uptr)&QueryServiceStatus, nullptr},
    {"QueryServiceStatusEx", 0, (void*)(uptr)&QueryServiceStatusEx, nullptr},
    {"QueryServiceConfigA", 0, (void*)(uptr)&QueryServiceConfigA, nullptr},
    {"QueryServiceConfigW", 0, (void*)(uptr)&QueryServiceConfigW, nullptr},
    {"ChangeServiceConfigA", 0, (void*)(uptr)&ChangeServiceConfigA, nullptr},
    {"ChangeServiceConfigW", 0, (void*)(uptr)&ChangeServiceConfigW, nullptr},
    {"ChangeServiceConfig2A", 0, (void*)(uptr)&ChangeServiceConfig2A, nullptr},
    {"ChangeServiceConfig2W", 0, (void*)(uptr)&ChangeServiceConfig2W, nullptr},
    {"QueryServiceConfig2A", 0, (void*)(uptr)&QueryServiceConfig2A, nullptr},
    {"QueryServiceConfig2W", 0, (void*)(uptr)&QueryServiceConfig2W, nullptr},
    {"EnumServicesStatusA", 0, (void*)(uptr)&EnumServicesStatusA, nullptr},
    {"EnumServicesStatusW", 0, (void*)(uptr)&EnumServicesStatusW, nullptr},
    {"EnumServicesStatusExA", 0, (void*)(uptr)&EnumServicesStatusExA, nullptr},
    {"EnumServicesStatusExW", 0, (void*)(uptr)&EnumServicesStatusExW, nullptr},
    {"EnumDependentServicesA", 0, (void*)(uptr)&EnumDependentServicesA, nullptr},
    {"EnumDependentServicesW", 0, (void*)(uptr)&EnumDependentServicesW, nullptr},
    {"GetServiceDisplayNameA", 0, (void*)(uptr)&GetServiceDisplayNameA, nullptr},
    {"GetServiceDisplayNameW", 0, (void*)(uptr)&GetServiceDisplayNameW, nullptr},
    {"GetServiceKeyNameA", 0, (void*)(uptr)&GetServiceKeyNameA, nullptr},
    {"GetServiceKeyNameW", 0, (void*)(uptr)&GetServiceKeyNameW, nullptr},
    {"LockServiceDatabase", 0, (void*)(uptr)&LockServiceDatabase, nullptr},
    {"UnlockServiceDatabase", 0, (void*)(uptr)&UnlockServiceDatabase, nullptr},
    {"QueryServiceLockStatusA", 0, (void*)(uptr)&QueryServiceLockStatusA, nullptr},
    {"QueryServiceLockStatusW", 0, (void*)(uptr)&QueryServiceLockStatusW, nullptr},
    {"StartServiceCtrlDispatcherA", 0, (void*)(uptr)&StartServiceCtrlDispatcherA, nullptr},
    {"StartServiceCtrlDispatcherW", 0, (void*)(uptr)&StartServiceCtrlDispatcherW, nullptr},
    {"RegisterServiceCtrlHandlerA", 0, (void*)(uptr)&RegisterServiceCtrlHandlerA, nullptr},
    {"RegisterServiceCtrlHandlerW", 0, (void*)(uptr)&RegisterServiceCtrlHandlerW, nullptr},
    {"RegisterServiceCtrlHandlerExA", 0, (void*)(uptr)&RegisterServiceCtrlHandlerExA, nullptr},
    {"RegisterServiceCtrlHandlerExW", 0, (void*)(uptr)&RegisterServiceCtrlHandlerExW, nullptr},
    {"SetServiceStatus", 0, (void*)(uptr)&SetServiceStatus, nullptr},
};

void services_init(void) {
    Module* m = module_find("advapi32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_service_exports); i++)
        installed += module_add_export(m, g_service_exports[i].name,
                                       g_service_exports[i].fn) ? 1 : 0;
    LOG_DEBUG("advapi32: installed %u service exports", installed);
}
