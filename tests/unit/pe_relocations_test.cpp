#include "pe/image.h"
#include "core/log.h"
#include <stdio.h>
#include <string.h>

void log_printf(LogLevel, const char*, ...) {}

static u8 image[256];
static OptionalHeader32 opt;
static PeImage pe;

static void reset(u32 size) {
    memset(image, 0, sizeof(image));
    memset(&opt, 0, sizeof(opt));
    memset(&pe, 0, sizeof(pe));
    opt.NumberOfRvaAndSizes = 16;
    opt.DataDir[5] = {16, size};
    pe.opt = &opt;
    pe.image_size = sizeof(image);
    pe.image_base = 0x10000;
}

static void block(u32 page, u32 size, u16 entry) {
    memcpy(image + 16, &page, 4);
    memcpy(image + 20, &size, 4);
    memcpy(image + 24, &entry, 2);
}

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    reset(7);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    reset(10); block(0, 11, 0);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    reset(10); block(0, 9, 0);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    reset(10); block(0, 10, 0x1030);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    CHECK(pe_apply_relocations(image, &pe, 0x10000));
    reset(10); block(0, 10, 0x30ff);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    reset(10); block(0, 10, 0x3040);
    u32 original = 0x1234;
    memcpy(image + 64, &original, 4);
    CHECK(pe_apply_relocations(image, &pe, 0x20000));
    u32 relocated;
    memcpy(&relocated, image + 64, 4);
    CHECK(relocated == 0x11234);
    reset(18); block(0, 10, 0x0000);
    CHECK(!pe_apply_relocations(image, &pe, 0x20000));
    puts("PE relocations ok");
    return 0;
}
