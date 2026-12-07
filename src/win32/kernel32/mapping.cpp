#include "win32/kernel32/internal.h"

MappingView g_views[128];

extern "C" {

void mapping_retain(void* ptr) {
    MappingObj* m = (MappingObj*)ptr;
    __atomic_add_fetch(&m->refs, 1, __ATOMIC_RELAXED);
}

void mapping_unref(MappingObj* m) {
    if (!m)
        return;
    bool named = m->name != nullptr;
    if (named)
        mew4g_mutex_lock(&g_mapping_names_lock);
    u32 left = __atomic_sub_fetch(&m->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0 && named) {
        // Unlink while holding the lock so a concurrent OpenFileMapping cannot
        // resurrect an object that is about to be freed.
        MappingObj** link = &g_named_mappings;
        while (*link && *link != m)
            link = &(*link)->next_named;
        if (*link)
            *link = m->next_named;
    }
    if (named)
        mew4g_mutex_unlock(&g_mapping_names_lock);
    if (left == 0) {
        free(m->name);
        if (m->fd >= 0)
            close(m->fd);
        free(m);
    }
}

static MappingView* find_view_locked(const void* ptr) {
    for (u32 i = 0; i < ARRAY_SIZE(g_views); i++) {
        if (g_views[i].used && g_views[i].ptr == (const u8*)ptr)
            return &g_views[i];
    }
    return nullptr;
}

mew4g_mutex_t g_views_lock = MEW4G_MUTEX_INITIALIZER;

static bool view_writeback(MappingView* v) {
    return v && (!v->writable || msync(v->ptr, v->size, MS_SYNC) == 0);
}

u32 MEW4GAPI CreateFileMappingA(u32 hFile, void* sa, u32 protect, u32 size_high,
                              u32 size_low, const char* name) {
    (void)sa;
    switch (protect & 0xffu) {
    case PAGE_READONLY:
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (name && *name) {
        mew4g_mutex_lock(&g_mapping_names_lock);
        MappingObj* existing = mapping_find_named(name);
        if (existing) {
            u32 dup = handle_alloc(HANDLE_MAPPING, existing);
            if (dup)
                __atomic_add_fetch(&existing->refs, 1, __ATOMIC_RELAXED);
            mew4g_mutex_unlock(&g_mapping_names_lock);
            if (!dup) {
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return 0;
            }
            // Windows reports an existing named object this way; single-instance
            // detection relies on it.
            teb_set_last_error(ERROR_ALREADY_EXISTS);
            return dup;
        }
        mew4g_mutex_unlock(&g_mapping_names_lock);
    }
    MappingObj* m = (MappingObj*)calloc(1, sizeof(MappingObj));
    if (!m) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    m->fd = -1;
    m->refs = 1;
    u32 page_protect = protect & 0xff;
    // Only a READWRITE section permits a FILE_MAP_WRITE view. A WRITECOPY
    // section allows copy-on-write views only and must not write through to
    // the file.
    m->writable = page_protect == PAGE_READWRITE ||
                  page_protect == PAGE_EXECUTE_READWRITE;
    // A WRITECOPY section may still extend the backing file to its declared
    // size; it just cannot hand out a FILE_MAP_WRITE view.
    const bool can_extend_section = m->writable || page_protect == PAGE_WRITECOPY ||
                                    page_protect == PAGE_EXECUTE_WRITECOPY;
    m->executable = page_protect == PAGE_EXECUTE_READ ||
                    page_protect == PAGE_EXECUTE_READWRITE ||
                    page_protect == PAGE_EXECUTE_WRITECOPY;
    u64 requested = ((u64)size_high << 32) | size_low;
    if ((i32)hFile == -1) {
        m->anonymous = true;
        if (!requested || requested > 0x7fffffffull) {
            free(m);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        m->size = requested;
        m->fd = (int)syscall(SYS_memfd_create, "mew4g-mapping", 0);
        if (m->fd < 0 || ftruncate(m->fd, (off_t)m->size) != 0) {
            if (m->fd >= 0) close(m->fd);
            free(m);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
    } else {
        FileRef fref(hFile);
        FileObject* f = fref.ptr;
        if (!f) {
            free(m);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return 0;
        }
        struct stat st;
        if (fstat(f->fd, &st) != 0) {
            free(m);
            teb_set_last_error(file_error_from_errno(errno));
            return 0;
        }
        m->size = requested ? requested : (u64)st.st_size;
        if (m->size == 0 || m->size > 0x7fffffffull ||
            (m->size > (u64)st.st_size &&
             (!can_extend_section || ftruncate(f->fd, (off_t)m->size) != 0))) {
            free(m);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        m->fd = dup(f->fd);
        if (m->fd < 0) {
            free(m);
            teb_set_last_error(file_error_from_errno(errno));
            return 0;
        }
    }
    char* name_copy = (name && *name) ? strdup(name) : nullptr;
    u32 h = handle_alloc(HANDLE_MAPPING, m);
    if (!h) {
        free(name_copy);
        mapping_unref(m);
        return 0;
    }
    if (name_copy) {
        mew4g_mutex_lock(&g_mapping_names_lock);
        // The lookup before the object was built cannot be authoritative: the
        // lock was dropped while memfd_create/dup/handle_alloc ran, so another
        // thread may have published the same name in the meantime. Windows
        // guarantees that only one creation wins and the other returns the
        // existing object with ERROR_ALREADY_EXISTS.
        MappingObj* existing = mapping_find_named(name_copy);
        if (existing) {
            u32 dup = handle_alloc(HANDLE_MAPPING, existing);
            if (dup)
                __atomic_add_fetch(&existing->refs, 1, __ATOMIC_RELAXED);
            mew4g_mutex_unlock(&g_mapping_names_lock);
            free(name_copy);
            // Drops the mapping object this call built but did not publish.
            void* discarded = nullptr;
            HandleType discarded_type = HANDLE_NONE;
            handle_close(h, &discarded, &discarded_type);
            if (discarded && discarded_type == HANDLE_MAPPING)
                mapping_unref((MappingObj*)discarded);
            if (!dup) {
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return 0;
            }
            teb_set_last_error(ERROR_ALREADY_EXISTS);
            return dup;
        }
        m->name = name_copy;
        m->next_named = g_named_mappings;
        g_named_mappings = m;
        mew4g_mutex_unlock(&g_mapping_names_lock);
    }
    LOG_DEBUG("mapping: CreateFileMapping handle=%08x size=%llu%s%s%s", h,
              (unsigned long long)m->size, m->anonymous ? " anon" : "",
              m->name ? " name=" : "", m->name ? m->name : "");
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateFileMappingW(u32 hFile, void* sa, u32 protect, u32 size_high,
                              u32 size_low, const u16* name) {
    char n[1024];
    const char* narrow = nullptr;
    if (name) {
        if (utf16_to_utf8(name, -1, n, sizeof(n)) >= (i32)sizeof(n)) {
            teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
            return 0;
        }
        narrow = n;
    }
    return CreateFileMappingA(hFile, sa, protect, size_high, size_low, narrow);
}

void* map_view_of_file(u32 hMap, u32 access, u32 offset_high, u32 offset_low,
                              u32 bytes, void* base) {
    MappingRef ref(hMap);
    MappingObj* m = ref.ptr;
    if (!m) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    u64 offset = ((u64)offset_high << 32) | offset_low;
    if ((offset & 0xffffu) || offset >= m->size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    u64 avail = m->size - offset;
    usize size = bytes ? bytes : (usize)avail;
    if (size > avail || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    const bool writable = (access & 2u) != 0;   // FILE_MAP_WRITE
    // FILE_MAP_ALL_ACCESS includes the FILE_MAP_COPY bit, so copy semantics
    // only apply when write access was not requested.
    const bool copy = !writable && (access & 1u) != 0; // FILE_MAP_COPY
    const bool req_exec = (access & 0x20u) != 0;       // FILE_MAP_EXECUTE
    if ((writable && !m->writable) || (req_exec && !m->executable)) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return nullptr;
    }
    const bool executable = req_exec || m->executable;
    int prot = PROT_READ | ((copy || writable) ? PROT_WRITE : 0) |
               (executable ? PROT_EXEC : 0);
    if (base && ((uptr)base & 0xffffu)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    u8* ptr = (u8*)arena_alloc(&g_arena, size, 0x10000,
                               (u32)(uptr)base, PROT_NONE, base != nullptr);
    if (!ptr) {
        teb_set_last_error(base ? 487 : ERROR_NOT_ENOUGH_MEMORY); // ERROR_INVALID_ADDRESS
        return nullptr;
    }
    void* mapped = mmap(ptr, size, prot, (copy ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED,
                        m->fd, (off_t)offset);
    if (mapped == MAP_FAILED) {
        arena_free(&g_arena, ptr, size);
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return nullptr;
    }
    arena_protect(&g_arena, ptr, size, prot);
    arena_set_allocation_protection(&g_arena, ptr, prot);
    arena_set_committed(&g_arena, ptr, size, true);
    mew4g_mutex_lock(&g_views_lock);
    MappingView* v = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_views); i++) {
        if (!g_views[i].used) {
            v = &g_views[i];
            break;
        }
    }
    if (!v) {
        mew4g_mutex_unlock(&g_views_lock);
        arena_free(&g_arena, ptr, size);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    *v = {true, ptr, size, offset, writable, ref.release()};
    mew4g_mutex_unlock(&g_views_lock);
    return ptr;
}

void* MEW4GAPI MapViewOfFile(u32 hMap, u32 access, u32 offset_high, u32 offset_low,
                           u32 bytes) {
    return map_view_of_file(hMap, access, offset_high, offset_low, bytes, nullptr);
}

BOOL MEW4GAPI UnmapViewOfFile(const void* ptr) {
    mew4g_mutex_lock(&g_views_lock);
    MappingView* v = find_view_locked(ptr);
    if (!v) {
        mew4g_mutex_unlock(&g_views_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    MappingView copy = *v;
    memset(v, 0, sizeof(*v));
    mew4g_mutex_unlock(&g_views_lock);
    bool ok = view_writeback(&copy);
    arena_free(&g_arena, copy.ptr, copy.size);
    mapping_unref(copy.mapping);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI FlushViewOfFile(const void* ptr, u32 bytes) {
    uptr addr = (uptr)ptr;
    mew4g_mutex_lock(&g_views_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_views); ++i) {
        MappingView* v = &g_views[i];
        uptr base = (uptr)v->ptr;
        if (!v->used || addr < base || addr - base >= v->size)
            continue;
        usize remaining = v->size - (addr - base);
        if (bytes && bytes > remaining) {
            mew4g_mutex_unlock(&g_views_lock);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        if (!v->writable) {
            mew4g_mutex_unlock(&g_views_lock);
            return TRUE_;
        }
        usize length = bytes ? bytes : remaining;
        uptr aligned = addr & ~(uptr)(kPageSize - 1);
        bool ok = msync((void*)aligned, length + (addr - aligned), MS_SYNC) == 0;
        mew4g_mutex_unlock(&g_views_lock);
        if (ok)
            return TRUE_;
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    mew4g_mutex_unlock(&g_views_lock);
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

u32 MEW4GAPI OpenFileMappingA(u32 access, BOOL inherit, const char* name) {
    (void)inherit;
    if (!name || !*name || (access & ~0x000f002fu)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_mapping_names_lock);
    MappingObj* m = mapping_find_named(name);
    if (m && (((access & 2u) && !m->writable) || ((access & 0x20u) && !m->executable))) {
        mew4g_mutex_unlock(&g_mapping_names_lock);
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return 0;
    }
    u32 h = m ? handle_alloc(HANDLE_MAPPING, m) : 0;
    if (h)
        __atomic_add_fetch(&m->refs, 1, __ATOMIC_RELAXED);
    mew4g_mutex_unlock(&g_mapping_names_lock);
    if (!h) {
        teb_set_last_error(m ? ERROR_NOT_ENOUGH_MEMORY : ERROR_FILE_NOT_FOUND);
        return 0;
    }
    return h;
}

u32 MEW4GAPI OpenFileMappingW(u32 access, BOOL inherit, const u16* name) {
    char n[1024];
    if (!name || utf16_to_utf8(name, -1, n, sizeof(n)) >= (i32)sizeof(n)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return OpenFileMappingA(access, inherit, n);
}


} // extern "C"
