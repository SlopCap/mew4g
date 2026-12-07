// Exercises the RIFF/mmio stream API against a WAV written by the guest:
// mmioOpenA, mmioDescend (RIFF then chunks), mmioRead, mmioSeek, mmioAscend and
// mmioClose, i.e. the path a game uses to load a sound bank.
#include <windows.h>
#include <mmsystem.h>

typedef char mmioinfo_layout_check[(sizeof(MMIOINFO) == 72) ? 1 : -1];
typedef char mmckinfo_layout_check[(sizeof(MMCKINFO) == 20) ? 1 : -1];

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void zero(void* p, unsigned n) {
    unsigned char* b = (unsigned char*)p;
    while (n--)
        *b++ = 0;
}

static void put16(unsigned char* p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char* p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static unsigned get16(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned get32(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) |
           ((unsigned)p[3] << 24);
}

#define WAV_SAMPLES 32
#define WAV_DATA (WAV_SAMPLES * 2)

static int make_wav(unsigned char* wav) {
    put32(wav + 0, mmioFOURCC('R', 'I', 'F', 'F'));
    put32(wav + 4, 36 + WAV_DATA);
    put32(wav + 8, mmioFOURCC('W', 'A', 'V', 'E'));
    put32(wav + 12, mmioFOURCC('f', 'm', 't', ' '));
    put32(wav + 16, 16);
    put16(wav + 20, 1);       // WAVE_FORMAT_PCM
    put16(wav + 22, 1);       // mono
    put32(wav + 24, 8000);    // samples per second
    put32(wav + 28, 16000);   // bytes per second
    put16(wav + 32, 2);       // block align
    put16(wav + 34, 16);      // bits per sample
    put32(wav + 36, mmioFOURCC('d', 'a', 't', 'a'));
    put32(wav + 40, WAV_DATA);
    for (int i = 0; i < WAV_SAMPLES; i++)
        put16(wav + 44 + i * 2, (unsigned)(short)(i * 100 - 1600));
    return 44 + WAV_DATA;
}

static void fail(const char* what, unsigned code) {
    out(what);
    out("\n");
    ExitProcess(code);
}

void entry(void) {
    char path[] = "C:\\mmio_test.wav";
    unsigned char wav[44 + WAV_DATA];
    unsigned char pcm[WAV_DATA];
    unsigned char probe[4];
    int wav_len = make_wav(wav);

    HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (file == INVALID_HANDLE_VALUE)
        fail("mmio create failed", 1);
    DWORD written = 0;
    if (!WriteFile(file, wav, (DWORD)wav_len, &written, 0) || written != (DWORD)wav_len)
        fail("mmio write failed", 2);
    CloseHandle(file);

    MMIOINFO info;
    zero(&info, sizeof(info));
    HMMIO h = mmioOpenA(path, &info, MMIO_READ | MMIO_ALLOCBUF);
    if (!h)
        fail("mmio open failed", 3);

    MMCKINFO riff;
    zero(&riff, sizeof(riff));
    if (mmioDescend(h, &riff, 0, MMIO_FINDRIFF) != 0 ||
        riff.ckid != mmioFOURCC('R', 'I', 'F', 'F') ||
        riff.fccType != mmioFOURCC('W', 'A', 'V', 'E') ||
        riff.cksize != (DWORD)(wav_len - 8))
        fail("mmio RIFF descend failed", 4);

    MMCKINFO fmt;
    zero(&fmt, sizeof(fmt));
    fmt.ckid = mmioFOURCC('f', 'm', 't', ' ');
    if (mmioDescend(h, &fmt, &riff, MMIO_FINDCHUNK) != 0 || fmt.cksize != 16)
        fail("mmio fmt descend failed", 5);
    unsigned char wfx[16];
    if (mmioRead(h, wfx, 16) != 16 || get16(wfx + 0) != 1 || get16(wfx + 2) != 1 ||
        get32(wfx + 4) != 8000 || get32(wfx + 8) != 16000 || get16(wfx + 12) != 2 ||
        get16(wfx + 14) != 16)
        fail("mmio fmt read failed", 6);
    if (mmioAscend(h, &fmt, 0) != 0)
        fail("mmio fmt ascend failed", 7);

    MMCKINFO data;
    zero(&data, sizeof(data));
    data.ckid = mmioFOURCC('d', 'a', 't', 'a');
    if (mmioDescend(h, &data, &riff, MMIO_FINDCHUNK) != 0 || data.cksize != WAV_DATA)
        fail("mmio data descend failed", 8);
    if (mmioRead(h, pcm, WAV_DATA) != WAV_DATA)
        fail("mmio data read failed", 9);
    for (int i = 0; i < WAV_SAMPLES; i++) {
        if (get16(pcm + i * 2) != (unsigned)(unsigned short)(short)(i * 100 - 1600))
            fail("mmio data mismatch", 10);
    }
    if (mmioAscend(h, &data, 0) != 0)
        fail("mmio data ascend failed", 11);

    // Rewind into the chunk so the stream cases a seek and a short read too.
    if (mmioSeek(h, (LONG)data.dwDataOffset, SEEK_SET) != (LONG)data.dwDataOffset)
        fail("mmio seek failed", 12);
    if (mmioRead(h, probe, 4) != 4 ||
        get16(probe) != (unsigned)(unsigned short)(short)-1600 ||
        get16(probe + 2) != (unsigned)(unsigned short)(short)-1500)
        fail("mmio seek read failed", 13);

    if (mmioClose(h, 0) != 0)
        fail("mmio close failed", 14);
    // Supplied buffers remain caller-owned and read/write uses the current cursor.
    char user_buffer[16];
    zero(&info, sizeof(info));
    info.pchBuffer = user_buffer;
    info.cchBuffer = sizeof(user_buffer);
    h = mmioOpenA(path, &info, MMIO_READWRITE);
    if (!h || mmioRead(h, probe, 2) != 2 || mmioWrite(h, "XY", 2) != 2 ||
        mmioSeek(h, 0, SEEK_SET) != 0 || mmioRead(h, probe, 4) != 4 ||
        probe[0] != 'R' || probe[1] != 'I' || probe[2] != 'X' || probe[3] != 'Y' ||
        mmioClose(h, 0) != 0)
        fail("mmio readwrite cursor or buffer ownership failed", 15);

    h = mmioOpenA(path, 0, MMIO_WRITE);
    if (!h || mmioWrite(h, "test", 4) != 4 || mmioClose(h, 0) != 0)
        fail("mmio write-only failed", 16);

    // RIFF containing an odd chunk followed by a LIST and a sibling chunk.
    unsigned char chunks[50];
    zero(chunks, sizeof(chunks));
    put32(chunks, mmioFOURCC('R','I','F','F')); put32(chunks + 4, 42);
    put32(chunks + 8, mmioFOURCC('W','A','V','E'));
    put32(chunks + 12, mmioFOURCC('o','d','d',' ')); put32(chunks + 16, 1);
    chunks[20] = 42;
    put32(chunks + 22, mmioFOURCC('L','I','S','T')); put32(chunks + 26, 8);
    put32(chunks + 30, mmioFOURCC('I','N','F','O'));
    put32(chunks + 34, mmioFOURCC('x','x','x','x'));
    put32(chunks + 38, mmioFOURCC('d','a','t','a')); put32(chunks + 42, 4);
    put32(chunks + 46, 1234);
    h = mmioOpenA(path, 0, MMIO_WRITE | MMIO_CREATE);
    if (!h || mmioWrite(h, (const char*)chunks, sizeof(chunks)) != sizeof(chunks) ||
        mmioClose(h, 0))
        fail("mmio chunk setup failed", 17);
    h = mmioOpenA(path, 0, MMIO_READ);
    zero(&riff, sizeof(riff));
    if (!h || mmioDescend(h, &riff, 0, MMIO_FINDRIFF))
        fail("mmio chunk riff failed", 18);
    zero(&fmt, sizeof(fmt));
    fmt.ckid = mmioFOURCC('o','d','d',' ');
    if (mmioDescend(h, &fmt, &riff, MMIO_FINDCHUNK) || mmioAscend(h, &fmt, 0))
        fail("mmio odd ascend failed", 19);
    zero(&data, sizeof(data));
    data.ckid = mmioFOURCC('d','a','t','a');
    if (mmioDescend(h, &data, &riff, MMIO_FINDCHUNK) ||
        mmioRead(h, probe, 4) != 4 || get32(probe) != 1234 || mmioClose(h, 0))
        fail("mmio list traversal failed", 20);
    // Create an odd-sized chunk and verify size backpatching, padding, and
    // that a search is bounded by the RIFF parent's true end.
    h = mmioOpenA(path, 0, MMIO_CREATE | MMIO_READWRITE);
    zero(&riff, sizeof(riff));
    riff.fccType = mmioFOURCC('W','A','V','E');
    zero(&data, sizeof(data));
    data.ckid = mmioFOURCC('d','a','t','a');
    if (!h || mmioCreateChunk(h, &riff, MMIO_CREATERIFF) ||
        mmioCreateChunk(h, &data, 0) || mmioWrite(h, "abc", 3) != 3 ||
        mmioAscend(h, &data, 0) || data.cksize != 3 ||
        mmioAscend(h, &riff, 0) || riff.cksize != 16 || mmioClose(h, 0))
        fail("mmio create chunk failed", 21);
    file = CreateFileA(path, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
    zero(chunks, sizeof(chunks));
    DWORD read = 0;
    if (file == INVALID_HANDLE_VALUE || !ReadFile(file, chunks, 24, &read, 0) || read != 24 ||
        get32(chunks + 4) != 16 || get32(chunks + 16) != 3 || chunks[23] != 0)
        fail("mmio created bytes failed", 22);
    CloseHandle(file);
    h = mmioOpenA(path, 0, MMIO_READ);
    zero(&riff, sizeof(riff));
    if (!h || mmioDescend(h, &riff, 0, MMIO_FINDRIFF))
        fail("mmio created riff failed", 23);
    zero(&data, sizeof(data));
    data.ckid = mmioFOURCC('d','a','t','a');
    if (mmioDescend(h, &data, &riff, MMIO_FINDCHUNK) || data.cksize != 3 ||
        mmioClose(h, 0))
        fail("mmio created data failed", 24);
    DeleteFileA(path);

    out("mmio ok\n");
    ExitProcess(0);
}
