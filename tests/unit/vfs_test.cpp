#include "vfs/vfs.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/unicode.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void log_printf(LogLevel, const char*, ...) {}
int mew4g_mutex_lock(mew4g_mutex_t*) { return 0; }
int mew4g_mutex_unlock(mew4g_mutex_t*) { return 0; }

namespace unicode {
bool utf8_iequals(const char* a, const char* b) {
    return strcasecmp(a, b) == 0;
}
} // namespace unicode

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "vfs_test failed at line %d\n", __LINE__); return 1; } } while (0)

static void touch_file(const char* path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

int main(void) {
    char tmpl[] = "/tmp/mew4g-vfs-test-XXXXXX";
    char* root = mkdtemp(tmpl);
    CHECK(root != nullptr);

    char prefix[512], game_dir[512], sub_dir[512], sample_file[512], outside_file[512], link_path[512];
    snprintf(prefix, sizeof(prefix), "%s/prefix", root);
    // Deliberately place game_dir INSIDE prefix/drive_c to test longest-mount
    // matching in vfs_guest_path().
    snprintf(game_dir, sizeof(game_dir), "%s/drive_c/Games/MyGame", prefix);
    mkdir(prefix, 0755);
    char drive_c[512], games_dir[512];
    snprintf(drive_c, sizeof(drive_c), "%s/drive_c", prefix);
    snprintf(games_dir, sizeof(games_dir), "%s/Games", drive_c);
    mkdir(drive_c, 0755);
    mkdir(games_dir, 0755);
    mkdir(game_dir, 0755);

    snprintf(sub_dir, sizeof(sub_dir), "%s/DataDir", game_dir);
    mkdir(sub_dir, 0755);
    snprintf(sample_file, sizeof(sample_file), "%s/Config.INI", sub_dir);
    touch_file(sample_file);

    snprintf(outside_file, sizeof(outside_file), "%s/outside.txt", root);
    touch_file(outside_file);
    snprintf(link_path, sizeof(link_path), "%s/escape_link", game_dir);
    CHECK(symlink(outside_file, link_path) == 0);

    CHECK(vfs_init(prefix, game_dir));

    // Case-insensitive lookup inside game_dir
    char resolved[1024];
    CHECK(vfs_resolve("C:\\gamedir\\datadir\\config.ini", resolved, sizeof(resolved), false));
    CHECK(strcmp(resolved, sample_file) == 0);

    // Relative path uses cwd (C:\gamedir)
    CHECK(vfs_resolve("DATADIR\\CONFIG.INI", resolved, sizeof(resolved), false));
    CHECK(strcmp(resolved, sample_file) == 0);

    // ".." clamping at drive root
    CHECK(vfs_resolve("C:\\gamedir\\..\\..\\..\\windows\\system32", resolved, sizeof(resolved), false));
    char expected_sys32[512];
    snprintf(expected_sys32, sizeof(expected_sys32), "%s/windows/system32", drive_c);
    CHECK(strcmp(resolved, expected_sys32) == 0);

    // Symlink escaping the mount must be rejected
    CHECK(!vfs_resolve("C:\\gamedir\\escape_link", resolved, sizeof(resolved), false));

    // vfs_guest_path() must pick the longest mount (C:\gamedir, not C:\Games\MyGame)
    char guest[1024];
    CHECK(vfs_guest_path(sample_file, guest, sizeof(guest)));
    CHECK(strcmp(guest, "C:\\gamedir\\DataDir\\Config.INI") == 0);

    // Cleanup
    unlink(link_path);
    unlink(outside_file);
    unlink(sample_file);
    rmdir(sub_dir);
    rmdir(game_dir);
    rmdir(games_dir);

    puts("vfs ok");
    return 0;
}
