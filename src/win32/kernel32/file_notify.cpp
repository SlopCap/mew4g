#include "win32/kernel32/file_notify.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/time.h"
#include "win32/thread.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// Directory snapshots are compared field by field. Entries store the relative
// UTF-8 path with '/' separators; the notification records convert them to the
// backslash form Windows guests expect.

constexpr u32 kMaxEntries = 4096;
constexpr u32 kMaxDepth = 16;
constexpr u32 kRelPathMax = 240;
constexpr u32 kHostPathMax = 1200;
constexpr u32 kMaxPending = 256;

constexpr u32 kActionAdded = 1;
constexpr u32 kActionRemoved = 2;
constexpr u32 kActionModified = 3;
constexpr u32 kActionRenamedOldName = 4;
constexpr u32 kActionRenamedNewName = 5;

constexpr u32 kWaitObject0 = 0;
constexpr u32 kWaitTimeout = 258;
constexpr u32 kInfinite = 0xffffffffu;

struct NotifyEntry {
    char path[kRelPathMax];
    u64 size;
    i64 mtime_ns;
    i64 atime_ns;
    i64 ctime_ns;
    u64 ino;
    u64 dev;
    u32 mode;
    bool is_dir;
};

struct Snapshot {
    NotifyEntry* entries;
    u32 count;
    u32 cap;
    bool truncated;
};

struct FileChangeState {
    Snapshot baseline;
};

struct ChangeWatch {
    u32 refs;
    char host_dir[kHostPathMax];
    bool subtree;
    u32 filter;
    bool signaled;
    Snapshot baseline;
    mew4g_mutex_t lock;
};

static i64 stat_time_ns(const struct timespec& ts) {
    return (i64)ts.tv_sec * 1000000000ll + (i64)ts.tv_nsec;
}

static void snap_free(Snapshot* s) {
    free(s->entries);
    s->entries = nullptr;
    s->count = 0;
    s->cap = 0;
    s->truncated = false;
}

static bool snap_add(Snapshot* s, const NotifyEntry& e) {
    if (s->count >= kMaxEntries) {
        s->truncated = true;
        return false;
    }
    if (s->count == s->cap) {
        u32 cap = s->cap ? s->cap * 2 : 64;
        if (cap > kMaxEntries)
            cap = kMaxEntries;
        NotifyEntry* grown = (NotifyEntry*)realloc(s->entries, cap * sizeof(NotifyEntry));
        if (!grown) {
            s->truncated = true;
            return false;
        }
        s->entries = grown;
        s->cap = cap;
    }
    s->entries[s->count++] = e;
    return true;
}

static int entry_cmp(const void* a, const void* b) {
    return strcmp(((const NotifyEntry*)a)->path, ((const NotifyEntry*)b)->path);
}

static void scan_dir(const char* root, const char* rel, u32 depth, bool subtree,
                     Snapshot* s) {
    char dir_path[kHostPathMax];
    if (*rel)
        snprintf(dir_path, sizeof(dir_path), "%s/%s", root, rel);
    else
        snprintf(dir_path, sizeof(dir_path), "%s", root);

    DIR* dir = opendir(dir_path);
    if (!dir)
        return;
    while (struct dirent* de = readdir(dir)) {
        if (s->truncated)
            break;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;

        char rel_path[kRelPathMax];
        int n = *rel ? snprintf(rel_path, sizeof(rel_path), "%s/%s", rel, de->d_name)
                     : snprintf(rel_path, sizeof(rel_path), "%s", de->d_name);
        if (n < 0 || (usize)n >= sizeof(rel_path))
            continue;

        char host_path[kHostPathMax];
        n = snprintf(host_path, sizeof(host_path), "%s/%s", dir_path, de->d_name);
        if (n < 0 || (usize)n >= sizeof(host_path))
            continue;

        struct stat st;
        if (lstat(host_path, &st) != 0)
            continue;

        NotifyEntry e;
        memset(&e, 0, sizeof(e));
        strncpy(e.path, rel_path, sizeof(e.path) - 1);
        e.size = (u64)st.st_size;
        e.mtime_ns = stat_time_ns(st.st_mtim);
        e.atime_ns = stat_time_ns(st.st_atim);
        e.ctime_ns = stat_time_ns(st.st_ctim);
        e.ino = (u64)st.st_ino;
        e.dev = (u64)st.st_dev;
        e.mode = (u32)st.st_mode;
        e.is_dir = S_ISDIR(st.st_mode);
        snap_add(s, e);

        // A watched directory's own atime changes whenever it is read, so it
        // must not count as a change; its mtime still moves when entries are
        // added or removed.
        if (e.is_dir && subtree && depth + 1 < kMaxDepth)
            scan_dir(root, rel_path, depth + 1, subtree, s);
    }
    closedir(dir);
}

