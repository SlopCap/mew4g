#pragma once

// Private declarations shared by the kernel32 translation units.

#include "config.h"
#include "win32/kernel32.h"
#include "win32/advapi32.h"
#include "win32/advapi_security.h"
#include "win32/services.h"
#include "win32/guest_env.h"
#include "win32/sockets.h"
#include "win32/win32.h"
#include "core/arena.h"
#include "core/file_time.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/heap.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/sdl_thread.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/unicode.h"
#include "core/time.h"
#include "module/module.h"
#include "pe/loader.h"
#include "pe/resource.h"
#include "vfs/vfs.h"
#include "win32/thread.h"
#include "win32/toolhelp.h"
#include "win32/file_notify.h"

#include <fcntl.h>
#include <stdio.h>
#include <strings.h>
#include <unistd.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <errno.h>
#include <stdlib.h>
#include <ctype.h>
#include <wctype.h>
#include <time.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <malloc.h>
#include <ctype.h>
#include <wctype.h>
#include <pthread.h>
#include "core/sync.h"

// fallocate() mode used by FileAllocationInfo. Reserving space must not move the
// end of file, so the file keeps reporting its real data length.
#ifndef FALLOC_FL_KEEP_SIZE
#define FALLOC_FL_KEEP_SIZE 0x01
#endif

// Provided by thread.cpp; used to signal the completion event of a timer.
extern "C" BOOL MEW4GAPI SetEvent(u32 handle);
extern "C" BOOL MEW4GAPI ResetEvent(u32 handle);
extern "C" bool apc_push_to(u32 target, u32 routine, u32 error, u32 bytes, u32 overlapped,
                            u32 timer, bool socket, u32 flags);
extern "C" void MEW4GAPI ExitThread(u32 code) NORETURN;
extern void fibers_thread_detach(void);
// Provided by user32.cpp; FatalAppExit shows its message like Windows does.
extern "C" i32 MEW4GAPI MessageBoxA(u32 hwnd, const char* text,
                                     const char* caption, u32 type);


constexpr u32 FILE_TYPE_UNKNOWN = 0;
constexpr u32 FILE_TYPE_DISK = 1;
constexpr u32 FILE_TYPE_CHAR = 2;
constexpr u32 FILE_TYPE_PIPE = 3;

constexpr u32 GENERIC_READ = 0x80000000u;
constexpr u32 GENERIC_WRITE = 0x40000000u;
constexpr u32 GENERIC_EXECUTE = 0x20000000u;
constexpr u32 GENERIC_ALL = 0x10000000u;

constexpr u32 CREATE_NEW = 1;
constexpr u32 CREATE_ALWAYS = 2;
constexpr u32 OPEN_EXISTING = 3;
constexpr u32 OPEN_ALWAYS = 4;
constexpr u32 TRUNCATE_EXISTING = 5;

constexpr u32 FILE_BEGIN = 0;
constexpr u32 FILE_CURRENT = 1;
constexpr u32 FILE_END = 2;

constexpr u32 FILE_ATTRIBUTE_READONLY = 0x01;
constexpr u32 FILE_ATTRIBUTE_NORMAL = 0x80;
constexpr u32 INVALID_FILE_ATTRIBUTES = 0xffffffffu;
constexpr u32 INVALID_SET_FILE_POINTER = 0xffffffffu;

constexpr u32 ERROR_BAD_LENGTH = 24;
constexpr u32 ERROR_ALREADY_EXISTS = 183;
constexpr u32 ERROR_FILENAME_EXCED_RANGE = 206;

// FILE_INFO_BY_HANDLE_CLASS values SetFileInformationByHandle understands.
constexpr u32 FileBasicInfo = 0;
constexpr u32 FileRenameInfo = 3;
constexpr u32 FileDispositionInfo = 4;
constexpr u32 FileAllocationInfo = 5;
constexpr u32 FileEndOfFileInfo = 6;
constexpr u32 FileDispositionInfoEx = 21;

constexpr u32 FILE_RENAME_REPLACE_IF_EXISTS = 0x01;
constexpr u32 FILE_DISPOSITION_DELETE = 0x01;

// Guest structures (x86 layouts). The times are 100ns ticks since 1601, as in
// FILETIME; 0 means "leave this field unchanged" and -1 means "stop updating
// it", exactly as documented for FILE_BASIC_INFO.
struct FILE_BASIC_INFO_ {
    i64 creation_time;
    i64 last_access_time;
    i64 last_write_time;
    i64 change_time;
    u32 file_attributes;
    u32 pad;
};
static_assert(sizeof(FILE_BASIC_INFO_) == 40, "FILE_BASIC_INFO size");

struct FILE_DISPOSITION_INFO_ {
    u8 delete_file;
};

struct FILE_DISPOSITION_INFO_EX_ {
    u32 flags;
};

struct FILE_ALLOCATION_INFO_ {
    i64 allocation_size;
};

struct FILE_END_OF_FILE_INFO_ {
    i64 end_of_file;
};

// Variable length: file_name_length bytes of UTF-16 follow the header.
constexpr u32 kFileRenameInfoHeaderSize = 12;
struct FILE_RENAME_INFO_ {
    u8 replace_if_exists;
    u32 root_directory;
    u32 file_name_length;
    u16 file_name[1];
};

// One named-pipe instance: the server owns the listening end and the first
// client to open the name takes the pending peer end. Once taken, both ends are
// ordinary host sockets, so ReadFile/WriteFile need no pipe-specific path other
// than a single read instead of read-until-full.
struct PipeInstance {
    char name[256];
    int server_fd;
    int client_fd; // pending client end, -1 once a client has taken it
    bool connected;
    bool listening;
    u32 open_mode;
    u32 pipe_mode;
    u32 out_size;
    u32 in_size;
    u32 refs;    // open endpoints referencing this instance
    u32 waiters; // thread blocked in ConnectNamedPipe
    u32 server_handle;
    void* connect_ov; // pending overlapped ConnectNamedPipe
    u32 connect_handle;
};

struct MailslotObj {
    char name[256];
    int server_fd;
    sockaddr_un addr;
    socklen_t addr_len;
    u32 max_size;
    u32 read_timeout;
};

struct FileObject {
    int fd;
    bool console;
    bool eof;
    bool overlapped;
    bool delete_on_close; // FILE_FLAG_DELETE_ON_CLOSE
    bool is_pipe;
    bool is_mailslot;
    bool is_server;
    u8 completion_modes; // SetFileCompletionNotificationModes flags
    PipeInstance* pipe;
    MailslotObj* mailslot;
    char path[512];
    FileChangeState* change_state; // ReadDirectoryChangesW baseline
    FileObject* share_next;
    u32 share_access;
    u32 share_mode;
    u32 duplicate_refs;
    u32 extra_refs; // atomic: (handles + active FileRef borrows) - 1
    dev_t share_dev;
    ino_t share_ino;
    bool share_registered;
};

// File share/lock state (defined in common.cpp).
extern mew4g_mutex_t g_file_share_lock;
extern FileObject* g_file_shares;

// Keep one open-file-description lock per range, so closing an unrelated
// descriptor cannot drop the process's locks and overlapping shared ranges
// remain independent.
struct FileLockRange {
    FileObject* owner;
    dev_t dev;
    ino_t ino;
    u64 offset;
    u64 end; // exclusive
    bool exclusive;
    int lock_fd;
    FileLockRange* next;
};

constexpr u32 ERROR_NOT_LOCKED = 158;
extern mew4g_mutex_t g_file_lock_mutex;
extern FileLockRange* g_file_locks;

#ifndef F_OFD_SETLK
#define F_OFD_SETLK 37
#endif

struct Overlapped32 {
    u32 internal;       // NTSTATUS: 0 == STATUS_SUCCESS
    u32 internal_high;  // bytes transferred
    u32 offset;
    u32 offset_high;
    u32 event;
};

// Named file mappings share one object, like named events/mutexes.
struct MappingObj {
    int fd;
    u64 size;
    bool writable;
    bool executable;
    bool anonymous;
    u32 refs;
    char* name;             // owned copy for named mappings
    MappingObj* next_named;
};
extern mew4g_mutex_t g_mapping_names_lock;
extern MappingObj* g_named_mappings;
MappingObj* mapping_find_named(const char* name);

struct MappingView {
    bool used;
    u8* ptr;
    usize size;
    u64 offset;
    bool writable;
    MappingObj* mapping;
};


static constexpr u32 g_default_heap = kProcessHeapHandle;

struct COORD_ {
    i16 X, Y;
};

struct SMALL_RECT_ {
    i16 Left, Top, Right, Bottom;
};

