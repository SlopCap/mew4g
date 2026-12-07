#pragma once

#include "core/common.h"

// Change notification support (ReadDirectoryChangesW and the
// FindFirstChangeNotification family).
//
// The host filesystem is polled instead of using inotify: the guest normally
// watches a handful of save/config directories, and a stat-based snapshot keeps
// the implementation portable and independent of watch-descriptor limits.

constexpr u32 kFileNotifyChangeFileName = 0x00000001;
constexpr u32 kFileNotifyChangeDirName = 0x00000002;
constexpr u32 kFileNotifyChangeAttributes = 0x00000004;
constexpr u32 kFileNotifyChangeSize = 0x00000008;
constexpr u32 kFileNotifyChangeLastWrite = 0x00000010;
constexpr u32 kFileNotifyChangeLastAccess = 0x00000020;
constexpr u32 kFileNotifyChangeCreation = 0x00000040;
constexpr u32 kFileNotifyChangeSecurity = 0x00000100; // no host equivalent

// Result of file_notify_read().
constexpr u32 kFileNotifyNoChange = 0;
constexpr u32 kFileNotifyChanged = 1;
constexpr u32 kFileNotifyOverflow = 2; // not even one record fit the buffer
constexpr u32 kFileNotifyFailed = 3;

// Per-directory-handle baseline for ReadDirectoryChangesW.
struct FileChangeState;

// Handle object behind FindFirstChangeNotification.
struct ChangeWatch;

ChangeWatch* file_notify_watch_open(const char* host_dir, bool subtree, u32 filter);
bool file_notify_watch_probe(ChangeWatch* watch);
u32 file_notify_watch_wait(ChangeWatch* watch, u32 timeout_ms);
bool file_notify_watch_next(ChangeWatch* watch);
void file_notify_watch_retain(ChangeWatch* watch);
void file_notify_watch_free(ChangeWatch* watch);

// Compares the directory against the state's baseline and writes
// FILE_NOTIFY_INFORMATION records into `buffer` when something changed. The
// first call only records the baseline (ReadDirectoryChangesW reports changes
// from that point on).
u32 file_notify_read(FileChangeState** state, const char* host_dir, bool subtree,
                     u32 filter, void* buffer, u32 capacity, u32* bytes);
void file_notify_state_free(FileChangeState* state);