static bool snap_scan(const char* root, bool subtree, Snapshot* s) {
    memset(s, 0, sizeof(*s));
    DIR* dir = opendir(root);
    if (!dir)
        return false;
    closedir(dir);
    scan_dir(root, "", 0, subtree, s);
    if (s->count > 1)
        qsort(s->entries, s->count, sizeof(NotifyEntry), entry_cmp);
    return true;
}

static bool name_filter_matches(u32 filter, bool is_dir) {
    return (filter & (is_dir ? kFileNotifyChangeDirName : kFileNotifyChangeFileName)) != 0;
}

static bool entry_changed(const NotifyEntry& a, const NotifyEntry& b, u32 filter) {
    if ((filter & kFileNotifyChangeSize) && a.size != b.size)
        return true;
    if ((filter & kFileNotifyChangeLastWrite) && a.mtime_ns != b.mtime_ns)
        return true;
    if (!b.is_dir && (filter & kFileNotifyChangeLastAccess) && a.atime_ns != b.atime_ns)
        return true;
    if ((filter & kFileNotifyChangeCreation) && a.ctime_ns != b.ctime_ns)
        return true;
    if ((filter & kFileNotifyChangeAttributes) && a.mode != b.mode)
        return true;
    return false;
}

static bool snap_diff_changed(const Snapshot* old_snap, const Snapshot* cur, u32 filter) {
    u32 i = 0, j = 0;
    while (i < old_snap->count && j < cur->count) {
        int c = strcmp(old_snap->entries[i].path, cur->entries[j].path);
        if (c == 0) {
            if (entry_changed(old_snap->entries[i], cur->entries[j], filter))
                return true;
            i++;
            j++;
        } else if (c < 0) {
            if (name_filter_matches(filter, old_snap->entries[i].is_dir))
                return true;
            i++;
        } else {
            if (name_filter_matches(filter, cur->entries[j].is_dir))
                return true;
            j++;
        }
    }
    for (; i < old_snap->count; i++) {
        if (name_filter_matches(filter, old_snap->entries[i].is_dir))
            return true;
    }
    for (; j < cur->count; j++) {
        if (name_filter_matches(filter, cur->entries[j].is_dir))
            return true;
    }
    return false;
}

struct Emitter {
    u8* buffer;
    u32 capacity;
    u32 used;
    u32 prev_offset;
    bool has_prev;
    bool overflow;
    u32 filter;
};

// FILE_NOTIFY_INFORMATION: NextEntryOffset, Action, FileNameLength (bytes),
// then the UTF-16 name. Records are padded to four bytes.
static void emit_record(Emitter* e, u32 action, const char* rel_path) {
    if (e->overflow)
        return;
    char win_path[kRelPathMax];
    u32 n = 0;
    for (; rel_path[n] && n + 1 < sizeof(win_path); n++)
        win_path[n] = rel_path[n] == '/' ? '\\' : rel_path[n];
    win_path[n] = 0;

    u16 wide[kRelPathMax];
    i32 len = utf8_to_utf16(win_path, -1, wide, (i32)(sizeof(wide) / sizeof(wide[0])));
    if (len < 0)
        len = 0;
    u32 name_bytes = (u32)len * 2;
    u32 record_size = (12 + name_bytes + 3) & ~3u;
    if (e->used + record_size > e->capacity) {
        e->overflow = true;
        return;
    }

    u8* rec = e->buffer + e->used;
    memset(rec, 0, record_size);
    u32 next_offset = 0; // linked when the next record lands
    memcpy(rec + 0, &next_offset, 4);
    memcpy(rec + 4, &action, 4);
    memcpy(rec + 8, &name_bytes, 4);
    memcpy(rec + 12, wide, name_bytes);

    if (e->has_prev) {
        u32 link = e->used - e->prev_offset;
        memcpy(e->buffer + e->prev_offset, &link, 4);
    }
    e->prev_offset = e->used;
    e->has_prev = true;
    e->used += record_size;
}