struct CONSOLE_SCREEN_BUFFER_INFO_ {
    COORD_ dwSize;
    COORD_ dwCursorPosition;
    u16 wAttributes;
    SMALL_RECT_ srWindow;
    COORD_ dwMaximumWindowSize;
};

struct SYSTEM_POWER_STATUS_ {
    u8 ACLineStatus;
    u8 BatteryFlag;
    u8 BatteryLifePercent;
    u8 Reserved1;
    u32 BatteryLifeTime;
    u32 BatteryFullLifeTime;
};


struct Atom_ {
    bool used;
    u16 atom;
    u16 refs;
    u16 name[256];
};
struct MEMORYSTATUS_ {
    u32 dwLength;
    u32 dwMemoryLoad;
    u32 dwTotalPhys;
    u32 dwAvailPhys;
    u32 dwTotalPageFile;
    u32 dwAvailPageFile;
    u32 dwTotalVirtual;
    u32 dwAvailVirtual;
};

struct MEMORYSTATUSEX_ {
    u32 dwLength;
    u32 dwMemoryLoad;
    u64 ullTotalPhys;
    u64 ullAvailPhys;
    u64 ullTotalPageFile;
    u64 ullAvailPageFile;
    u64 ullTotalVirtual;
    u64 ullAvailVirtual;
    u64 ullAvailExtendedVirtual;
};

struct HostMemoryInfo {
    u64 total_phys;
    u64 avail_phys;
    u64 total_swap;
    u64 avail_swap;
};


struct OFSTRUCT_ {
    u8 cBytes;
    u8 fFixedDisk;
    u16 nErrCode;
    u16 reserved1;
    u16 reserved2;
    char szPathName[128];
};


struct ConsoleCursorInfo_ {
    u32 dwSize;
    BOOL bVisible;
};

struct OverlappedEntry_ {
    u32 lpCompletionKey;
    void* lpOverlapped;
    u32 Internal;
    u32 dwNumberOfBytesTransferred;
};

struct GlobalSizeNode {
    void* ptr;
    usize size;
    u32 flags;
    u32 locks;
    GlobalSizeNode* next;
};

// Private heap bookkeeping is protected across allocation and destruction.
// The backing small-block arenas remain shared with the process heap. `blocks`
// is the head of an intrusive list threaded through the block headers (see
// heap_alloc_owned), so allocation and release never walk it.
struct PrivateHeap {
    u32 handle;
    u32 blocks;
    bool executable;
    PrivateHeap* next;
};


struct PendingDirectoryIo {
    PendingDirectoryIo* next;
    u32 handle, thread, completion, filter, size, cancelled;
    Overlapped32* ov;
    void* buffer;
    bool subtree;
    char path[512];
    FileChangeState* state;
};

constexpr u32 kMaxPortAssociations = 256;
constexpr u32 kErrorAbandonedWait0 = 735;

struct CompletionPacket {
    u32 key;
    void* overlapped;
    u32 bytes;
    u32 status;
};

struct CompletionPort {
    u32 refs;        // handles plus every waiter currently blocked on the port
    u32 handle_refs; // open handles; when 0, the port closes and wakes waiters
    bool closed;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    CompletionPacket* packets;
    u32 head;
    u32 count;
    u32 cap;
};

struct PortAssociation {
    u32 handle;
    CompletionPort* port; // null marks a free slot
    u32 key;
};


typedef BOOL(MEW4GAPI* InitOnceFn)(void* once, void* param, void** context);
typedef void(MEW4GAPI* PoolTimerCallback)(void* instance, void* param, void* timer);
typedef void(MEW4GAPI* PoolWaitCallback)(void* instance, void* param, void* wait,
                                         u32 result);
typedef void(MEW4GAPI* PoolWorkCallback)(void* instance, void* param, void* work);

// common.cpp (C++ linkage)
int host_lock(int fd, u64 offset, u64 end, bool exclusive);
bool file_lock_conflict(dev_t dev, ino_t ino, u64 offset, u64 end, bool exclusive);
void file_locks_release(FileObject* f);
bool file_share_conflict(const struct stat* st, u32 access, u32 share);
bool file_delete_blocked(const struct stat* st);
FileObject* file_from_handle(u32 h);
extern "C" void file_obj_unref(FileObject* f);

struct FileRef {
    FileObject* ptr = nullptr;
    explicit FileRef(u32 h) {
        ptr = (FileObject*)handle_acquire(h, HANDLE_FILE, [](void* p) {
            __atomic_add_fetch(&((FileObject*)p)->extra_refs, 1, __ATOMIC_RELAXED);
        });
    }
    ~FileRef() {
        if (ptr)
            file_obj_unref(ptr);
    }
    FileRef(const FileRef&) = delete;
    FileRef& operator=(const FileRef&) = delete;
};
bool resolve_path(const char* guest, char* host, usize cap, bool for_write);
FILETIME ft_from_unix(i64 sec, i64 nsec);
u32 attributes_from_mode(u32 mode);
bool write_all(int fd, const void* buf, usize len, usize* written);
bool write_socket_all(int fd, const void* buf, usize len, usize* written);
bool read_all(int fd, void* buf, usize len, usize* got);

extern "C" {

// io_completion.cpp
extern MappingView g_views[128];
extern mew4g_mutex_t g_views_lock;
extern mew4g_mutex_t g_port_lock;
void port_close(CompletionPort* p);
void port_release_locked(CompletionPort* p);
bool pending_pipe_submit(u32 handle, int fd, Overlapped32* ov, void* buffer,
                         u32 size, bool writing, u32 completion);
bool pending_pipe_cancel(u32 handle, Overlapped32* ov, u32 thread, bool wait);
extern PendingDirectoryIo* g_pending_directory_io;
extern mew4g_mutex_t g_pending_directory_lock;
bool pending_directory_cancel(u32 handle, Overlapped32* ov, u32 thread, bool wait);
u32 pending_directory_read(PendingDirectoryIo* op, u32* bytes);
void pending_directory_remove(PendingDirectoryIo* op);
void* pending_directory_worker(void* arg);

// pipes.cpp
bool is_pipe_path(const char* s);
bool is_mailslot_path(const char* s);
u32 pipe_client_open(const char* name, bool overlapped = false);
u32 mailslot_client_open(const char* name);
void pipe_release_object(PipeInstance* p, bool server);
void mailslot_release_object(MailslotObj* m);

// mapping.cpp
void mapping_retain(void* ptr);
void mapping_unref(MappingObj* m);
void* map_view_of_file(u32 hMap, u32 access, u32 offset_high, u32 offset_low,
                       usize bytes, void* base);

struct MappingRef {
    MappingObj* ptr;
    explicit MappingRef(u32 handle)
        : ptr((MappingObj*)handle_acquire(handle, HANDLE_MAPPING, mapping_retain)) {}
    ~MappingRef() { if (ptr) mapping_unref(ptr); }
    MappingObj* release() { MappingObj* result = ptr; ptr = nullptr; return result; }
};


// file.cpp
u32 file_error_from_errno(int err);

// time.cpp
bool apc_push(u32 routine, u32 error, u32 bytes, u32 overlapped);

// memory.cpp
extern GlobalSizeNode* g_global_sizes;
extern mew4g_mutex_t g_global_sizes_lock;
void global_size_record(void* ptr, usize size, u32 flags);
bool global_size_find(void* ptr, usize* size);
void global_size_forget(void* ptr);
void global_size_replace(void* old_ptr, void* new_ptr, usize size);
bool global_lock_count(void* ptr, i32 delta, u32* remaining, u32* flags);
PrivateHeap* private_heap_find(u32 handle);
extern PrivateHeap* g_private_heaps;
extern mew4g_mutex_t g_private_heaps_lock;
void host_processor_info(u32* count, u32* mask);

// timer.cpp
void add_ms(struct timespec* ts, u32 ms);
void join_pool_guest(GuestThread* thread);
extern mew4g_mutex_t g_timer_queue_lock;

// locale.cpp
extern Atom_ g_atoms[128];
extern mew4g_mutex_t g_atoms_lock;
extern u16 g_next_atom;
bool atom_name_eq(const u16* a, const u16* b);
extern const char* k_months[12];
extern const char* k_days[7];

// thread.cpp
extern "C" BOOL MEW4GAPI ReleaseMutex(u32 handle);
extern "C" BOOL MEW4GAPI ReleaseSemaphore(u32 handle, i32 release, i32* previous);

} // extern "C"

