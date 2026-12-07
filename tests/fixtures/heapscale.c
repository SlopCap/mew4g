// A private heap that walks its live block list on every allocation, realloc or
// release gets slower as the guest keeps more blocks alive, which turns a level
// load (and the movie playing next to it) into a slideshow. This fixture keeps a
// large live set and bounds each of the three costs separately: a scanned side
// list needs seconds where the intrusive list needs milliseconds.
#include <windows.h>

#define BLOCKS 200000
#define GROW_STRIDE 2
#define GROWN 1024
#define LIMIT_MS 2000

static void* blocks[BLOCKS];

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

// "<what> <ms> ms\n"
static void out_slow(const char* what, DWORD ms) {
    char text[96];
    char* p = text;
    char digits[12];
    int n = 0;
    while (*what)
        *p++ = *what++;
    *p++ = ' ';
    if (!ms)
        *p++ = '0';
    while (ms) {
        digits[n++] = (char)('0' + ms % 10);
        ms /= 10;
    }
    while (n)
        *p++ = digits[--n];
    *p++ = ' ';
    *p++ = 'm';
    *p++ = 's';
    *p++ = '\n';
    *p = 0;
    out(text);
}

void entry(void) {
    HANDLE heap = HeapCreate(0, 0, 0);
    if (!heap) {
        out("heapscale create failed\n");
        ExitProcess(1);
    }

    DWORD i;
    DWORD start = GetTickCount();
    for (i = 0; i < BLOCKS; ++i) {
        BYTE* p = (BYTE*)HeapAlloc(heap, 0, 64);
        if (!p) {
            out("heapscale alloc failed\n");
            ExitProcess(2);
        }
        memset(p, 0x5a, 64);
        blocks[i] = p;
    }
    DWORD elapsed = GetTickCount() - start;
    if (elapsed > LIMIT_MS) {
        out_slow("heapscale alloc too slow:", elapsed);
        ExitProcess(3);
    }

    // Growing a block past its class moves it, so the replacement has to be
    // threaded onto the owning heap's list instead of the one it was found
    // under, with the whole live set outstanding.
    start = GetTickCount();
    for (i = 0; i < BLOCKS; i += GROW_STRIDE) {
        BYTE* p = (BYTE*)HeapReAlloc(heap, 0, blocks[i], GROWN);
        if (!p || p[0] != 0x5a || p[63] != 0x5a) {
            out("heapscale realloc failed\n");
            ExitProcess(4);
        }
        p[GROWN - 1] = 0x5a;
        blocks[i] = p;
    }
    elapsed = GetTickCount() - start;
    if (elapsed > LIMIT_MS) {
        out_slow("heapscale realloc too slow:", elapsed);
        ExitProcess(5);
    }

    for (i = 0; i < BLOCKS; ++i) {
        BYTE* p = (BYTE*)blocks[i];
        if (p[0] != 0x5a || p[63] != 0x5a ||
            (i % GROW_STRIDE == 0 && p[GROWN - 1] != 0x5a) ||
            HeapSize(heap, 0, p) == (SIZE_T)-1) {
            out("heapscale content failed\n");
            ExitProcess(6);
        }
    }

    // Allocation order is the worst case for a list that pushes new blocks at
    // its head: every release has to walk the whole live set to find its node.
    start = GetTickCount();
    for (i = 0; i < BLOCKS; ++i) {
        if (!HeapFree(heap, 0, blocks[i])) {
            out("heapscale free failed\n");
            ExitProcess(7);
        }
        blocks[i] = 0;
    }
    elapsed = GetTickCount() - start;
    if (elapsed > LIMIT_MS) {
        out_slow("heapscale free too slow:", elapsed);
        ExitProcess(8);
    }

    if (!HeapDestroy(heap)) {
        out("heapscale destroy failed\n");
        ExitProcess(9);
    }
    out("heapscale ok\n");
    ExitProcess(0);
}