static void diff_emit(const Snapshot* old_snap, const Snapshot* cur, Emitter* em) {
    u32 removed[kMaxPending];
    u32 added[kMaxPending];
    u32 removed_count = 0, added_count = 0;

    u32 i = 0, j = 0;
    while (i < old_snap->count && j < cur->count) {
        int c = strcmp(old_snap->entries[i].path, cur->entries[j].path);
        if (c == 0) {
            if (entry_changed(old_snap->entries[i], cur->entries[j], em->filter))
                emit_record(em, kActionModified, cur->entries[j].path);
            i++;
            j++;
        } else if (c < 0) {
            if (removed_count < kMaxPending)
                removed[removed_count++] = i;
            else if (name_filter_matches(em->filter, old_snap->entries[i].is_dir))
                emit_record(em, kActionRemoved, old_snap->entries[i].path);
            i++;
        } else {
            if (added_count < kMaxPending)
                added[added_count++] = j;
            else if (name_filter_matches(em->filter, cur->entries[j].is_dir))
                emit_record(em, kActionAdded, cur->entries[j].path);
            j++;
        }
    }
    for (; i < old_snap->count; i++) {
        if (removed_count < kMaxPending)
            removed[removed_count++] = i;
        else if (name_filter_matches(em->filter, old_snap->entries[i].is_dir))
            emit_record(em, kActionRemoved, old_snap->entries[i].path);
    }
    for (; j < cur->count; j++) {
        if (added_count < kMaxPending)
            added[added_count++] = j;
        else if (name_filter_matches(em->filter, cur->entries[j].is_dir))
            emit_record(em, kActionAdded, cur->entries[j].path);
    }

    // A rename shows up as one removal and one addition of the same inode.
    bool removed_used[kMaxPending] = {};
    bool added_used[kMaxPending] = {};
    for (u32 a = 0; a < added_count && !em->overflow; a++) {
        const NotifyEntry& ne = cur->entries[added[a]];
        if (!ne.ino)
            continue;
        for (u32 r = 0; r < removed_count; r++) {
            if (removed_used[r])
                continue;
            const NotifyEntry& oe = old_snap->entries[removed[r]];
            if (oe.ino != ne.ino || oe.dev != ne.dev || oe.is_dir != ne.is_dir)
                continue;
            if (name_filter_matches(em->filter, ne.is_dir)) {
                emit_record(em, kActionRenamedOldName, oe.path);
                emit_record(em, kActionRenamedNewName, ne.path);
            }
            removed_used[r] = true;
            added_used[a] = true;
            break;
        }
    }
    for (u32 r = 0; r < removed_count && !em->overflow; r++) {
        if (!removed_used[r] && name_filter_matches(em->filter, old_snap->entries[removed[r]].is_dir))
            emit_record(em, kActionRemoved, old_snap->entries[removed[r]].path);
    }
    for (u32 a = 0; a < added_count && !em->overflow; a++) {
        if (!added_used[a] && name_filter_matches(em->filter, cur->entries[added[a]].is_dir))
            emit_record(em, kActionAdded, cur->entries[added[a]].path);
    }
}