// Exported kernel32 entry points (defined in the translation units above).
extern "C" {
BOOL MEW4GAPI AllocConsole(void);
BOOL MEW4GAPI Beep(u32 freq, u32 duration);
u32 MEW4GAPI ConvertDefaultLocale(u32 locale);
BOOL MEW4GAPI CreatePipe(u32* read_handle, u32* write_handle, const void* sa, u32 size);
BOOL MEW4GAPI CreateProcessA(const char* app, char* cmdline, void* pa, void* ta, BOOL inherit, u32 flags, void* env, const char* cwd, const void* si, void* pi);
BOOL MEW4GAPI CreateProcessW(const u16* app, u16* cmdline, void* pa, void* ta, BOOL inherit, u32 flags, void* env, const u16* cwd, const void* si, void* pi);
BOOL MEW4GAPI DeviceIoControl(u32 dev, u32 code, void* in, u32 in_size, void* out, u32 out_size, u32* returned, void* overlapped);
BOOL MEW4GAPI EnumResourceLanguagesW(u32 module, const u16* type, const u16* name, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumSystemLocalesA(u32 proc, u32 flags);
BOOL MEW4GAPI EnumSystemLocalesEx(u32 proc, u32 flags, u32 lparam, u32 reserved);
BOOL MEW4GAPI FreeConsole(void);
BOOL MEW4GAPI GetConsoleScreenBufferInfo(u32 h, CONSOLE_SCREEN_BUFFER_INFO_* info);
u32 MEW4GAPI GetConsoleWindow(void);
u32 MEW4GAPI GetDateFormatA(u32 locale, u32 flags, const SYSTEMTIME* st, const char* fmt, char* out, u32 cap);
u32 MEW4GAPI GetDateFormatW(u32 locale, u32 flags, const SYSTEMTIME* st, const u16* fmt, u16* out, u32 cap);
BOOL MEW4GAPI GetDiskFreeSpaceW(const u16* directory, u32* spc, u32* bps, u32* free_clusters, u32* total_clusters);
BOOL MEW4GAPI GetExitCodeProcess(u32 process, u32* code);
BOOL MEW4GAPI GetNumberOfConsoleInputEvents(u32 h, u32* count);
u32 MEW4GAPI GetShortPathNameW(const u16* name, u16* out, u32 cap);
BOOL MEW4GAPI GetSystemPowerStatus(SYSTEM_POWER_STATUS_* status);
u32 MEW4GAPI GetTempFileNameA(const char* path, const char* prefix, u32 unique, char* out);
u32 MEW4GAPI GetTempFileNameW(const u16* path, const u16* prefix, u32 unique, u16* out);
u32 MEW4GAPI GetThreadLocale(void);
u32 MEW4GAPI GetTimeFormatA(u32 locale, u32 flags, const SYSTEMTIME* st, const char* fmt, char* out, u32 cap);
u16 MEW4GAPI GlobalAddAtomW(const u16* name);
u16 MEW4GAPI GlobalDeleteAtom(u16 atom);
u16 MEW4GAPI GlobalFindAtomW(const u16* name);
u32 MEW4GAPI GlobalFlags(const void* mem);
void* MEW4GAPI GlobalHandle(const void* mem);
void* MEW4GAPI GlobalReAlloc(void* mem, SIZE_T bytes, u32 flags);
SIZE_T MEW4GAPI GlobalSize(void* mem);
u32 MEW4GAPI HeapCompact(u32 heap, u32 flags);
BOOL MEW4GAPI HeapValidate(u32 heap, u32 flags, const void* mem);
BOOL MEW4GAPI HeapWalk(u32 heap, void* entry);
BOOL MEW4GAPI IsBadCodePtr(u32 ptr);
BOOL MEW4GAPI IsBadReadPtr(const void* ptr, u32 size);
BOOL MEW4GAPI IsBadWritePtr(const void* ptr, u32 size);
BOOL MEW4GAPI IsDBCSLeadByte(u8 ch);
BOOL MEW4GAPI IsDBCSLeadByteEx(u32 codepage, u8 ch);
BOOL MEW4GAPI IsValidLocale(u32 locale, u32 flags);
void* MEW4GAPI LocalReAlloc(void* mem, SIZE_T bytes, u32 flags);
i32 MEW4GAPI MulDiv(i32 number, i32 numerator, i32 denominator);
u32 MEW4GAPI OpenEventW(u32 access, BOOL inherit, const u16* name);
BOOL MEW4GAPI PeekConsoleInputA(u32 h, void* records, u32 count, u32* read);
BOOL MEW4GAPI PeekNamedPipe(u32 h, void* buffer, u32 buf_size, u32* read, u32* avail, u32* left);
BOOL MEW4GAPI ReadConsoleA(u32 h, void* buf, u32 chars, u32* read, void* res);
BOOL MEW4GAPI ReadConsoleInputA(u32 h, void* records, u32 count, u32* read);
BOOL MEW4GAPI ReadConsoleInputW(u32 h, void* records, u32 count, u32* read);
BOOL MEW4GAPI ReadConsoleW(u32 h, u16* buf, u32 chars, u32* read, void* res);
BOOL MEW4GAPI SetConsoleScreenBufferSize(u32 h, u32 size);
BOOL MEW4GAPI SetConsoleTextAttribute(u32 h, u16 attr);
BOOL MEW4GAPI SetConsoleTitleW(const u16* title);
BOOL MEW4GAPI SetConsoleWindowInfo(u32 h, BOOL absolute, const SMALL_RECT_* rect);
BOOL MEW4GAPI SetLocalTime(const SYSTEMTIME* t);
BOOL MEW4GAPI SetNamedPipeHandleState(u32 h, const u32* mode, const u32* max, const u32* collect);
u32 MEW4GAPI CreateNamedPipeA(const char* name, u32 open_mode, u32 pipe_mode, u32 max_instances, u32 out_size, u32 in_size, u32 default_timeout, void* sa);
u32 MEW4GAPI CreateNamedPipeW(const u16* name, u32 open_mode, u32 pipe_mode, u32 max_instances, u32 out_size, u32 in_size, u32 default_timeout, void* sa);
BOOL MEW4GAPI ConnectNamedPipe(u32 h, void* lpOverlapped);
BOOL MEW4GAPI DisconnectNamedPipe(u32 h);
BOOL MEW4GAPI WaitNamedPipeA(const char* name, u32 timeout);
BOOL MEW4GAPI WaitNamedPipeW(const u16* name, u32 timeout);
BOOL MEW4GAPI TransactNamedPipe(u32 h, const void* in_buf, u32 in_size, void* out_buf, u32 out_size, u32* bytes_read, void* lpOverlapped);
BOOL MEW4GAPI CallNamedPipeA(const char* name, const void* in_buf, u32 in_size, void* out_buf, u32 out_size, u32* bytes_read, u32 timeout);
BOOL MEW4GAPI CallNamedPipeW(const u16* name, const void* in_buf, u32 in_size, void* out_buf, u32 out_size, u32* bytes_read, u32 timeout);
BOOL MEW4GAPI GetNamedPipeHandleStateA(u32 h, u32* state, u32* cur_instances, u32* max_collection, u32* collect_timeout, char* user_name, u32 user_name_size);
BOOL MEW4GAPI GetNamedPipeHandleStateW(u32 h, u32* state, u32* cur_instances, u32* max_collection, u32* collect_timeout, u16* user_name, u32 user_name_size);
u32 MEW4GAPI CreateMailslotA(const char* name, u32 max_size, u32 read_timeout, void* sa);
u32 MEW4GAPI CreateMailslotW(const u16* name, u32 max_size, u32 read_timeout, void* sa);
BOOL MEW4GAPI GetMailslotInfo(u32 h, u32* max_size, u32* next_size, u32* count, u32* read_timeout);
BOOL MEW4GAPI SetMailslotInfo(u32 h, u32 read_timeout);
BOOL MEW4GAPI SetThreadLocale(u32 locale);
BOOL MEW4GAPI WriteConsoleA(u32 h, const void* buf, u32 chars, u32* written, void* res);
BOOL MEW4GAPI WriteConsoleW(u32 h, const u16* buf, u32 chars, u32* written, void* res);
u32 MEW4GAPI GetStdHandle(u32 nStdHandle);
BOOL MEW4GAPI SetStdHandle(u32 nStdHandle, u32 handle);
u32 MEW4GAPI GetFileType(u32 hFile);
BOOL MEW4GAPI WriteFile(u32 hFile, const void* lpBuffer, u32 nBytes, u32* lpWritten, void* lpOverlapped);
BOOL MEW4GAPI GetOverlappedResult(u32 hFile, void* lpOverlapped, u32* transferred, BOOL wait);
BOOL MEW4GAPI GetDiskFreeSpaceExA(const char* directory, u64* free_to_caller, u64* total_bytes, u64* total_free);
BOOL MEW4GAPI GetDiskFreeSpaceA(const char* directory, u32* sectors_per_cluster, u32* bytes_per_sector, u32* free_clusters, u32* total_clusters);
BOOL MEW4GAPI InitOnceExecuteOnce(void* once, InitOnceFn fn, void* param, void** context);
BOOL MEW4GAPI InitOnceBeginInitialize(void* once, u32 flags, BOOL* pending, void** context);
BOOL MEW4GAPI InitOnceComplete(void* once, u32 flags, void* context);
BOOL MEW4GAPI DuplicateHandle(u32 source_process, u32 source_handle, u32 target_process, u32* target_handle, u32 access, BOOL inherit, u32 options);
BOOL MEW4GAPI GetDiskFreeSpaceExW(const u16* directory, u64* free_to_caller, u64* total_bytes, u64* total_free);
BOOL MEW4GAPI ReadFileEx(u32 hFile, void* lpBuffer, u32 nBytes, void* lpOverlapped, u32 completion_routine);
BOOL MEW4GAPI ReadFile(u32 hFile, void* lpBuffer, u32 nBytes, u32* lpRead, void* lpOverlapped);
u32 MEW4GAPI SetFilePointer(u32 hFile, i32 lDistanceToMove, i32* lpDistanceToMoveHigh, u32 dwMoveMethod);
BOOL MEW4GAPI SetFilePointerEx(u32 hFile, i64 dist, i64* newpos, u32 method);
BOOL MEW4GAPI SetFileInformationByHandle(u32 hFile, u32 cls, void* info, u32 size);
u32 MEW4GAPI GetFileSize(u32 hFile, u32* lpFileSizeHigh);
BOOL MEW4GAPI GetFileSizeEx(u32 hFile, i64* lpFileSize);
u32 MEW4GAPI CreateFileMappingA(u32 hFile, void* sa, u32 protect, u32 size_high, u32 size_low, const char* name);
u32 MEW4GAPI CreateFileMappingW(u32 hFile, void* sa, u32 protect, u32 size_high, u32 size_low, const u16* name);
void* MEW4GAPI MapViewOfFile(u32 hMap, u32 access, u32 offset_high, u32 offset_low, u32 bytes);
BOOL MEW4GAPI UnmapViewOfFile(const void* ptr);
BOOL MEW4GAPI FlushViewOfFile(const void* ptr, u32 bytes);
u32 MEW4GAPI OpenFileMappingA(u32 access, BOOL inherit, const char* name);
u32 MEW4GAPI OpenFileMappingW(u32 access, BOOL inherit, const u16* name);
BOOL MEW4GAPI GetFileTime(u32 hFile, FILETIME* creation, FILETIME* access, FILETIME* write);
BOOL MEW4GAPI SetFileTime(u32 hFile, const FILETIME* creation, const FILETIME* access, const FILETIME* write);
BOOL MEW4GAPI GetFileAttributesExA(const char* name, u32 level, void* info);
BOOL MEW4GAPI GetFileAttributesExW(const u16* name, u32 level, void* info);
u32 MEW4GAPI GetFinalPathNameByHandleW(u32 handle, u16* path, u32 cap, u32 flags);
u32 MEW4GAPI GetFinalPathNameByHandleA(u32 handle, char* path, u32 cap, u32 flags);
BOOL MEW4GAPI GetFileInformationByHandleEx(u32 hFile, u32 cls, void* info, u32 size);
BOOL MEW4GAPI GetFileInformationByHandleExW(u32 hFile, u32 cls, void* info, u32 size);
BOOL MEW4GAPI SetFileInformationByHandleW(u32 hFile, u32 cls, void* info, u32 size);
BOOL MEW4GAPI LockFileEx(u32 hFile, u32 flags, u32 reserved, u32 bytes_low, u32 bytes_high, void* overlapped);
BOOL MEW4GAPI UnlockFileEx(u32 hFile, u32 reserved, u32 bytes_low, u32 bytes_high, void* overlapped);
BOOL MEW4GAPI ReadDirectoryChangesW(u32 hDirectory, void* lpBuffer, u32 nBufferLength, BOOL bWatchSubtree, u32 dwNotifyFilter, u32* lpBytesReturned, void* lpOverlapped, void* lpCompletionRoutine);
u32 MEW4GAPI FindFirstChangeNotificationA(const char* lpPathName, BOOL bWatchSubtree, u32 dwNotifyFilter);
u32 MEW4GAPI FindFirstChangeNotificationW(const u16* lpPathName, BOOL bWatchSubtree, u32 dwNotifyFilter);
BOOL MEW4GAPI FindNextChangeNotification(u32 hChangeHandle);
BOOL MEW4GAPI FindCloseChangeNotification(u32 hChangeHandle);
BOOL MEW4GAPI CopyFileExA(const char* from, const char* to, u32 progress, void* data, BOOL* cancel, u32 flags);
BOOL MEW4GAPI CopyFileExW(const u16* from, const u16* to, u32 progress, void* data, BOOL* cancel, u32 flags);
BOOL MEW4GAPI MoveFileExA(const char* from, const char* to, u32 flags);
BOOL MEW4GAPI MoveFileExW(const u16* from, const u16* to, u32 flags);
BOOL MEW4GAPI ReplaceFileA(const char* replaced, const char* replacement, const char* backup, u32 flags, void* exclude, void* reserved);
BOOL MEW4GAPI ReplaceFileW(const u16* replaced, const u16* replacement, const u16* backup, u32 flags, void* exclude, void* reserved);
BOOL MEW4GAPI CreateHardLinkA(const char* name, const char* existing, void* sa);
BOOL MEW4GAPI CreateHardLinkW(const u16* name, const u16* existing, void* sa);
BOOL MEW4GAPI SearchPathA(const char* path, const char* name, const char* extension, u32 cap, char* out, char** file_part);
BOOL MEW4GAPI SearchPathW(const u16* path, const u16* name, const u16* extension, u32 cap, u16* out, u16** file_part);
BOOL MEW4GAPI CancelIo(u32 hFile);
BOOL MEW4GAPI CancelIoEx(u32 hFile, void* overlapped);
void* MEW4GAPI MapViewOfFileEx(u32 hMap, u32 access, u32 offset_high, u32 offset_low, u32 bytes, void* base);
BOOL MEW4GAPI SetFileCompletionNotificationModes(u32 hFile, u8 flags);
u32 MEW4GAPI GetCompressedFileSizeA(const char* name, u32* high);
u32 MEW4GAPI GetCompressedFileSizeW(const u16* name, u32* high);
BOOL MEW4GAPI SetFileAttributesA(const char* name, u32 attrs);
BOOL MEW4GAPI SetFileAttributesW(const u16* name, u32 attrs);
BOOL MEW4GAPI FlushFileBuffers(u32 hFile);
BOOL MEW4GAPI SetEndOfFile(u32 hFile);
BOOL MEW4GAPI GetFileInformationByHandle(u32 hFile, BY_HANDLE_FILE_INFORMATION* info);
BOOL MEW4GAPI LockFile(u32 hFile, u32 offset_low, u32 offset_high, u32 bytes_low, u32 bytes_high);
BOOL MEW4GAPI UnlockFile(u32 hFile, u32 offset_low, u32 offset_high, u32 bytes_low, u32 bytes_high);
u32 MEW4GAPI CreateFileA(const char* lpFileName, u32 dwDesiredAccess, u32 dwShareMode, void* lpSecurityAttributes, u32 dwCreationDisposition, u32 dwFlagsAndAttributes, u32 hTemplateFile);
u32 MEW4GAPI CreateFileW(const u16* lpFileName, u32 dwDesiredAccess, u32 dwShareMode, void* lpSecurityAttributes, u32 dwCreationDisposition, u32 dwFlagsAndAttributes, u32 hTemplateFile);
u32 MEW4GAPI CreateFile2(const u16* lpFileName, u32 dwDesiredAccess, u32 dwShareMode, u32 dwCreationDisposition, const void* pCreateExParams);
BOOL MEW4GAPI DeleteFileA(const char* name);
BOOL MEW4GAPI DeleteFileW(const u16* name);
BOOL MEW4GAPI CreateDirectoryA(const char* name, void* sa);
BOOL MEW4GAPI CreateDirectoryW(const u16* name, void* sa);
u32 MEW4GAPI GetFileAttributesA(const char* name);
u32 MEW4GAPI GetFileAttributesW(const u16* name);
BOOL MEW4GAPI CloseHandle(u32 hObject);
u32 MEW4GAPI GetLastError(void);
void MEW4GAPI SetLastError(u32 err);
void MEW4GAPI RestoreLastError(u32 err);
u32 MEW4GAPI SleepEx(u32 ms, BOOL alertable);
u32 MEW4GAPI WaitForSingleObjectEx(u32 handle, u32 ms, BOOL alertable);
u32 MEW4GAPI WaitForMultipleObjectsEx(u32 count, const u32* handles, BOOL wait_all, u32 ms, BOOL alertable);
i32 MEW4GAPI CompareStringA(u32 locale, u32 flags, const char* a, i32 alen, const char* b, i32 blen);
i32 MEW4GAPI CompareStringW(u32 locale, u32 flags, const u16* a, i32 alen, const u16* b, i32 blen);
i32 MEW4GAPI CompareStringOrdinal(const u16* a, i32 alen, const u16* b, i32 blen, BOOL ignore_case);
i32 MEW4GAPI LCMapStringEx(const u16* locale, u32 flags, const u16* src, i32 count, u16* dst, i32 dst_len, const void* version, const void* reserved, i32 sort_handle);
BOOL MEW4GAPI AreFileApisANSI(void);
u64 MEW4GAPI VerSetConditionMask(u64 mask, u32 type, u8 condition);
BOOL MEW4GAPI VerifyVersionInfoA(void* version_info, u32 type_mask, u64 condition_mask);
BOOL MEW4GAPI VerifyVersionInfoW(void* version_info, u32 type_mask, u64 condition_mask);
void MEW4GAPI InitializeSListHead(void* head);
void MEW4GAPI InitializeConditionVariable(void* cv);
void MEW4GAPI WakeConditionVariable(void* cv);
void MEW4GAPI WakeAllConditionVariable(void* cv);
u32 MEW4GAPI FormatMessageA(u32 flags, const void* source, u32 msg_id, u32 language, char* out, u32 out_size, void* args);
u32 MEW4GAPI FormatMessageW(u32 flags, const void* source, u32 msg_id, u32 language, u16* out, u32 out_size, void* args);
BOOL MEW4GAPI TerminateProcess(u32 process, u32 code);
void MEW4GAPI ExitProcess(u32 code);
void MEW4GAPI FatalAppExitA(u32 action, const char* message);
void MEW4GAPI FatalAppExitW(u32 action, const u16* message);
u32 MEW4GAPI GetCurrentProcessId(void);
u32 MEW4GAPI GetCurrentThreadId(void);
u32 MEW4GAPI GetCurrentProcess(void);
u32 MEW4GAPI OpenProcess(u32 access, BOOL inherit, u32 pid);
u32 MEW4GAPI GetCurrentThread(void);
void MEW4GAPI Sleep(u32 ms);
u32 MEW4GAPI GetTickCount(void);
u64 MEW4GAPI GetTickCount64(void);
BOOL MEW4GAPI QueryPerformanceCounter(i64* out);
BOOL MEW4GAPI QueryPerformanceFrequency(i64* out);
void MEW4GAPI GetSystemInfo(SYSTEM_INFO* si);
BOOL MEW4GAPI IsWow64Process(u32 process, BOOL* wow64);
void MEW4GAPI GlobalMemoryStatus(MEMORYSTATUS_* status);
BOOL MEW4GAPI GlobalMemoryStatusEx(MEMORYSTATUSEX_* status);
BOOL MEW4GAPI GetPhysicallyInstalledSystemMemory(u64* memory);
BOOL MEW4GAPI GetLogicalProcessorInformation(void* buffer, u32* returned);
BOOL MEW4GAPI HeapSetInformation(u32 heap, u32 info_class, const void* info, SIZE_T size);
void* MEW4GAPI VirtualAlloc(void* lpAddress, SIZE_T dwSize, u32 flAllocationType, u32 flProtect);
BOOL MEW4GAPI VirtualFree(void* lpAddress, SIZE_T dwSize, u32 dwFreeType);
BOOL MEW4GAPI VirtualProtect(void* lpAddress, SIZE_T dwSize, u32 flNewProtect, u32* lpflOldProtect);
BOOL MEW4GAPI VirtualProtectEx(u32 process, void* lpAddress, SIZE_T dwSize, u32 flNewProtect, u32* lpflOldProtect);
SIZE_T MEW4GAPI VirtualQuery(const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T length);
SIZE_T MEW4GAPI VirtualQueryEx(u32 process, const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T length);
BOOL MEW4GAPI CreateTimerQueueTimer(u32* new_timer, u32 queue, void* callback, void* param, u32 due_time, u32 period, u32 flags);
BOOL MEW4GAPI DeleteTimerQueueTimer(u32 queue, u32 timer, u32 event_handle);
BOOL MEW4GAPI RegisterWaitForSingleObject(u32* new_wait_object, u32 object, void* callback, void* context, u32 milliseconds, u32 flags);
BOOL MEW4GAPI UnregisterWait(u32 wait_handle);
BOOL MEW4GAPI UnregisterWaitEx(u32 wait_handle, u32 completion_event);
u32 MEW4GAPI HeapCreate(u32 flOptions, SIZE_T initial, SIZE_T maximum);
BOOL MEW4GAPI HeapDestroy(u32 heap);
u32 MEW4GAPI GetProcessHeap(void);
void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, SIZE_T size);
BOOL MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem);
void* MEW4GAPI HeapReAlloc(u32 heap, u32 flags, void* mem, SIZE_T size);
SIZE_T MEW4GAPI HeapSize(u32 heap, u32 flags, const void* mem);
u32 MEW4GAPI GetModuleHandleA(const char* name);
u32 MEW4GAPI GetModuleHandleW(const u16* name);
u32 MEW4GAPI LoadLibraryA(const char* name);
u32 MEW4GAPI LoadLibraryW(const u16* name);
u32 MEW4GAPI LoadLibraryExA(const char* name, u32 file, u32 flags);
u32 MEW4GAPI LoadLibraryExW(const u16* name, u32 file, u32 flags);
BOOL MEW4GAPI GetModuleHandleExA(u32 flags, const char* name, u32* out);
BOOL MEW4GAPI GetModuleHandleExW(u32 flags, const u16* name, u32* out);
FARPROC MEW4GAPI GetProcAddress(u32 hModule, const char* name);
BOOL MEW4GAPI FreeLibrary(u32 hModule);
NORETURN void MEW4GAPI FreeLibraryAndExitThread(u32 hModule, u32 exit_code);
u32 MEW4GAPI GetModuleFileNameA(u32 hModule, char* buf, u32 size);
u32 MEW4GAPI GetModuleFileNameW(u32 hModule, u16* buf, u32 size);
char* MEW4GAPI GetCommandLineA(void);
u16* MEW4GAPI GetCommandLineW(void);
void* MEW4GAPI LocalAlloc(u32 flags, SIZE_T bytes);
u32 MEW4GAPI LocalFree(void* mem);
void* MEW4GAPI GlobalAlloc(u32 flags, SIZE_T bytes);
u32 MEW4GAPI GlobalFree(void* mem);
void* MEW4GAPI GlobalLock(void* mem);
BOOL MEW4GAPI GlobalUnlock(void* mem);
u32 MEW4GAPI GetWindowsDirectoryA(char* buf, u32 size);
u32 MEW4GAPI GetWindowsDirectoryW(u16* buf, u32 size);
u32 MEW4GAPI GetSystemDirectoryW(u16* buf, u32 size);
u32 MEW4GAPI GetSystemWindowsDirectoryA(char* buf, u32 size);
u32 MEW4GAPI GetSystemWindowsDirectoryW(u16* buf, u32 size);
u32 MEW4GAPI GetSystemDirectoryA(char* buf, u32 size);
u32 MEW4GAPI GetTempPathA(u32 size, char* buf);
u32 MEW4GAPI GetEnvironmentVariableA(const char* name, char* buf, u32 size);
u32 MEW4GAPI GetCurrentDirectoryA(u32 size, char* buf);
u32 MEW4GAPI GetCurrentDirectoryW(u32 size, u16* buf);
BOOL MEW4GAPI SetCurrentDirectoryA(const char* path);
BOOL MEW4GAPI SetCurrentDirectoryW(const u16* path);
u32 MEW4GAPI GetFullPathNameA(const char* name, u32 size, char* buf, char** file_part);
u32 MEW4GAPI GetFullPathNameW(const u16* name, u32 size, u16* buf, u16** file_part);
i32 MEW4GAPI lstrlenA(const char* s);
i32 MEW4GAPI lstrlenW(const u16* s);
i32 MEW4GAPI lstrcmpA(const char* a, const char* b);
i32 MEW4GAPI lstrcmpiA(const char* a, const char* b);
i32 MEW4GAPI lstrcmpW(const u16* a, const u16* b);
i32 MEW4GAPI lstrcmpiW(const u16* a, const u16* b);
char* MEW4GAPI lstrcpyA(char* dst, const char* src);
char* MEW4GAPI lstrcpynA(char* dst, const char* src, i32 n);
u16* MEW4GAPI lstrcpynW(u16* dst, const u16* src, i32 n);
char* MEW4GAPI lstrcatA(char* dst, const char* src);
i32 MEW4GAPI MultiByteToWideChar(u32 cp, u32 flags, const char* src, i32 src_len, u16* dst, i32 dst_cap);
i32 MEW4GAPI WideCharToMultiByte(u32 cp, u32 flags, const u16* src, i32 src_len, char* dst, i32 dst_cap, const char* def_char, BOOL* used_def);
LONG MEW4GAPI InterlockedIncrement(LONG* value);
LONG MEW4GAPI InterlockedDecrement(LONG* value);
LONG MEW4GAPI InterlockedExchange(LONG* target, LONG value);
LONG MEW4GAPI InterlockedExchangeAdd(LONG* target, LONG value);
LONG MEW4GAPI InterlockedCompareExchange(LONG* target, LONG exchange, LONG comparand);
i64 MEW4GAPI InterlockedCompareExchange64(i64* target, i64 exchange, i64 comparand);
u32 MEW4GAPI SetHandleCount(u32 count);
BOOL MEW4GAPI DisableThreadLibraryCalls(u32 module);
BOOL MEW4GAPI GetConsoleMode(u32 console, u32* mode);
BOOL MEW4GAPI SetConsoleMode(u32 console, u32 mode);
BOOL MEW4GAPI IsBadStringPtrA(const char* ptr, u32 max);
BOOL MEW4GAPI IsBadStringPtrW(const u16* ptr, u32 max);
BOOL MEW4GAPI SetConsoleCtrlHandler(void* handler, BOOL add);
u32 MEW4GAPI GetUserDefaultLocaleName(u16* name, i32 len);
u32 MEW4GAPI LocaleNameToLCID(const u16* name, u32 flags);
u32 MEW4GAPI GetUserDefaultLCID(void);
u32 MEW4GAPI GetSystemDefaultLCID(void);
BOOL MEW4GAPI IsValidCodePage(u32 codepage);
u32 MEW4GAPI SetCriticalSectionSpinCount(u32 cs, u32 count);
u32 MEW4GAPI GetLongPathNameA(const char* short_path, char* long_path, u32 length);
u32 MEW4GAPI GetLongPathNameW(const u16* short_path, u16* long_path, u32 length);
BOOL MEW4GAPI FindActCtxSectionStringW(u32 flags, void* extension, u32 section_id, const u16* string_to_find, void* returned_data);
BOOL MEW4GAPI FindActCtxSectionStringA(u32 flags, void* extension, u32 section_id, const char* string_to_find, void* returned_data);
BOOL MEW4GAPI FindActCtxSectionGUID(u32 flags, void* extension, u32 section_id, const void* guid_to_find, void* returned_data);
BOOL MEW4GAPI GetStringTypeA(u32 locale, u32 info, const char* src, i32 count, u16* out);
BOOL MEW4GAPI GetStringTypeW(u32 info, const u16* src, i32 count, u16* out);
i32 MEW4GAPI LCMapStringA(u32 locale, u32 flags, const char* src, i32 count, char* dst, i32 dst_len);
i32 MEW4GAPI LCMapStringW(u32 locale, u32 flags, const u16* src, i32 count, u16* dst, i32 dst_len);
u32 MEW4GAPI CreateIoCompletionPort(u32 file_handle, u32 existing_port, u32 completion_key, u32 concurrent_threads);
BOOL MEW4GAPI GetQueuedCompletionStatus(u32 port_handle, u32* bytes, u32* completion_key, void** overlapped, u32 timeout_ms);
BOOL MEW4GAPI PostQueuedCompletionStatus(u32 port_handle, u32 bytes, u32 completion_key, void* overlapped);
BOOL MEW4GAPI GetQueuedCompletionStatusEx(u32 port, OverlappedEntry_* entries, u32 count, u32* removed, u32 timeout_ms, BOOL alertable);
u16* MEW4GAPI lstrcpyW(u16* dst, const u16* src);
u16* MEW4GAPI lstrcatW(u16* dst, const u16* src);
i32 MEW4GAPI lstrlen(const char* s);
char* MEW4GAPI lstrcpy(char* dst, const char* src);
char* MEW4GAPI lstrcpyn(char* dst, const char* src, i32 n);
char* MEW4GAPI lstrcat(char* dst, const char* src);
i32 MEW4GAPI lstrcmp(const char* a, const char* b);
i32 MEW4GAPI lstrcmpi(const char* a, const char* b);
SIZE_T MEW4GAPI RtlCompareMemory(const void* a, const void* b, SIZE_T len);
void MEW4GAPI RtlFillMemory(void* dst, SIZE_T len, u8 fill);
void MEW4GAPI RtlMoveMemory(void* dst, const void* src, SIZE_T len);
void MEW4GAPI RtlCopyMemory(void* dst, const void* src, SIZE_T len);
void MEW4GAPI RtlZeroMemory(void* dst, SIZE_T len);
void MEW4GAPI RtlRaiseException(void* record);
void* MEW4GAPI AddVectoredContinueHandler(u32 first, void* handler);
u32 MEW4GAPI RemoveVectoredContinueHandler(void* handle);
void MEW4GAPI DbgUiRemoteBreakin(void* param);
u32 MEW4GAPI Borland32(void);
u32 MEW4GAPI FT_Thunk(void);
u32 MEW4GAPI IsTNT(void);
u32 MEW4GAPI CreateConsoleScreenBuffer(u32 access, u32 share, const void* sa, u32 flags, void* reserved);
BOOL MEW4GAPI SetConsoleActiveScreenBuffer(u32 buffer);
BOOL MEW4GAPI ReadFileScatter(u32 file, const u64* segments, u32 bytes, u32* reserved, void* overlapped);
BOOL MEW4GAPI WriteFileEx(u32 file, const void* buf, u32 size, void* overlapped, void* completion);
u32 MEW4GAPI OpenFileById(u32 volume, void* file_id, u32 access, u32 share, void* sa, u32 flags);
i32 MEW4GAPI _lcreat(const char* path, i32 attr);
i32 MEW4GAPI _lopen(const char* path, i32 mode);
i32 MEW4GAPI _lclose(i32 file);
i32 MEW4GAPI _llseek(i32 file, i32 offset, i32 origin);
i32 MEW4GAPI _lread(i32 file, void* buf, u32 count);
i32 MEW4GAPI _lwrite(i32 file, const void* buf, u32 count);
BOOL MEW4GAPI CreateSymbolicLinkA(const char* link, const char* target, u32 flags);
BOOL MEW4GAPI SetVolumeLabelA(const char* root, const char* label);
BOOL MEW4GAPI SetVolumeLabelW(const u16* root, const u16* label);
u32 MEW4GAPI QueryDosDeviceA(const char* name, char* target, u32 size);
u32 MEW4GAPI QueryDosDeviceW(const u16* name, u16* target, u32 size);
void* MEW4GAPI VirtualAllocEx(u32 process, void* addr, SIZE_T size, u32 type, u32 protect);
BOOL MEW4GAPI VirtualFreeEx(u32 process, void* addr, SIZE_T size, u32 type);
u32 MEW4GAPI GetProcessHeaps(u32 count, u32* heaps);
BOOL MEW4GAPI EnumSystemCodePagesA(u32 proc, u32 flags);
BOOL MEW4GAPI EnumSystemCodePagesW(u32 proc, u32 flags);
i32 MEW4GAPI GetNumberFormatA(u32 locale, u32 flags, const char* value, const void* fmt, char* out, i32 cap);
i32 MEW4GAPI GetNumberFormatW(u32 locale, u32 flags, const u16* value, const void* fmt, u16* out, i32 cap);
i32 MEW4GAPI GetCurrencyFormatA(u32 locale, u32 flags, const char* value, const void* fmt, char* out, i32 cap);
i32 MEW4GAPI GetCurrencyFormatW(u32 locale, u32 flags, const u16* value, const void* fmt, u16* out, i32 cap);
BOOL MEW4GAPI EnumCalendarInfoA(u32 proc, u32 locale, u32 calendar, u32 type);
BOOL MEW4GAPI EnumCalendarInfoW(u32 proc, u32 locale, u32 calendar, u32 type);
BOOL MEW4GAPI EnumCalendarInfoExA(u32 proc, u32 locale, u32 calendar, u32 type);
BOOL MEW4GAPI EnumCalendarInfoExW(u32 proc, u32 locale, u32 calendar, u32 type);
i32 MEW4GAPI GetGeoInfoA(i32 location, u32 type, char* out, i32 cap, u16 lang);
i32 MEW4GAPI GetGeoInfoW(i32 location, u32 type, u16* out, i32 cap, u16 lang);
i32 MEW4GAPI GetUserGeoID(u32 geo_class);
BOOL MEW4GAPI SetUserGeoID(i32 location);
BOOL MEW4GAPI EnumSystemGeoID(u32 geo_class, i32 parent_id, u32 proc);
BOOL MEW4GAPI GetStringTypeExA(u32 locale, u32 info, const char* src, i32 count, u16* out);
BOOL MEW4GAPI GetStringTypeExW(u32 locale, u32 info, const u16* src, i32 count, u16* out);
i32 MEW4GAPI FoldStringA(u32 flags, const char* src, i32 count, char* dst, i32 cap);
i32 MEW4GAPI FoldStringW(u32 flags, const u16* src, i32 count, u16* dst, i32 cap);
BOOL MEW4GAPI QueueUserAPC(void* fn, u32 thread, u32 param);
BOOL MEW4GAPI DeleteTimerQueue(u32 queue);
BOOL MEW4GAPI DeleteTimerQueueEx(u32 queue, u32 completion_event);
BOOL MEW4GAPI ChangeTimerQueueTimer(u32 queue, u32 timer, u32 due_time, u32 period);
void MEW4GAPI WaitForThreadpoolWaitCallbacks(void* wait, BOOL cancel_pending);
BOOL MEW4GAPI WaitCommEvent(u32 file, u32* events, void* overlapped);
BOOL MEW4GAPI SetCommMask(u32 file, u32 mask);
BOOL MEW4GAPI PurgeComm(u32 file, u32 flags);
BOOL MEW4GAPI SetCommState(u32 file, const void* dcb);
BOOL MEW4GAPI GetCommState(u32 file, void* dcb);
BOOL MEW4GAPI SetCommConfig(u32 file, const void* config, u32 size);
BOOL MEW4GAPI GetCommConfig(u32 file, void* config, u32* size);
BOOL MEW4GAPI SetCommTimeouts(u32 file, const void* timeouts);
BOOL MEW4GAPI SetupComm(u32 file, u32 in_queue, u32 out_queue);
BOOL MEW4GAPI SetDefaultDllDirectories(u32 directory_flags);
void MEW4GAPI FatalExit(i32 code);
BOOL MEW4GAPI ReadProcessMemory(u32 process, const void* base, void* buffer, SIZE_T size, SIZE_T* read);
BOOL MEW4GAPI WriteProcessMemory(u32 process, void* base, const void* buffer, SIZE_T size, SIZE_T* written);
u32 MEW4GAPI WinExec(const char* cmdline, u32 show);
BOOL MEW4GAPI QueueUserWorkItem(void* fn, void* param, u32 flags);
BOOL MEW4GAPI GetThreadSelectorEntry(u32 thread, u32 selector, void* entry);
u32 MEW4GAPI BeginUpdateResourceA(const char* file, BOOL delete_existing);
u32 MEW4GAPI BeginUpdateResourceW(const u16* file, BOOL delete_existing);
BOOL MEW4GAPI EndUpdateResourceA(u32 update, BOOL discard);
BOOL MEW4GAPI EndUpdateResourceW(u32 update, BOOL discard);
BOOL MEW4GAPI EnumResourceTypesA(u32 module, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumResourceTypesW(u32 module, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumResourceTypesExA(u32 module, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI EnumResourceTypesExW(u32 module, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI EnumResourceNamesA(u32 module, u32 type, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumResourceNamesW(u32 module, const u16* type, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumResourceNamesExA(u32 module, const char* type, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI EnumResourceNamesExW(u32 module, const u16* type, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI EnumResourceLanguagesA(u32 module, const char* type, const char* name, u32 proc, i32 lparam);
BOOL MEW4GAPI EnumResourceLanguagesExA(u32 module, const char* type, const char* name, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI EnumResourceLanguagesExW(u32 module, const u16* type, const u16* name, u32 proc, i32 lparam, u32 flags, u32 lang_filter);
BOOL MEW4GAPI GetNumaAvailableMemoryNode(u8 node, u64* available_bytes);
BOOL MEW4GAPI GetNumaHighestNodeNumber(u32* highest);
BOOL MEW4GAPI GetNumaNodeProcessorMask(u8 node, u64* mask);
BOOL MEW4GAPI GetNumaProcessorNode(u8 processor, u8* node);
BOOL MEW4GAPI AllocateUserPhysicalPagesNuma(u32 process, u32* num_pages, u32* page_array, u32 node);
void* MEW4GAPI VirtualAllocExNuma(u32 process, void* addr, SIZE_T size, u32 type, u32 protect, u32 node);
BOOL MEW4GAPI GetNumaProximityNode(u32 proximity, u8* node);
u32 MEW4GAPI CreateFileMappingNumaA(u32 file, void* sa, u32 protect, u32 max_high, u32 max_low, const char* name, u32 preferred);
u32 MEW4GAPI CreateFileMappingNumaW(u32 file, void* sa, u32 protect, u32 max_high, u32 max_low, const u16* name, u32 preferred);
void* MEW4GAPI MapViewOfFileExNuma(u32 mapping, u32 access, u32 offset_high, u32 offset_low, SIZE_T size, void* base, u32 preferred);
void* MEW4GAPI EncodeSystemPointer(void* ptr);
void* MEW4GAPI DecodeSystemPointer(void* ptr);
BOOL MEW4GAPI PrivIsDllSynchronizationHeld(BOOL* held);
u32 MEW4GAPI LocalHandle(const void* mem);
SIZE_T MEW4GAPI LocalSize(u32 handle);
void* MEW4GAPI LocalLock(u32 handle);
BOOL MEW4GAPI LocalUnlock(u32 handle);
u32 MEW4GAPI LocalDiscard(u32 handle);
BOOL MEW4GAPI GetHandleInformation(u32 handle, u32* flags);
BOOL MEW4GAPI SetHandleInformation(u32 handle, u32 mask, u32 flags);
BOOL MEW4GAPI SetDllDirectoryA(const char* path);
BOOL MEW4GAPI SetDllDirectoryW(const u16* path);
u32 MEW4GAPI GetDllDirectoryA(u32 length, char* buffer);
u32 MEW4GAPI GetDllDirectoryW(u32 length, u16* buffer);
BOOL MEW4GAPI CreateDirectoryExA(const char* template_dir, const char* new_dir, void* sa);
BOOL MEW4GAPI CreateDirectoryExW(const u16* template_dir, const u16* new_dir, void* sa);
u32 MEW4GAPI GetShortPathNameA(const char* name, char* out, u32 capacity);
u32 MEW4GAPI GetSystemWow64DirectoryA(char* buffer, u32 size);
u32 MEW4GAPI GetSystemWow64DirectoryW(u16* buffer, u32 size);
u32 MEW4GAPI CreateActCtxA(const void* actctx);
u32 MEW4GAPI CreateActCtxW(const u16* actctx);
BOOL MEW4GAPI ActivateActCtx(u32 actctx, u32* cookie);
BOOL MEW4GAPI DeactivateActCtx(u32 flags, u32 cookie);
void MEW4GAPI ReleaseActCtx(u32 actctx);
void MEW4GAPI AddRefActCtx(u32 actctx);
BOOL MEW4GAPI GetCurrentActCtx(u32* actctx);
BOOL MEW4GAPI ZombifyActCtx(u32 actctx);
BOOL MEW4GAPI FindActCtxSectionGuid(u32 flags, void* extension, u32 section_id, const void* guid_to_find, void* returned_data);
BOOL MEW4GAPI QueryActCtxW(u32 flags, u32 actctx, void* ref, u32 info_class, void* buffer, SIZE_T buffer_size, SIZE_T* written_or_required);
BOOL MEW4GAPI QueryActCtxSettingsW(u32 flags, u32 actctx, const u16* name_space, const u16* setting, u16* buffer, SIZE_T buffer_size, SIZE_T* written_or_required);
BOOL MEW4GAPI GetBinaryTypeA(const char* path, u32* type);
BOOL MEW4GAPI GetBinaryTypeW(const u16* path, u32* type);
u32 MEW4GAPI GetUserDefaultUILanguage(void);
u32 MEW4GAPI GetSystemDefaultUILanguage(void);
u32 MEW4GAPI GetUserDefaultLangID(void);
u32 MEW4GAPI GetSystemDefaultLangID(void);
BOOL MEW4GAPI GetProductInfo(u32 major, u32 minor, u32 sp_major, u32 sp_minor, u32* product_type);
u32 MEW4GAPI GetMaximumProcessorCount(u16 group);
u16 MEW4GAPI GetMaximumProcessorGroupCount(void);
BOOL MEW4GAPI ProcessIdToSessionId(u32 pid, u32* session);
u32 MEW4GAPI GetProcessVersion(u32 pid);
void MEW4GAPI FlushProcessWriteBuffers(void);
BOOL MEW4GAPI GetSystemTimeAdjustment(u32* adjustment, u32* increment, BOOL* adjustment_disabled);
BOOL MEW4GAPI SetSystemTime(const SYSTEMTIME* time);
BOOL MEW4GAPI VirtualLock(void* address, SIZE_T size);
BOOL MEW4GAPI VirtualUnlock(void* address, SIZE_T size);
SIZE_T MEW4GAPI GetLargePageMinimum(void);
BOOL MEW4GAPI GetProcessWorkingSetSize(u32 process, u32* minimum, u32* maximum);
BOOL MEW4GAPI SetProcessWorkingSetSize(u32 process, u32 minimum, u32 maximum);
BOOL MEW4GAPI QueryFullProcessImageNameA(u32 process, u32 flags, char* buffer, u32* size);
BOOL MEW4GAPI QueryFullProcessImageNameW(u32 process, u32 flags, u16* buffer, u32* size);
BOOL MEW4GAPI GetComputerNameExA(u32 name_type, char* buffer, u32* size);
BOOL MEW4GAPI GetComputerNameExW(u32 name_type, u16* buffer, u32* size);
u16 MEW4GAPI GlobalAddAtomA(const char* name);
u16 MEW4GAPI GlobalFindAtomA(const char* name);
u32 MEW4GAPI GlobalGetAtomNameA(u16 atom, char* buffer, i32 capacity);
u32 MEW4GAPI GlobalGetAtomNameW(u16 atom, u16* buffer, i32 capacity);
u16 MEW4GAPI AddAtomA(const char* name);
u16 MEW4GAPI AddAtomW(const u16* name);
u16 MEW4GAPI FindAtomA(const char* name);
u16 MEW4GAPI FindAtomW(const u16* name);
u32 MEW4GAPI GetAtomNameA(u16 atom, char* buffer, i32 capacity);
u32 MEW4GAPI GetAtomNameW(u16 atom, u16* buffer, i32 capacity);
u16 MEW4GAPI DeleteAtom(u16 atom);
BOOL MEW4GAPI SetConsoleTitleA(const char* title);
BOOL MEW4GAPI GetConsoleCursorInfo(u32 console, ConsoleCursorInfo_* info);
BOOL MEW4GAPI FlushConsoleInputBuffer(u32 console);
BOOL MEW4GAPI PeekConsoleInputW(u32 console, void* records, u32 count, u32* read);
BOOL MEW4GAPI WriteConsoleOutputCharacterA(u32 console, const char* chars, u32 count, COORD_ position, u32* written);
BOOL MEW4GAPI WriteConsoleOutputCharacterW(u32 console, const u16* chars, u32 count, COORD_ position, u32* written);
BOOL MEW4GAPI GenerateConsoleCtrlEvent(u32 event, u32 group);
u32 MEW4GAPI SetThreadExecutionState(u32 flags);
BOOL MEW4GAPI SetThreadStackGuarantee(u32* size);
i32 MEW4GAPI SetThreadDescription(u32 thread, const u16* description);
i32 MEW4GAPI GetCurrentPackageId(u32* length, u8* buffer);
u32 MEW4GAPI CreateEventExA(void* sa, const char* name, u32 flags, u32 access);
u32 MEW4GAPI CreateEventExW(void* sa, const u16* name, u32 flags, u32 access);
u32 MEW4GAPI OpenEventA(u32 access, BOOL inherit, const char* name);
u32 MEW4GAPI CreateMutexExA(void* sa, const char* name, u32 flags, u32 access);
u32 MEW4GAPI CreateMutexExW(void* sa, const u16* name, u32 flags, u32 access);
u32 MEW4GAPI OpenMutexA(u32 access, BOOL inherit, const char* name);
u32 MEW4GAPI OpenMutexW(u32 access, BOOL inherit, const u16* name);
u32 MEW4GAPI CreateSemaphoreExA(void* sa, i32 initial, i32 maximum, const char* name, u32 flags, u32 access);
u32 MEW4GAPI CreateSemaphoreExW(void* sa, i32 initial, i32 maximum, const u16* name, u32 flags, u32 access);
u32 MEW4GAPI OpenSemaphoreA(u32 access, BOOL inherit, const char* name);
u32 MEW4GAPI OpenSemaphoreW(u32 access, BOOL inherit, const u16* name);
BOOL MEW4GAPI FreeLibraryW(u32 module);
u32 MEW4GAPI GetTimeFormatW(u32 locale, u32 flags, const SYSTEMTIME* st, const u16* fmt, u16* out, u32 cap);
BOOL MEW4GAPI EnumSystemLocalesW(u32 proc, u32 flags);
i32 MEW4GAPI GetLocaleInfoEx(const u16* name, u32 type, u16* data, i32 cap);
i32 MEW4GAPI CompareStringEx(const u16* locale, u32 flags, const u16* a, i32 alen, const u16* b, i32 blen, const void* version, const void* reserved, i32 lparam);
BOOL MEW4GAPI HeapLock(u32 heap);
BOOL MEW4GAPI HeapUnlock(u32 heap);
BOOL MEW4GAPI HeapQueryInformation(u32 heap, u32 info_class, void* info, SIZE_T size, SIZE_T* returned);
BOOL MEW4GAPI CreateSymbolicLinkW(const u16* link, const u16* target, u32 flags);
void* MEW4GAPI CreateThreadpoolTimer(PoolTimerCallback callback, void* param, void* env);
void MEW4GAPI SetThreadpoolTimer(void* timer, const FILETIME* due, u32 period, u32 window_length);
void MEW4GAPI WaitForThreadpoolTimerCallbacks(void* timer, BOOL cancel_pending);
void MEW4GAPI CloseThreadpoolTimer(void* timer);
void* MEW4GAPI CreateThreadpoolWait(PoolWaitCallback callback, void* param, void* env);
void MEW4GAPI SetThreadpoolWait(void* wait, u32 object, const FILETIME* timeout);
void MEW4GAPI CloseThreadpoolWait(void* wait);
void* MEW4GAPI CreateThreadpoolWork(PoolWorkCallback callback, void* param, void* env);
void MEW4GAPI SubmitThreadpoolWork(void* work);
void MEW4GAPI CloseThreadpoolWork(void* work);
void MEW4GAPI FreeLibraryWhenCallbackReturns(void* instance, u32 module);
u32 MEW4GAPI CreateTimerQueue(void);
u32 MEW4GAPI SignalObjectAndWait(u32 signal, u32 wait_on, u32 ms, BOOL alertable);
BOOL MEW4GAPI AttachConsole(u32 process_id);
i32 MEW4GAPI OpenFile(const char* name, OFSTRUCT_* of, u32 style);
u32 MEW4GAPI GetDateFormatEx(const u16* locale, u32 flags, const SYSTEMTIME* st, const u16* fmt, u16* out, i32 cap, const u16* calendar);
u32 MEW4GAPI GetTimeFormatEx(const u16* locale, u32 flags, const SYSTEMTIME* st, const u16* fmt, u16* out, i32 cap);
i32 MEW4GAPI LCIDToLocaleName(u32 lcid, u16* name, i32 cap, u32 flags);
BOOL MEW4GAPI IsValidLocaleName(const u16* name);
u32 MEW4GAPI TlsAlloc(void);
BOOL MEW4GAPI TlsFree(u32 index);
void* MEW4GAPI TlsGetValue(u32 index);
BOOL MEW4GAPI TlsSetValue(u32 index, void* value);
extern "C" void MEW4GAPI RtlCaptureContext(void* context);
extern "C" u16 MEW4GAPI RtlCaptureStackBackTrace(u32 frames_to_skip, u32 frames_to_capture,
                                                  void** back_trace, u32* back_trace_hash);
} // extern "C"