u32 file_notify_read(FileChangeState** state, const char* host_dir, bool subtree,
                     u32 filter, void* buffer, u32 capacity, u32* bytes) {
    if (bytes)
        *bytes = 0;
    if (!state || !host_dir || !buffer || capacity < 12)
        return kFileNotifyFailed;
    if (!filter)
        filter = kFileNotifyChangeFileName | kFileNotifyChangeDirName |
                 kFileNotifyChangeAttributes | kFileNotifyChangeSize |
                 kFileNotifyChangeLastWrite | kFileNotifyChangeLastAccess |
                 kFileNotifyChangeCreation;

    Snapshot cur;
    if (!snap_scan(host_dir, subtree, &cur))
        return kFileNotifyFailed;

    FileChangeState* st = *state;
    if (!st) {
        st = (FileChangeState*)calloc(1, sizeof(FileChangeState));
        if (!st) {
            snap_free(&cur);
            return kFileNotifyFailed;
        }
        st->baseline = cur;
        *state = st;
        return kFileNotifyNoChange;
    }

    Emitter em;
    memset(&em, 0, sizeof(em));
    em.buffer = (u8*)buffer;
    em.capacity = capacity;
    em.filter = filter;
    diff_emit(&st->baseline, &cur, &em);

    snap_free(&st->baseline);
    st->baseline = cur;
    if (em.overflow || cur.truncated) {
        if (bytes) *bytes = 0;
        return kFileNotifyOverflow;
    }
    if (bytes)
        *bytes = em.used;
    return em.used ? kFileNotifyChanged : kFileNotifyNoChange;
}

void file_notify_state_free(FileChangeState* state) {
    if (!state)
        return;
    snap_free(&state->baseline);
    free(state);
}

ChangeWatch* file_notify_watch_open(const char* host_dir, bool subtree, u32 filter) {
    if (!host_dir || !filter)
        return nullptr;
    ChangeWatch* w = (ChangeWatch*)calloc(1, sizeof(ChangeWatch));
    if (!w)
        return nullptr;
    strncpy(w->host_dir, host_dir, sizeof(w->host_dir) - 1);
    w->refs = 1;
    w->subtree = subtree;
    w->filter = filter;
    mew4g_mutex_init(&w->lock, 0);
    if (!snap_scan(w->host_dir, subtree, &w->baseline)) {
        mew4g_mutex_destroy(&w->lock);
        free(w);
        return nullptr;
    }
    return w;
}

bool file_notify_watch_probe(ChangeWatch* w) {
    if (!w)
        return false;
    mew4g_mutex_lock(&w->lock);
    if (!w->signaled) {
        Snapshot cur;
        if (snap_scan(w->host_dir, w->subtree, &cur)) {
            if (snap_diff_changed(&w->baseline, &cur, w->filter)) {
                snap_free(&w->baseline);
                w->baseline = cur;
                w->signaled = true;
            } else {
                snap_free(&cur);
            }
        }
    }
    bool signaled = w->signaled;
    mew4g_mutex_unlock(&w->lock);
    return signaled;
}

u32 file_notify_watch_wait(ChangeWatch* w, u32 timeout_ms) {
    if (!w)
        return kWaitTimeout;
    u64 start = time_monotonic_ns() / 1000000ull;
    for (;;) {
        thread_check_terminate();
        if (file_notify_watch_probe(w))
            return kWaitObject0;
        u64 now = time_monotonic_ns() / 1000000ull;
        if (timeout_ms != kInfinite && now - start >= timeout_ms)
            return kWaitTimeout;
        u32 sleep_ms = 20;
        if (timeout_ms != kInfinite) {
            u64 left = (u64)timeout_ms - (now - start);
            if (left < sleep_ms)
                sleep_ms = (u32)left;
            if (!sleep_ms)
                sleep_ms = 1;
        }
        time_sleep_ms(sleep_ms);
    }
}

bool file_notify_watch_next(ChangeWatch* w) {
    if (!w)
        return false;
    mew4g_mutex_lock(&w->lock);
    w->signaled = false;
    mew4g_mutex_unlock(&w->lock);
    return true;
}

void file_notify_watch_retain(ChangeWatch* w) {
    if (w)
        __atomic_add_fetch(&w->refs, 1, __ATOMIC_RELAXED);
}

void file_notify_watch_free(ChangeWatch* w) {
    if (!w || __atomic_fetch_sub(&w->refs, 1, __ATOMIC_ACQ_REL) != 1)
        return;
    snap_free(&w->baseline);
    mew4g_mutex_destroy(&w->lock);
    free(w);
}
