// wmvcore.dll: Windows Media Format reader backed by vendored FFmpeg.
// The guest-facing COM reader delivers decoded I420 or BGRA video (whichever
// the guest's movie decoder can size correctly) and PCM audio from ASF/WMV
// files or a guest-provided IStream.

#include "win32/wmvcore.h"
#include "config.h"

#ifdef MEW4G_NO_WMV

// The movie player is disabled at build time (MEW4G_ENABLE_WMV=OFF). The stub
// reports a source that opens successfully so the decoder initialises
// normally, but exposes no outputs and therefore no IWMReaderAdvanced, which
// makes the decoder treat the file as unplayable and continue with the rest of
// the intro instead of aborting startup.

#include "win32/win32.h"
#include "core/fp_state.h"
#include "module/module.h"

#include <stdlib.h>
#include <string.h>

namespace {

constexpr i32 S_OK_ = 0;
constexpr i32 E_FAIL_ = (i32)0x80004005u;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 NS_E_NO_MORE_SAMPLES_ = (i32)0xC00D0BCFu;

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID IID_IWMReader_ = {0x96406BD6, 0x2B2B, 0x11D3,
                             {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMSyncReader_ = {0x9397F121, 0x7705, 0x4DC9,
                                 {0xB0, 0x49, 0x98, 0xB6, 0x98, 0x18, 0x84, 0x14}};

struct FakeReader {
    void** vtbl;
    u32 refs;
    void* callback;
    void* context;
};

bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

i32 MEW4GAPI reader_QueryInterface(FakeReader* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IWMReader_)) {
        *out = self;
        __atomic_add_fetch(&self->refs, 1, __ATOMIC_RELAXED);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

// COM objects are shared between the engine's threads, so the reference counts
// are updated atomically.
u32 MEW4GAPI reader_AddRef(FakeReader* self) {
    return __atomic_add_fetch(&self->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI reader_Release(FakeReader* self) {
    u32 refs = __atomic_sub_fetch(&self->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs)
        free(self);
    return refs;
}

typedef i32(MEW4GAPI* ReaderCallbackOnStatus)(void*, u32, i32, u32, void*, void*);

static void fake_reader_status(FakeReader* r, u32 status) {
    if (!r || !r->callback)
        return;
    void** vt = *(void***)r->callback;
    if (vt && vt[3]) {
        GuestCallFp fp;
        ((ReaderCallbackOnStatus)vt[3])(r->callback, status, 0, 0, nullptr, r->context);
    }
}

// WMT_STATUS
constexpr u32 WMT_OPENED_ = 1;
constexpr u32 WMT_EOF_ = 4;

i32 MEW4GAPI reader_Open(FakeReader* r, const u16* url, void* callback, void* context) {
    r->callback = callback;
    r->context = context;
    // WMF reports that a source was opened through the callback, and the
    // decoder blocks on its async event until it arrives.
    fake_reader_status(r, WMT_OPENED_);
    return S_OK_;
}

i32 MEW4GAPI reader_Close(FakeReader*) {
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputCount(FakeReader*, u32* count) {
    if (count)
        *count = 0;
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputProps(FakeReader*, u32, void** props) {
    if (props)
        *props = nullptr;
    return E_FAIL_;
}

i32 MEW4GAPI reader_SetOutputProps(FakeReader*, u32, void*) {
    return E_FAIL_;
}

i32 MEW4GAPI reader_GetOutputFormatCount(FakeReader*, u32, u32* count) {
    if (count)
        *count = 0;
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputFormat(FakeReader*, u32, u32, void** props) {
    if (props)
        *props = nullptr;
    return E_FAIL_;
}

i32 MEW4GAPI reader_Start(FakeReader* r, u64, u64, float, void*) {
    // No streams and no frames: report the movie as finished immediately so
    // the engine leaves its cutscene state.
    fake_reader_status(r, WMT_EOF_);
    return S_OK_;
}

i32 MEW4GAPI reader_Stop(FakeReader*) {
    return S_OK_;
}

i32 MEW4GAPI reader_Pause(FakeReader*) {
    return E_FAIL_;
}

i32 MEW4GAPI reader_Resume(FakeReader*) {
    return E_FAIL_;
}

i32 MEW4GAPI reader_unsupported(void*) {
    return E_FAIL_;
}

void* g_reader_vtbl[40];

struct ReaderVtblInit {
    ReaderVtblInit() {
        for (u32 i = 0; i < 40; i++)
            g_reader_vtbl[i] = (void*)&reader_unsupported;
        g_reader_vtbl[0] = (void*)&reader_QueryInterface;
        g_reader_vtbl[1] = (void*)&reader_AddRef;
        g_reader_vtbl[2] = (void*)&reader_Release;
        g_reader_vtbl[3] = (void*)&reader_Open;
        g_reader_vtbl[4] = (void*)&reader_Close;
        g_reader_vtbl[5] = (void*)&reader_GetOutputCount;
        g_reader_vtbl[6] = (void*)&reader_GetOutputProps;
        g_reader_vtbl[7] = (void*)&reader_SetOutputProps;
        g_reader_vtbl[8] = (void*)&reader_GetOutputFormatCount;
        g_reader_vtbl[9] = (void*)&reader_GetOutputFormat;
        g_reader_vtbl[10] = (void*)&reader_Start;
        g_reader_vtbl[11] = (void*)&reader_Stop;
        g_reader_vtbl[12] = (void*)&reader_Pause;
        g_reader_vtbl[13] = (void*)&reader_Resume;
    }
};
ReaderVtblInit g_reader_vtbl_init;

i32 MEW4GAPI fake_sync_QueryInterface(FakeReader* self, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IWMSyncReader_)) {
        *out = self;
        __atomic_add_fetch(&self->refs, 1, __ATOMIC_RELAXED);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}
i32 MEW4GAPI fake_sync_Open(FakeReader*, const u16*) { return S_OK_; }
i32 MEW4GAPI fake_sync_Close(FakeReader*) { return S_OK_; }
i32 MEW4GAPI fake_sync_SetRange(FakeReader*, u64, u64) { return S_OK_; }
i32 MEW4GAPI fake_sync_SetRangeByFrame(FakeReader*, u16, u64, u64) { return S_OK_; }
i32 MEW4GAPI fake_sync_GetNextSample(FakeReader*, u16, void** buf, u64*, u64*, u32*, u32*, u16*) {
    if (buf)
        *buf = nullptr;
    return NS_E_NO_MORE_SAMPLES_;
}
i32 MEW4GAPI fake_sync_stub8(void*, void*) { return E_FAIL_; }
i32 MEW4GAPI fake_sync_stub12(void*, void*, void*) { return E_FAIL_; }
i32 MEW4GAPI fake_sync_stub16(void*, void*, void*, void*) { return E_FAIL_; }
i32 MEW4GAPI fake_sync_stub24(void*, void*, void*, void*, void*, void*) { return E_FAIL_; }

void* g_sync_reader_vtbl[] = {
    (void*)&fake_sync_QueryInterface, (void*)&reader_AddRef, (void*)&reader_Release,
    (void*)&fake_sync_Open,           (void*)&fake_sync_Close,
    (void*)&fake_sync_SetRange,       (void*)&fake_sync_SetRangeByFrame,
    (void*)&fake_sync_GetNextSample,  (void*)&fake_sync_stub16,
    (void*)&fake_sync_stub12,         (void*)&fake_sync_stub12,
    (void*)&fake_sync_stub12,         (void*)&fake_sync_stub24,
    (void*)&fake_sync_stub24,         (void*)&reader_GetOutputCount,
    (void*)&reader_GetOutputProps,    (void*)&reader_SetOutputProps,
    (void*)&reader_GetOutputFormatCount, (void*)&reader_GetOutputFormat,
    (void*)&fake_sync_stub12,         (void*)&fake_sync_stub12,
    (void*)&fake_sync_stub12,         (void*)&fake_sync_stub12,
    (void*)&fake_sync_stub8,
};

} // namespace

extern "C" {

i32 MEW4GAPI WMCreateReader(void* certificate, u32 rights, void** out) {
    (void)certificate;
    (void)rights;
    if (!out)
        return E_POINTER_;
    FakeReader* r = (FakeReader*)calloc(1, sizeof(FakeReader));
    if (!r)
        return (i32)0x8007000Eu;
    r->vtbl = g_reader_vtbl;
    r->refs = 1;
    *out = r;
    return S_OK_;
}

i32 MEW4GAPI WMCreateSyncReader(void* certificate, u32 rights, void** out) {
    (void)certificate;
    (void)rights;
    if (!out)
        return E_POINTER_;
    FakeReader* r = (FakeReader*)calloc(1, sizeof(FakeReader));
    if (!r)
        return (i32)0x8007000Eu;
    r->vtbl = g_sync_reader_vtbl;
    r->refs = 1;
    *out = r;
    return S_OK_;
}

} // extern "C"

static const ModuleExport g_wmvcore_exports[] = {
    {"WMCreateReader", 0, (void*)(uptr)&WMCreateReader, nullptr},
    {"WMCreateSyncReader", 0, (void*)(uptr)&WMCreateSyncReader, nullptr},
};

void wmvcore_init(void) {
    module_register_builtin("wmvcore.dll", g_wmvcore_exports,
                            (u32)ARRAY_SIZE(g_wmvcore_exports), 0, nullptr);
}

#else // !MEW4G_NO_WMV

#include "win32/win32.h"
#include "module/module.h"
#include "core/common.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "vfs/vfs.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

namespace {

// ---------------------------------------------------------------------------
// HRESULTs / WMT constants
// ---------------------------------------------------------------------------

constexpr i32 S_OK_ = 0;
constexpr i32 S_FALSE_ = 1;
constexpr i32 E_NOTIMPL_ = (i32)0x80004001u;
constexpr i32 E_NOINTERFACE_ = (i32)0x80004002u;
constexpr i32 E_POINTER_ = (i32)0x80004003u;
constexpr i32 E_FAIL_ = (i32)0x80004005u;
constexpr i32 E_UNEXPECTED_ = (i32)0x8000FFFFu;
constexpr i32 E_OUTOFMEMORY_ = (i32)0x8007000Eu;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
// WMF reports a missing header attribute (or stream) this way; callers treat
// it as "not present" rather than as a failure.
constexpr i32 NS_E_INVALID_NAME_ = (i32)0xC00D07F0u;
constexpr i32 ASF_E_BUFFERTOOSMALL_ = (i32)0xC00D002Cu;
constexpr i32 NS_E_NO_MORE_SAMPLES_ = (i32)0xC00D0BCFu;

constexpr u32 WMT_ERROR_ = 0;
constexpr u32 WMT_OPENED_ = 1;
constexpr u32 WMT_BUFFERING_START_ = 2;
constexpr u32 WMT_BUFFERING_STOP_ = 3;
constexpr u32 WMT_EOF_ = 4;
constexpr u32 WMT_END_OF_STREAMING_ = 6;
constexpr u32 WMT_STARTED_ = 11;
constexpr u32 WMT_STOPPED_ = 12;
constexpr u32 WMT_CLOSED_ = 13;

constexpr u32 WM_SF_CLEANPOINT_ = 0x1;

constexpr u32 WMT_TYPE_DWORD_ = 0;
constexpr u32 WMT_TYPE_STRING_ = 1;
constexpr u32 WMT_TYPE_BINARY_ = 2;
constexpr u32 WMT_TYPE_BOOL_ = 3;
constexpr u32 WMT_TYPE_QWORD_ = 4;
constexpr u32 WMT_TYPE_WORD_ = 5;
constexpr u32 WMT_TYPE_GUID_ = 6;

constexpr u32 WMT_PLAY_MODE_AUTOSELECT_ = 0;

// IWMReaderAdvanced stream selection values.
constexpr i32 WMT_OFF_ = 0;
constexpr i32 WMT_CLEANPOINT_ONLY_ = 1;
constexpr i32 WMT_ON_ = 2;

constexpr u32 MAX_SAMPLE_SIZE_ = 8u * 1024u * 1024u;

enum {
    WMV_VIDEO_OUT = 0,
    WMV_AUDIO_OUT = 1,
    WMV_NO_OUTPUT = 0xFFFFFFFFu,
};

// ---------------------------------------------------------------------------
// GUIDs
// ---------------------------------------------------------------------------

const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000,
                            {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID IID_IWMReader_ = {0x96406BD6, 0x2B2B, 0x11D3,
                             {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMReaderAdvanced_ = {0x96406BEA, 0x2B2B, 0x11D3,
                                     {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMReaderAdvanced2_ = {0xAE14A945, 0xB90C, 0x4D0D,
                                      {0x91, 0x27, 0x80, 0xD6, 0x65, 0xF7, 0xD7, 0x3E}};
const GUID IID_IWMReaderCallbackAdvanced_ = {0x96406BEB, 0x2B2B, 0x11D3,
                                             {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMMediaProps_ = {0x96406BCE, 0x2B2B, 0x11D3,
                                 {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMOutputMediaProps_ = {0x96406BD7, 0x2B2B, 0x11D3,
                                       {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMHeaderInfo_ = {0x96406BDA, 0x2B2B, 0x11D3,
                                 {0xB3, 0x6B, 0x00, 0xC0, 0x4F, 0x61, 0x08, 0xFF}};
const GUID IID_IWMHeaderInfo2_ = {0x15CF9781, 0x454E, 0x482E,
                                  {0xB3, 0x93, 0x85, 0xFA, 0xE4, 0x87, 0xA8, 0x10}};
const GUID IID_IWMHeaderInfo3_ = {0x15CC68E3, 0x27CC, 0x4ECD,
                                  {0xB2, 0x22, 0x3F, 0x5D, 0x02, 0xD8, 0x0B, 0xD5}};
const GUID IID_INSSBuffer_ = {0xE1CD3524, 0x03D7, 0x11D2,
                              {0x9E, 0xED, 0x00, 0x60, 0x97, 0xD2, 0xD7, 0xCF}};
const GUID IID_IWMSyncReader_ = {0x9397F121, 0x7705, 0x4DC9,
                                 {0xB0, 0x49, 0x98, 0xB6, 0x98, 0x18, 0x84, 0x14}};
// Media type / format type GUIDs.
const GUID WMMEDIATYPE_Video_ = {0x73646976, 0x0000, 0x0010,
                                 {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID WMMEDIATYPE_Audio_ = {0x73647561, 0x0000, 0x0010,
                                 {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID WMMEDIASUBTYPE_PCM_ = {0x00000001, 0x0000, 0x0010,
                                  {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID WMMEDIASUBTYPE_RGB32_ = {0xE436EB7E, 0x524F, 0x11CE,
                                    {0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
const GUID WMMEDIASUBTYPE_I420_ = {0x30323449, 0x0000, 0x0010,
                                   {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID WMFORMAT_VideoInfo_ = {0x05589F80, 0xC356, 0x11CE,
                                  {0xBF, 0x01, 0x00, 0xAA, 0x00, 0x55, 0x59, 0x5A}};
const GUID WMFORMAT_WaveFormatEx_ = {0x05589F81, 0xC356, 0x11CE,
                                     {0xBF, 0x01, 0x00, 0xAA, 0x00, 0x55, 0x59, 0x5A}};

bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

// Four printable characters of a media subtype GUID ('WMV3', ...), for the log.
// GUIDs that are not fourcc-based come out as question marks.
const char* subtype_tag(const GUID* g) {
    static char tag[5];
    u32 d = g->Data1;
    for (int i = 0; i < 4; i++) {
        u8 c = (u8)(d >> (i * 8));
        tag[i] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    tag[4] = 0;
    return tag;
}

u64 now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000ull + (u64)(ts.tv_nsec / 1000);
}

// Limit queued video frames while the delivery thread catches up. This is a
// prefetch depth, not free memory: each queued frame is a full picture of the
// movie (3.7 MB at 720p as BGRA, 1.4 MB as I420).
constexpr int MEDIA_BUFFER_FRAMES = 8;
// Video frames one demuxer pass may decode. The delivery thread shares this with
// the audio, and a 720p frame costs more than a whole audio sample, so a pass
// that decodes a burst holds the voice dry for as long as the burst takes. One
// per pass spreads the decode over the iterations the loop makes anyway (~47 a
// second against 30 frames to decode), instead of stopping the sound for a
// sixth of a second when the picture queue needs refilling.
constexpr int MEDIA_VIDEO_BUDGET = 1;
// Packets read for the audio but belonging to the video, kept in container order
// until the picture path decodes them. Generous on purpose: a packet that cannot
// be kept cannot be read past either - the demuxer has no push-back - and losing
// one is not a lost frame but a broken reference chain, which smears every frame
// of the GOP after it. The stash only grows while the picture is held back (see
// reader_worker), so it stays at a handful in practice.
constexpr int MEDIA_PENDING_PACKETS = 64;
// Picture packets an *audio* pass may decode, and only to make room in the stash
// above. Oldest first, so the picture keeps its order. Small: this is the path
// that costs the sound, and it is only there so a deep stash cannot wedge the
// audio forever.
constexpr int MEDIA_VIDEO_BUDGET_AUDIO = 2;
// Audio packets decoded ahead of delivery. A sample only exists once its
// packets have been decoded, so decoding on demand puts the decoder in the
// delivery path of every single sample.
constexpr int MEDIA_AUDIO_AHEAD = 4;

// The engine consumes audio one sample per *presented frame*: CWMFDecoder::Frame
// runs SubmitVideo (FUN_00718ad0) and then SubmitAudio (FUN_00718da0), and the
// latter pops at most one queued sample and submits it to XAudio2 - so the voice
// is fed one sample per frame, never more. A sample must therefore carry one
// frame period of PCM: shorter samples leave the voice starved on most frames,
// longer ones back up in the guest's pool until it recycles a buffer XAudio2 is
// still playing (heard as crackle), and any sample already due when it arrives
// makes SubmitAudio drop the queue and flush the voice.
//
// The frame period is measured at runtime (see reader_note_presented) rather than
// assumed to be the container's 30 fps, because the movie is presented by the
// game's render loop, which on a slower machine runs below the movie's rate.
//
// The floor is the measured frame period; the interval at which the engine
// actually takes audio samples is the ceiling. One sample per frame makes the
// sound advance at exactly the speed of the picture, but that only holds while
// the reader can fill a sample inside a frame - if it cannot, the engine is
// taken from once per take interval, and a shorter sample would leave the voice
// silent for the rest of that interval (heard as a stutter) and play the movie's
// audio slower than realtime (heard as the sound falling behind the picture).
// See audio_sample_us for the byte-exact form of this.
constexpr u32 AUDIO_SAMPLE_MIN_MS = 20;
constexpr u32 AUDIO_SAMPLE_MAX_MS = 400;


// Audio is handed over one sample at a time; the queue depth bounds both the
// latency between the picture and the sound and the interruptions it survives.
// It is four and not two because the guest can stop running the delivery thread
// for a quarter of a second (it is loading a level while the intro plays, as the
// logs show); whatever is queued at that moment is all the voice has to play,
// and anything shorter than the stall leaves the sound permanently behind - the
// engine submits at most one sample per presented frame, so it never catches up.
// CWMFDecoder::SubmitAudio pops at most one queued sample per Frame call and
// flushes the voice if it discards samples behind the current video timestamp.
constexpr u32 AUDIO_MAX_PENDING = 4;
// Video samples handed over but not yet taken. The engine presents a frame the
// moment it pops it, so every queued frame is one frame of the picture running
// ahead of the sound; more than a couple of them is a visible lip-sync error.
constexpr u32 VIDEO_MAX_PENDING = 2;
// Picture the movie clock has passed by more than this is dropped instead of
// handed over.
//
// The engine presents the picture the way it submits the sound, one queued frame
// per presented frame, but there is no voice playing the picture at realtime: a
// frame the render loop does not pop is not shown again later, and every frame
// handed over after it arrives one presentation late as well - so a render loop
// that runs below the movie's 30 fps for a moment leaves the picture further
// behind the sound for the rest of the movie. The sound cannot notice: it plays
// at realtime whatever the frame rate is, and its sample length follows the
// interval the engine takes samples at, so the movie starts in sync and slowly
// turns into slow motion with the soundtrack still perfect.
//
// The engine can skip video behind its last audio stamp, but not behind the
// wall clock. The delivery loop holds it to that clock: frames the
// clock has passed are freed instead of shown (see reader_worker). Three frame
// periods, like AUDIO_MAX_LAG_MS is two sample lengths for the sound.
constexpr u32 VIDEO_MAX_LAG_MS = 100;
// Audio that has fallen further behind the picture than this is skipped instead
// of played: the engine submits at most one sample per presented frame, so a
// backlog can never be worked off, and playing it would leave the whole movie
// out of sync instead of one gap.
//
// It is a *skipping* bound, not a tolerance to settle at: whatever this is set
// to becomes the lip-sync error for the rest of the movie, because nothing moves
// the sound forward again once the skips stop. At 300 ms the log showed exactly
// that - lead -254 to -487 ms on every single pacing line - with the sound so far
// behind that samples were handed over for moments the picture had already
// passed. Two sample lengths is enough to ride out the jitter of the take
// interval and still leaves the sound running ahead of the picture.
constexpr u32 AUDIO_MAX_LAG_MS = 60;
// PCM the voice should always have in hand, in microseconds.
//
// CWMFDecoder::SubmitAudio submits at most one sample per presented frame, so the
// voice is handed each buffer at the moment the previous one is due to end - it
// never gets ahead of the sound by itself, and a sample that arrives a few
// milliseconds late is that many milliseconds of silence in the middle of the
// soundtrack. The logs show the frame loop jittering by 25-30 ms, so without a
// cushion the voice runs dry on a large share of frames, which is heard as
// constant crackle rather than as anything as clean as a gap.
//
// The level cannot be set once and forgotten: it is the difference between the
// PCM handed over and the wall clock, and any rounding in the sample length
// drains it. So it is measured and corrected continuously (see
// reader_note_presented), and 100 ms is the target. One frame period is not
// enough: the engine pops at most one sample per *Frame* call, so between two
// takes nothing can enter the voice at all (the logs show that gap at 22-31 ms
// every second), and the voice plays through it. Three frame periods of cushion
// covers a stuttered frame plus the frames either side; it is the price of a
// voice that does not run dry, and 100 ms of sound is still inside the range
// where the picture reads as being in sync.
constexpr i32 AUDIO_VOICE_TARGET_US = 100000;
// If the engine stops consuming (paused movie, output disabled), fall back to
// paced delivery after this many frame periods instead of stalling.
constexpr u32 AUDIO_STALL_PERIODS = 3;
// One handed-over sample. The engine does not copy it (CWMFDecoder::OnSample
// keeps the sample object itself and SubmitAudio passes its buffer straight to
// XAudio2), so this is only a sanity bound: it has to be big enough for the
// longest sample length above - 400 ms of 6 channel 44.1 kHz PCM is 212 KiB.
constexpr u32 AUDIO_SAMPLE_MAX_BYTES = 256u * 1024u;
// Short smoothstep de-click ramp/crossfade applied across stream boundaries,
// lag catch-up splices, and forward PTS discontinuities so XAudio2 never sees
// an instantaneous waveform step.
constexpr u32 AUDIO_DECLICK_MS = 6u;
// Forward PTS jump threshold (5 ms) above which a timestamp discontinuity is
// treated as a real gap rather than ASF millisecond rounding jitter.
constexpr u64 AUDIO_PTS_GAP_100NS = 50000ull;

i16 float_to_s16(float v) {
    if (!(v >= -1.0f && v <= 1.0f)) {
        if (v > 1.0f)
            return 32767;
        if (v < -1.0f)
            return -32768;
        return 0; // NaN -> silence rather than full-scale INT16_MIN spike
    }
    float scaled = v * 32767.0f;
    i32 s = (i32)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    if (s > 32767)
        s = 32767;
    else if (s < -32768)
        s = -32768;
    return (i16)s;
}

float audio_smoothstep(u32 i, u32 n) {
    float t = (float)(i + 1u) / (float)(n + 1u);
    return t * t * (3.0f - 2.0f * t);
}

u32 audio_fade_frames(u32 rate, u32 avail) {
    u32 n = (u32)((u64)rate * AUDIO_DECLICK_MS / 1000ull);
    if (n < 16u)
        n = 16u;
    return n < avail ? n : avail;
}

void cond_wait_ms(mew4g_cond_t* cond, mew4g_mutex_t* mutex, u32 ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ms / 1000);
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    mew4g_cond_timedwait(cond, mutex, &ts);
}

// ---------------------------------------------------------------------------
// Unimplemented method stubs
//
// i386 stdcall methods pop their own arguments, so a stub must be declared
// with the same total argument size as the interface method it stands in for,
// otherwise the guest stack is corrupted. The handful below cover every size
// used by the WMF interfaces implemented here.
// ---------------------------------------------------------------------------

i32 MEW4GAPI stub4(void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub8(void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub12(void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub16(void*, void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub20(void*, void*, void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub24(void*, void*, void*, void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub28(void*, void*, void*, void*, void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub32(void*, void*, void*, void*, void*, void*, void*, void*) {
    return E_NOTIMPL_;
}
i32 MEW4GAPI stub36(void*, void*, void*, void*, void*, void*, void*, void*, void*) {
    return E_NOTIMPL_;
}

// ---------------------------------------------------------------------------
// Media: ASF demuxing and WMV/WMA decoding.
// ---------------------------------------------------------------------------

struct VideoFrame {
    u32 width, height, playms;
    double fps;
    u8* pixels;
    bool yuv;
    VideoFrame* next;
};
struct AudioPacket {
    int frames, channels, freq;
    u32 playms;
    float* samples;
    AudioPacket* next;
};

void free_video(const VideoFrame* f) {
    if (f) { free(f->pixels); free((void*)f); }
}
void free_audio(const AudioPacket* a) {
    if (a) { free(a->samples); free((void*)a); }
}

// Which video layout the guest's movie decoder can consume.
//
// Bound in Blood's CWMFDecoder derives its frame buffer size from the subtype's
// slot in a table (RGB565 2, RGB24 3, RGB32 4, I420 1 byte per pixel), so an
// I420 sample at 1.5 bytes per pixel never fits its pool and the movie stays
// black. It takes RGB32, which its movie texture stores as A8R8G8B8 - BGRA in
// memory.
//
// Gunslinger's CWMFDecoder::SetupOutputFormat (FUN_00719a40) has an explicit
// w*h*3/2 branch for I420/YV12 and ranks both above RGB32 in its subtype table;
// its movie view then allocates a Y plane plus half-size U/V planes
// (FUN_0057c5a0/FUN_0057c840) and draws them through the YUV shader. That is
// the layout its colours are rendered for, so keep delivering I420 there.
bool video_uses_i420(void) {
    Module* main = module_main();
    if (!main)
        return true;
    return !strstr(main->name, "cojbib") && !strstr(main->name, "coj_bib");
}

struct Media {
    AVFormatContext* format;
    AVIOContext* io;
    AVCodecContext* video;
    AVCodecContext* audio;
    AVFrame* frame;
    AVPacket* packet;
    SwsContext* scale;
    SwrContext* resample;
    int video_stream, audio_stream;
    // Current output layout and the stable, game-specific enumeration order.
    bool yuv;
    bool default_yuv;
    bool video_packet_logged;
    bool video_received_logged;
    bool video_logged;
    VideoFrame *video_head, *video_tail;
    AudioPacket *audio_head, *audio_tail;
    u32 video_count, audio_count;
    u32 width, height, duration_ms, audio_taken_ms;
    double fps;
    int audio_channels, audio_rate;
    bool has_video, has_audio, eof, drained, failed;
    bool want_video, want_audio;
    u32 seek_ms;
    u8* mem;
    size_t mem_len, mem_pos;
    AVPacket* pend[MEDIA_PENDING_PACKETS];
    int pend_count;
};

// Picture packets set aside by an audio pass (see media_pump), in the order the
// container interleaved them.
void media_pend_clear(Media* m) {
    while (m->pend_count) av_packet_free(&m->pend[--m->pend_count]);
}
AVPacket* media_pend_pop(Media* m) {
    if (!m->pend_count)
        return nullptr;
    AVPacket* pkt = m->pend[0];
    --m->pend_count;
    memmove(m->pend, m->pend + 1, (size_t)m->pend_count * sizeof(m->pend[0]));
    m->pend[m->pend_count] = nullptr;
    return pkt;
}

void media_stop(Media* m) {
    while (m->video_head) { VideoFrame* n = m->video_head->next; free_video(m->video_head); m->video_head = n; }
    while (m->audio_head) { AudioPacket* n = m->audio_head->next; free_audio(m->audio_head); m->audio_head = n; }
    m->video_tail = nullptr; m->audio_tail = nullptr;
    m->video_count = m->audio_count = 0;
    media_pend_clear(m);
    sws_freeContext(m->scale); m->scale = nullptr;
    swr_free(&m->resample);
    av_frame_free(&m->frame); av_packet_free(&m->packet);
    avcodec_free_context(&m->video); avcodec_free_context(&m->audio);
    avformat_close_input(&m->format);
    if (m->io) { av_freep(&m->io->buffer); avio_context_free(&m->io); }
    m->has_video = m->has_audio = m->eof = m->drained = m->failed = false;
    m->video_packet_logged = false;
    m->video_received_logged = false;
    m->video_logged = false;
    m->width = m->height = m->duration_ms = 0; m->fps = 0;
}
void media_close(Media* m) {
    media_stop(m); free(m->mem); m->mem = nullptr; m->mem_len = m->mem_pos = 0;
}
int mem_io_read(void* opaque, u8* buf, int size) {
    Media* m = (Media*)opaque;
    size_t left = m->mem_len - m->mem_pos;
    if (!left) return AVERROR_EOF;
    size_t n = (size_t)size < left ? (size_t)size : left;
    memcpy(buf, m->mem + m->mem_pos, n); m->mem_pos += n;
    return (int)n;
}
i64 mem_io_seek(void* opaque, i64 offset, int whence) {
    Media* m = (Media*)opaque;
    if (whence == AVSEEK_SIZE) return (i64)m->mem_len;
    whence &= ~AVSEEK_FORCE;
    i64 base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (i64)m->mem_pos :
               whence == SEEK_END ? (i64)m->mem_len : -1;
    if (base < 0 || offset < -base || offset > (i64)m->mem_len - base) return AVERROR(EINVAL);
    m->mem_pos = (size_t)(base + offset); return (i64)m->mem_pos;
}

AVCodecContext* media_codec(AVFormatContext* format, int stream) {
    if (stream < 0) return nullptr;
    AVCodecParameters* par = format->streams[stream]->codecpar;
    const char* type = av_get_media_type_string(par->codec_type);
    const char* name = avcodec_get_name(par->codec_id);
    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    if (!codec) {
        LOG_WARN("wmvcore: no FFmpeg decoder for %s stream %d (%s, codec id %d)",
                 type ? type : "unknown", stream, name, (int)par->codec_id);
        return nullptr;
    }
    LOG_DEBUG("wmvcore: opening %s decoder '%s' for stream %d (%dx%d, tag %08x)",
             type ? type : "unknown", codec->name, stream, par->width, par->height,
             par->codec_tag);
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) return nullptr;
    int ret = avcodec_parameters_to_context(ctx, par);
    if (ret >= 0)
        ret = avcodec_open2(ctx, codec, nullptr);
    if (ret < 0) {
        char error[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, error, sizeof(error));
        LOG_WARN("wmvcore: cannot open %s decoder '%s': %s", type ? type : "unknown",
                 codec->name, error);
        avcodec_free_context(&ctx);
        return nullptr;
    }
    return ctx;
}

u32 frame_time_ms(Media* m, AVFrame* f, int stream) {
    i64 pts = f->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) return 0;
    AVStream* st = m->format->streams[stream];
    i64 ms = av_rescale_q(pts, st->time_base, AVRational{1, 1000});
    if (m->format->start_time != AV_NOPTS_VALUE)
        ms -= m->format->start_time / 1000;
    return ms > 0 ? (u32)ms : 0;
}

bool media_queue_frame(Media* m, AVFrame* f, bool video) {
    if ((video && !m->want_video) || (!video && !m->want_audio)) return true;
    if (frame_time_ms(m, f, video ? m->video_stream : m->audio_stream) < m->seek_ms)
        return true;
    if (video) {
        if (!m->video_received_logged) {
            m->video_received_logged = true;
            LOG_DEBUG("wmvcore: FFmpeg emitted first video frame (%dx%d, format %d, timestamp %u ms)",
                     f->width, f->height, f->format,
                     frame_time_ms(m, f, m->video_stream));
        }
        if (f->width != (int)m->width || f->height != (int)m->height) {
            LOG_WARN("wmvcore: decoded video size %dx%d differs from stream size %ux%u",
                     f->width, f->height, m->width, m->height);
            return false;
        }
        VideoFrame* out = (VideoFrame*)calloc(1, sizeof(*out));
        if (!out) return false;
        out->width = m->width; out->height = m->height; out->fps = m->fps;
        out->yuv = m->yuv;
        out->playms = frame_time_ms(m, f, m->video_stream);
        AVPixelFormat fmt = m->yuv ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_BGRA;
        int size = av_image_get_buffer_size(fmt, f->width, f->height, 1);
        if (size <= 0 || !(out->pixels = (u8*)malloc((size_t)size))) { free(out); return false; }
        u8* dst[4] = {}; int lines[4] = {};
        av_image_fill_arrays(dst, lines, out->pixels, fmt, f->width, f->height, 1);
        m->scale = sws_getCachedContext(m->scale, f->width, f->height, (AVPixelFormat)f->format,
                                        f->width, f->height, fmt, SWS_BILINEAR,
                                        nullptr, nullptr, nullptr);
        int scaled = m->scale ? sws_scale(m->scale, f->data, f->linesize, 0, f->height, dst, lines) : 0;
        if (scaled <= 0) {
            LOG_WARN("wmvcore: video conversion failed (format %d, %dx%d, scaler %s, rows %d)",
                     f->format, f->width, f->height, m->scale ? "ready" : "unavailable", scaled);
            free_video(out); return false;
        }
        if (!m->video_logged) {
            m->video_logged = true;
            LOG_DEBUG("wmvcore: video decodes (%dx%d, FFmpeg format %d, first frame at %u ms)",
                     f->width, f->height, f->format, out->playms);
        }
        if (m->video_tail) m->video_tail->next = out; else m->video_head = out;
        m->video_tail = out; ++m->video_count;
    } else {
        if (!m->resample) {
            if (swr_alloc_set_opts2(&m->resample, &m->audio->ch_layout, AV_SAMPLE_FMT_FLT,
                                    m->audio_rate, &m->audio->ch_layout,
                                    (AVSampleFormat)f->format, f->sample_rate, 0, nullptr) < 0 ||
                swr_init(m->resample) < 0) return false;
        }
        int capacity = swr_get_out_samples(m->resample, f->nb_samples);
        if (capacity <= 0 || capacity > 1048576) return false;
        AudioPacket* out = (AudioPacket*)calloc(1, sizeof(*out));
        if (!out) return false;
        out->samples = (float*)malloc((size_t)capacity * m->audio_channels * sizeof(float));
        if (!out->samples) { free(out); return false; }
        u8* dst = (u8*)out->samples;
        int frames = swr_convert(m->resample, &dst, capacity, (const u8**)f->extended_data, f->nb_samples);
        if (frames < 0) { free_audio(out); return false; }
        if (!frames) { free_audio(out); return true; }
        out->frames = frames; out->channels = m->audio_channels; out->freq = m->audio_rate;
        out->playms = frame_time_ms(m, f, m->audio_stream);
        if (m->audio_tail) m->audio_tail->next = out; else m->audio_head = out;
        m->audio_tail = out; ++m->audio_count;
    }
    return true;
}

bool media_receive(Media* m, AVCodecContext* codec, bool video) {
    for (;;) {
        int ret = avcodec_receive_frame(codec, m->frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return true;
        if (ret < 0) return false;
        bool ok = media_queue_frame(m, m->frame, video);
        av_frame_unref(m->frame);
        if (!ok) return false;
    }
}

// Decodes ahead in the demuxer. `audio` says which stream the caller is waiting
// for, and it decides when to stop:
//
//   audio - stop as soon as enough packets are queued, and never spend the
//           pass decoding video the picture path has not asked for: a video
//           packet read on the way is kept in m->pend and decoded by the
//           video pass. The audio queue is refilled from the delivery loop
//           between two samples, and a pass that decodes 720p frames instead
//           holds the voice dry for as long as the decode takes - which is
//           the crackle. A full picture queue may not block this pass either,
//           which is how the sound stopped arriving altogether while the
//           picture was ahead: the stash is emptied from the front instead.
//   video - fill the video prefetch, ignoring the audio depth.
//
// Packets are decoded oldest first whatever the mode: an audio pass that reads a
// picture packet keeps it in m->pend and the picture path decodes the stash
// before reading anything newer. A packet is never dropped - the demuxer cannot
// give one back, and a missing reference frame corrupts the picture until the
// next keyframe - so a full stash is emptied from the front rather than
// overrun.
void media_decode_packet(Media* m, AVPacket* pkt, bool video) {
    AVCodecContext* decoder = video ? m->video :
        pkt->stream_index == m->audio_stream ? m->audio : nullptr;
    if (!decoder)
        return;
    if (video && !m->video_packet_logged) {
        m->video_packet_logged = true;
        LOG_DEBUG("wmvcore: decoding first video packet (stream %d, %d bytes, pts %lld)",
                 pkt->stream_index, pkt->size, (long long)pkt->pts);
    }
    int ret = avcodec_send_packet(decoder, pkt);
    if (ret == AVERROR(EAGAIN) && media_receive(m, decoder, video))
        ret = avcodec_send_packet(decoder, pkt);
    if (ret < 0 || !media_receive(m, decoder, video)) {
        LOG_WARN("wmvcore: FFmpeg decoding failed (%d)", ret);
        m->failed = m->drained = true;
    }
}

void media_pump(Media* m, bool audio) {
    if (!m->format || m->drained || (audio && m->audio_count >= 256)) return;
    int video_done = 0;   // picture packets decoded this pass
    int made_room = 0;    // ... of which only freeing stash slots
    for (int i = 0; i < 64; ++i) {
        if (audio) {
            if (m->audio_count >= MEDIA_AUDIO_AHEAD) return;
            // Make room *before* reading: a packet read with nowhere to go is a
            // packet thrown away, and one missing video packet is not one
            // missing frame but a decoder left holding the wrong references -
            // the picture then smears until the next keyframe. The stash is
            // emptied from the front, so the frames still come out in order.
            while (m->pend_count >= MEDIA_PENDING_PACKETS) {
                if (made_room >= MEDIA_VIDEO_BUDGET_AUDIO) return;
                AVPacket* old = media_pend_pop(m);
                ++made_room;
                media_decode_packet(m, old, true);
                av_packet_free(&old);
                if (m->drained) return;
            }
        } else if (video_done >= MEDIA_VIDEO_BUDGET ||
                   (m->pend_count == 0 && m->video_count >= MEDIA_BUFFER_FRAMES)) {
            return;
        }
        // Packets an audio pass kept back are decoded here, in the order the
        // container interleaved them, so the picture does not lose frames.
        AVPacket* pkt;
        if (!audio && m->pend_count) {
            pkt = media_pend_pop(m);
        } else {
            int ret = av_read_frame(m->format, m->packet);
            if (ret < 0) {
                m->eof = true;
                if (ret != AVERROR_EOF) m->failed = true;
                // Frames still stashed are older than the ones the flush below
                // would produce, and flushing ahead of them would put the tail
                // of the movie out of order. Let the picture path drain them
                // first; it reads to EOF again and flushes there.
                if (audio && m->pend_count && m->want_video)
                    return;
                media_pend_clear(m);
                if (m->video && (avcodec_send_packet(m->video, nullptr) < 0 || !media_receive(m, m->video, true))) m->failed = true;
                if (m->audio && (avcodec_send_packet(m->audio, nullptr) < 0 || !media_receive(m, m->audio, false))) m->failed = true;
                m->drained = true; return;
            }
            pkt = m->packet;
        }
        bool video = pkt->stream_index == m->video_stream;
        // Picture the application is not showing is not kept either: nothing
        // would drain the stash, and a full one costs the sound a decode per
        // pass for frames nobody sees. Nothing is watching, so nothing breaks.
        if (audio && video && !m->want_video) {
            if (pkt == m->packet) av_packet_unref(m->packet); else av_packet_free(&pkt);
            continue;
        }
        // Order matters: a packet decoded here would come out ahead of the
        // older ones still in the stash, so the audio path never decodes video
        // except to free a slot above.
        if (audio && video) {
            m->pend[m->pend_count] = pkt == m->packet ? av_packet_clone(pkt) : pkt;
            if (m->pend[m->pend_count]) {
                ++m->pend_count;
                if (pkt == m->packet) av_packet_unref(m->packet);
                continue;
            }
        }
        if (video)
            ++video_done;
        media_decode_packet(m, pkt, video);
        if (pkt == m->packet) av_packet_unref(m->packet); else av_packet_free(&pkt);
        // Keep a few packets of audio decoded ahead of the delivery thread: one
        // sample per presented frame is only possible if a sample is already
        // assembled when the frame asks for it, and a sample cannot exist before
        // its packets are decoded. Stopping at the first packet made every
        // sample wait for the decoder, which is heard as crackle at the joins
        // and as the sound trailing the picture.
        if (m->drained)
            return;
    }
}

bool media_start_common(Media* m, const char* path, u32 seek_ms) {
    HostCallFp fp;
    m->format = avformat_alloc_context();
    if (!m->format) return false;
    if (m->mem) {
        m->mem_pos = 0;
        u8* buffer = (u8*)av_malloc(32768);
        if (!buffer) { media_stop(m); return false; }
        m->io = avio_alloc_context(buffer, 32768, 0, m, mem_io_read, nullptr, mem_io_seek);
        if (!m->io) { av_free(buffer); media_stop(m); return false; }
        m->format->pb = m->io;
        m->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    }
    if (avformat_open_input(&m->format, m->mem ? nullptr : path, nullptr, nullptr) < 0 ||
        avformat_find_stream_info(m->format, nullptr) < 0) { media_stop(m); return false; }
    m->video_stream = av_find_best_stream(m->format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    m->audio_stream = av_find_best_stream(m->format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    m->video = media_codec(m->format, m->video_stream);
    m->audio = media_codec(m->format, m->audio_stream);
    if (m->video && m->video->width > 0 && m->video->height > 0 &&
        m->video->width <= 8192 && m->video->height <= 8192) {
        m->width = m->video->width;
        m->height = m->video->height;
        m->has_video = true;
        AVRational rate =
            av_guess_frame_rate(m->format, m->format->streams[m->video_stream], nullptr);
        m->fps = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 30.0;
    } else {
        avcodec_free_context(&m->video);
    }
    if (m->audio && m->audio->sample_rate > 0 && m->audio->ch_layout.nb_channels > 0 &&
        m->audio->ch_layout.nb_channels <= 32) {
        m->has_audio = true;
        m->audio_channels = m->audio->ch_layout.nb_channels;
        m->audio_rate = m->audio->sample_rate;
    } else {
        avcodec_free_context(&m->audio);
    }
    if (!m->has_video && !m->has_audio) {
        media_stop(m);
        return false;
    }
    m->want_video = m->has_video;
    m->want_audio = m->has_audio;
    m->seek_ms = seek_ms;
    m->duration_ms = m->format->duration > 0 ? (u32)(m->format->duration / 1000) : 0;
    m->frame = av_frame_alloc(); m->packet = av_packet_alloc();
    if (!m->frame || !m->packet) { media_stop(m); return false; }
    i64 seek_time = (i64)seek_ms * 1000;
    if (m->format->start_time != AV_NOPTS_VALUE) seek_time += m->format->start_time;
    if (seek_ms && av_seek_frame(m->format, -1, seek_time, AVSEEK_FLAG_BACKWARD) < 0) {
        media_stop(m); return false;
    }
    return true;
}
bool media_open(Media* m, const char* path) {
    memset(m, 0, sizeof(*m));
    m->yuv = m->default_yuv = video_uses_i420();
    return media_start_common(m, path, 0);
}
bool media_start_memory(Media* m, u8* data, size_t len, u32 seek_ms) {
    m->yuv = m->default_yuv = video_uses_i420();
    m->mem = data; m->mem_len = len;
    if (media_start_common(m, nullptr, seek_ms)) return true;
    media_close(m); return false;
}
bool media_restart(Media* m, const char* path, u32 seek_ms) {
    media_stop(m); return media_start_common(m, m->mem ? nullptr : path, seek_ms);
}
const VideoFrame* media_next_video(Media* m) {
    if (!m->video_head) media_pump(m, false);
    VideoFrame* out = m->video_head;
    if (out) { m->video_head = out->next; if (!m->video_head) m->video_tail = nullptr; --m->video_count; out->next = nullptr; }
    return out;
}
const AudioPacket* media_next_audio(Media* m) {
    if (!m->has_audio) return nullptr;
    if (!m->audio_head) media_pump(m, true);
    AudioPacket* out = m->audio_head;
    if (out) { m->audio_head = out->next; if (!m->audio_head) m->audio_tail = nullptr; --m->audio_count; out->next = nullptr; m->audio_taken_ms = out->playms; }
    return out;
}
bool media_finished(Media* m) { return m->drained && !m->video_head && !m->audio_head; }

extern void* g_sample_vtbl_[8];

// ---------------------------------------------------------------------------
// INSSBuffer
// ---------------------------------------------------------------------------

struct Reader;

// Sample kinds, as far as presentation tracking is concerned.
enum { SAMPLE_KIND_VIDEO = 0, SAMPLE_KIND_AUDIO = 1 };

void reader_note_presented(Reader* r, u32 kind, u32 duration_us);
u32 audio_sample_us(Reader* r);
u32 reader_release(Reader* r);
void callback_advanced_forget(Reader* r, bool release);

// A real WMF INSSBuffer is a sizeable COM object, not just (vtable, data,
// length). The engine's OnSample stamps the sample time and duration into
// dwords 6..9 of the buffer object it receives (CWMFDecoder::OnSample does
// `buffer[6] = time; buffer[7] = time_hi; buffer[8] = dur; buffer[9] = dur_hi`)
// and reads them back when the frame is consumed, so those slots must exist
// inside the object. With a smaller object those writes land in the host
// allocator's chunk metadata and corrupt the heap.
struct SampleBuffer {
    void** vtbl;
    u32 refs;
    u8* data;
    u32 length;
    u32 capacity;
    u32 engine_slots[11]; // dwords 5..15: per-sample state owned by the caller
    // Delivery bookkeeping, past the part the engine is allowed to touch.
    Reader* owner;
    u32 kind;
    u32 presented;
    u32 duration_us;
};
static_assert(sizeof(SampleBuffer) == 80, "WMF sample buffer object size");

SampleBuffer* sample_buffer_create(u32 size) {
    SampleBuffer* s = (SampleBuffer*)calloc(1, sizeof(SampleBuffer));
    if (!s)
        return nullptr;
    s->data = (u8*)malloc(size ? size : 1);
    if (!s->data) {
        free(s);
        return nullptr;
    }
    s->vtbl = g_sample_vtbl_;
    s->refs = 1;
    s->length = size;
    s->capacity = size ? size : 1;
    return s;
}

// The engine reads a sample's payload only when it presents it:
// CWMFDecoder::SubmitVideo and ::SubmitAudio call GetBufferAndLength right
// before handing the data to the renderer or to XAudio2. Counting that call is
// the only way to see how fast the engine actually consumes samples, which is
// what the audio sample length has to match.
void sample_mark_presented(SampleBuffer* s) {
    if (!s->owner)
        return;
    if (__atomic_exchange_n(&s->presented, 1u, __ATOMIC_RELAXED))
        return;
    reader_note_presented(s->owner, s->kind, s->duration_us);
}

// The engine releases a sample as soon as the voice reports its buffer as
// played, while FAudio is still reading that PCM from the audio thread until
// the mix callback that consumed it returns. Freeing the block on that release
// can hand the mixer memory it is still walking, so released PCM goes through a
// small rotating quarantine and is freed a few samples later instead.
constexpr u32 AUDIO_RELEASE_GRAVE = 32;
void* g_audio_grave[AUDIO_RELEASE_GRAVE];
u32 g_audio_grave_next;

void audio_grave_put(void* data) {
    if (!data)
        return;
    u32 slot = __atomic_fetch_add(&g_audio_grave_next, 1u, __ATOMIC_RELAXED) %
               AUDIO_RELEASE_GRAVE;
    void* old = __atomic_exchange_n(&g_audio_grave[slot], data, __ATOMIC_ACQ_REL);
    free(old);
}

i32 MEW4GAPI sample_QueryInterface(SampleBuffer* s, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_INSSBuffer_) || guid_eq(iid, &IID_IUnknown_)) {
        *out = s;
        __atomic_add_fetch(&s->refs, 1u, __ATOMIC_RELAXED);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

u32 MEW4GAPI sample_AddRef(SampleBuffer* s) {
    return __atomic_add_fetch(&s->refs, 1u, __ATOMIC_RELAXED);
}

u32 MEW4GAPI sample_Release(SampleBuffer* s) {
    u32 refs = __atomic_sub_fetch(&s->refs, 1u, __ATOMIC_ACQ_REL);
    if (!refs) {
        // The engine keeps delivered samples in its own pool, so a sample can
        // outlive the reader; the reference taken when it was created keeps the
        // reader (and the pacing counters read from GetBuffer) alive until then.
        Reader* owner = s->owner;
        // Released without ever having been read: the engine dropped it instead
        // of submitting it to the voice.
        if (s->kind == SAMPLE_KIND_AUDIO)
            audio_grave_put(s->data);
        else
            free(s->data);
        free(s);
        if (owner)
            reader_release(owner);
    }
    return refs;
}

i32 MEW4GAPI sample_GetLength(SampleBuffer* s, u32* len) {
    if (!len)
        return E_POINTER_;
    *len = s->length;
    return S_OK_;
}

i32 MEW4GAPI sample_SetLength(SampleBuffer* s, u32 len) {
    if (len > s->capacity) {
        u8* data = (u8*)realloc(s->data, len);
        if (!data)
            return E_OUTOFMEMORY_;
        s->data = data;
        s->capacity = len;
    }
    s->length = len;
    return S_OK_;
}

i32 MEW4GAPI sample_GetMaxLength(SampleBuffer* s, u32* len) {
    if (!len)
        return E_POINTER_;
    *len = s->capacity;
    return S_OK_;
}

i32 MEW4GAPI sample_GetBuffer(SampleBuffer* s, u8** data) {
    if (!data)
        return E_POINTER_;
    *data = s->data;
    sample_mark_presented(s);
    return S_OK_;
}

i32 MEW4GAPI sample_GetBufferAndLength(SampleBuffer* s, u8** data, u32* len) {
    if (!data || !len)
        return E_POINTER_;
    *data = s->data;
    *len = s->length;
    sample_mark_presented(s);
    return S_OK_;
}

extern void* g_props_vtbl_[8];

// ---------------------------------------------------------------------------
// Media type descriptions (IWMOutputMediaProps)
// ---------------------------------------------------------------------------

struct WM_MEDIA_TYPE {
    GUID majortype;
    GUID subtype;
    i32 bFixedSizeSamples;
    i32 bTemporalCompression;
    u32 lSampleSize;
    GUID formattype;
    void* pUnk;
    u32 cbFormat;
    u8* pbFormat;
};

struct PACKED WaveFormatEx {
    u16 wFormatTag;
    u16 nChannels;
    u32 nSamplesPerSec;
    u32 nAvgBytesPerSec;
    u16 nBlockAlign;
    u16 wBitsPerSample;
    u16 cbSize;
};

// FORMAT_VideoInfo carries a VIDEOINFOHEADER, not a bare BITMAPINFOHEADER: the
// engine copies sizeof(VIDEOINFOHEADER) bytes out of pbFormat and reads
// biWidth/biHeight from the trailing BITMAPINFOHEADER at +0x30 (FUN_00719920).
struct VideoInfoHeaderBlob {
    i32 rcSource[4];
    i32 rcTarget[4];
    u32 dwBitRate;
    u32 dwBitErrorRate;
    i64 AvgTimePerFrame; // 100ns units
    BITMAPINFOHEADER bmiHeader;
};
static_assert(sizeof(VideoInfoHeaderBlob) == 88, "VIDEOINFOHEADER is 88 bytes");

struct MediaTypeBlob {
    GUID majortype;
    GUID subtype;
    GUID formattype;
    i32 fixed_size;
    i32 temporal;
    u32 sample_size;
    u32 cb_format;
    u8 format[128];
};

struct MediaProps {
    void** vtbl;
    u32 refs;
    MediaTypeBlob type;
};

// The selected subtype determines the frame layout returned to the guest.
void props_set_video(MediaProps* p, u32 width, u32 height, bool yuv) {
    memset(&p->type, 0, sizeof(p->type));
    p->type.majortype = WMMEDIATYPE_Video_;
    p->type.subtype = yuv ? WMMEDIASUBTYPE_I420_ : WMMEDIASUBTYPE_RGB32_;
    p->type.formattype = WMFORMAT_VideoInfo_;
    p->type.fixed_size = 1;
    p->type.temporal = 0;
    p->type.sample_size = yuv ? width * height + ((width + 1) / 2) * ((height + 1) / 2) * 2
                              : width * height * 4;
    p->type.cb_format = sizeof(VideoInfoHeaderBlob);
    VideoInfoHeaderBlob vih;
    memset(&vih, 0, sizeof(vih));
    vih.rcSource[2] = (i32)width;
    vih.rcSource[3] = (i32)height;
    vih.rcTarget[2] = (i32)width;
    vih.rcTarget[3] = (i32)height;
    vih.dwBitRate = p->type.sample_size * 8 * 30;
    vih.AvgTimePerFrame = 10000000 / 30;
    vih.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    vih.bmiHeader.biWidth = (i32)width;
    vih.bmiHeader.biHeight = (i32)height; // top row first for I420, bottom-up for BGRA
    vih.bmiHeader.biPlanes = 1;
    vih.bmiHeader.biBitCount = yuv ? 12 : 32;
    vih.bmiHeader.biCompression = yuv ? 0x30323449 : 0; // 'I420' / BI_RGB (BGRA)
    vih.bmiHeader.biSizeImage = p->type.sample_size;
    memcpy(p->type.format, &vih, sizeof(vih));
}

void props_set_audio(MediaProps* p, int channels, int rate) {
    memset(&p->type, 0, sizeof(p->type));
    p->type.majortype = WMMEDIATYPE_Audio_;
    p->type.subtype = WMMEDIASUBTYPE_PCM_;
    p->type.formattype = WMFORMAT_WaveFormatEx_;
    p->type.fixed_size = 1;
    p->type.temporal = 0;
    WaveFormatEx wfx;
    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag = 1; // WAVE_FORMAT_PCM
    wfx.nChannels = (u16)channels;
    wfx.nSamplesPerSec = (u32)rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (u16)(channels * 2);
    wfx.nAvgBytesPerSec = (u32)rate * channels * 2;
    wfx.cbSize = 0;
    p->type.sample_size = wfx.nBlockAlign;
    p->type.cb_format = sizeof(WaveFormatEx);
    memcpy(p->type.format, &wfx, sizeof(wfx));
}

bool props_video_format(const MediaProps* props, const Media* media, bool* yuv) {
    if (!guid_eq(&props->type.majortype, &WMMEDIATYPE_Video_) ||
        !guid_eq(&props->type.formattype, &WMFORMAT_VideoInfo_) ||
        props->type.cb_format < sizeof(VideoInfoHeaderBlob))
        return false;
    if (guid_eq(&props->type.subtype, &WMMEDIASUBTYPE_I420_))
        *yuv = true;
    else if (guid_eq(&props->type.subtype, &WMMEDIASUBTYPE_RGB32_))
        *yuv = false;
    else
        return false;
    VideoInfoHeaderBlob vih;
    memcpy(&vih, props->type.format, sizeof(vih));
    u32 size = *yuv ? media->width * media->height +
                          ((media->width + 1) / 2) * ((media->height + 1) / 2) * 2
                    : media->width * media->height * 4;
    return vih.bmiHeader.biSize == sizeof(BITMAPINFOHEADER) &&
           vih.bmiHeader.biWidth == (i32)media->width &&
           vih.bmiHeader.biHeight == (i32)media->height &&
           vih.bmiHeader.biPlanes == 1 && vih.bmiHeader.biBitCount == (*yuv ? 12 : 32) &&
           vih.bmiHeader.biCompression == (*yuv ? 0x30323449u : 0u) &&
           vih.bmiHeader.biSizeImage == size && props->type.sample_size == size;
}

MediaProps* props_create(void) {
    MediaProps* p = (MediaProps*)calloc(1, sizeof(MediaProps));
    if (p) {
        p->vtbl = g_props_vtbl_;
        p->refs = 1;
    }
    return p;
}

i32 MEW4GAPI props_QueryInterface(MediaProps* p, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IWMOutputMediaProps_) || guid_eq(iid, &IID_IWMMediaProps_) ||
        guid_eq(iid, &IID_IUnknown_)) {
        *out = p;
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

u32 MEW4GAPI props_AddRef(MediaProps* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}

u32 MEW4GAPI props_Release(MediaProps* p) {
    u32 refs = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs)
        free(p);
    return refs;
}

i32 MEW4GAPI props_GetType(MediaProps* p, GUID* type) {
    if (!type)
        return E_POINTER_;
    *type = p->type.majortype;
    return S_OK_;
}

i32 MEW4GAPI props_GetMediaType(MediaProps* p, WM_MEDIA_TYPE* mt, u32* size) {
    if (!size)
        return E_POINTER_;
    u32 needed = (u32)sizeof(WM_MEDIA_TYPE) + p->type.cb_format;
    if (!mt) {
        *size = needed;
        return S_OK_;
    }
    if (*size < needed) {
        *size = needed;
        return E_INVALIDARG_;
    }
    memset(mt, 0, sizeof(WM_MEDIA_TYPE));
    mt->majortype = p->type.majortype;
    mt->subtype = p->type.subtype;
    mt->bFixedSizeSamples = p->type.fixed_size;
    mt->bTemporalCompression = p->type.temporal;
    mt->lSampleSize = p->type.sample_size;
    mt->formattype = p->type.formattype;
    mt->pUnk = nullptr;
    mt->cbFormat = p->type.cb_format;
    mt->pbFormat = (u8*)mt + sizeof(WM_MEDIA_TYPE);
    memcpy(mt->pbFormat, p->type.format, p->type.cb_format);
    *size = needed;
    if (mt->majortype.Data1 == WMMEDIATYPE_Video_.Data1) {
        // The engine takes its frame layout and buffer size from this, so log the
        // exact values it reads once per reader.
        const VideoInfoHeaderBlob* vih = (const VideoInfoHeaderBlob*)mt->pbFormat;
        static bool logged;
        if (!logged) {
            logged = true;
            LOG_DEBUG("wmvcore: video media type '%s' format %08x, %ux%u, sample %u bytes",
                     subtype_tag(&mt->subtype), (u32)mt->formattype.Data1,
                     vih->bmiHeader.biWidth, vih->bmiHeader.biHeight, mt->lSampleSize);
        }
    }
    return S_OK_;
}

i32 MEW4GAPI props_SetMediaType(MediaProps* p, const WM_MEDIA_TYPE* mt) {
    if (!mt)
        return E_POINTER_;
    if (mt->cbFormat > sizeof(p->type.format) || (mt->cbFormat && !mt->pbFormat))
        return E_INVALIDARG_;
    p->type.majortype = mt->majortype;
    p->type.subtype = mt->subtype;
    p->type.formattype = mt->formattype;
    p->type.fixed_size = mt->bFixedSizeSamples;
    p->type.temporal = mt->bTemporalCompression;
    p->type.sample_size = mt->lSampleSize;
    p->type.cb_format = mt->cbFormat;
    if (mt->cbFormat)
        memcpy(p->type.format, mt->pbFormat, mt->cbFormat);
    return S_OK_;
}

i32 MEW4GAPI props_GetStreamGroupName(MediaProps*, u16* name, u16* len) {
    if (len)
        *len = 0;
    if (name)
        name[0] = 0;
    return S_OK_;
}

i32 MEW4GAPI props_GetConnectionName(MediaProps*, u16* name, u16* len) {
    if (len)
        *len = 0;
    if (name)
        name[0] = 0;
    return S_OK_;
}


// ---------------------------------------------------------------------------
// Reader object
// ---------------------------------------------------------------------------

struct Reader;

struct InterfaceView {
    void** vtbl;
    Reader* reader;
};

struct AdvancedView {
    void** vtbl;
    Reader* reader;
};

struct Advanced2View {
    void** vtbl;
    Reader* reader;
};

struct HeaderInfoView {
    void** vtbl;
    Reader* reader;
};

struct HeaderInfo2View {
    void** vtbl;
    Reader* reader;
};

struct HeaderInfo3View {
    void** vtbl;
    Reader* reader;
};

struct Reader {
    void** vtbl;
    u32 refs;

    mew4g_mutex_t lock;
    mew4g_cond_t cond;

    Media media;
    char path[1024];
    bool opened;
    bool media_ok;

    u32 video_out;
    u32 audio_out;
    bool video_on;
    bool audio_on;

    bool user_clock;
    bool clock_set;
    u64 clock_ms;
    bool manual_selection;
    bool receive_selection;
    bool allocate_output[2];
    bool allocate_stream[2];
    // IWMReaderCallbackAdvanced of the engine's callback object, looked for once
    // per reader. Its movie decoder draws the picture only from buffers it
    // allocated itself, so the reader has to fill those (see engine_output_buffer).
    void* callback_advanced;
    bool callback_advanced_asked;
    // When the pool last refused a buffer; the refusal repeats every few ms and
    // is only worth one line per second.
    u64 engine_pool_log_us;
    // Once, the engine's negotiated video format as it stores it.
    bool engine_format_logged;
    bool receive_stream_samples[2];
    i32 stream_selection[2];

    u32 play_mode;

    void* callback;
    void* context;

    bool playing;
    bool paused;
    bool stop;
    bool eof_sent;
    u32 gen;
    u64 start_ms;
    u64 end_ms;
    float rate;
    u64 start_wall_us;
    u64 paused_at_us;
    bool worker_started;
    // Set while a delivery thread exists. The thread cannot be joined once it
    // detached itself (a guest callback stopped the reader), so teardown waits
    // on this instead of assuming the thread is gone.
    bool worker_live;
    GuestThread worker;
    bool self_free;

    const VideoFrame* cur_video;
    const AudioPacket* cur_audio;
    u32 cur_audio_ms;
    // End of the last decoded audio packet, in 100ns units. Continue from it
    // when PTS is absent, repeated, or differs only by millisecond rounding.
    u64 audio_next_100ns;
    // End timestamp of the last sample handed to the guest. Used by the
    // delivery thread to keep audio from running ahead of the movie clock.
    u64 audio_delivered_end_100ns;

    // PCM of the sample currently being assembled (see deliver_audio_packet).
    u8* audio_pending;
    u32 audio_pending_len;
    u32 audio_pending_cap;
    // Start of that PCM on the audio timeline, in 100ns units. Whole
    // milliseconds are not enough: a 33.33 ms sample is 1470 frames and
    // 1470 * 1000 / 44100 truncates to 33 ms, so a timeline advanced in
    // milliseconds runs 1% slow - a growing error against the packet
    // timestamps it is compared with and against the durations handed over
    // with each sample.
    u64 audio_pending_start_100ns;
    u32 audio_pending_rate;
    u32 audio_pending_channels;
    // De-click state across start/seek, lag skips, and PTS gaps.
    static constexpr u32 kMaxDeclickChannels = 8;
    i16 audio_last_frame[kMaxDeclickChannels];
    bool audio_have_last_frame;
    bool audio_need_fade_in;

    // Presentation pacing, measured from the samples the engine presents (all
    // of them arrive on the guest's movie thread, so no locking is needed).
    u64 present_last_us;
    u32 present_interval_us;

    // Audio handshake with the engine: samples handed over, and samples it has
    // taken (GetBufferAndLength) - the latter is the moment the sample is
    // submitted to XAudio2.
    u32 audio_delivered;
    u32 audio_consumed;
    u64 audio_consumed_us;
    // Interval at which the engine actually takes an audio sample, smoothed.
    // The sample length follows this: it is the rate audio has to be supplied at.
    u32 audio_take_us;
    // Voice buffering. Every take submits one sample to XAudio2 and the voice
    // plays PCM at realtime, so the difference between the total sample length
    // taken and the wall clock since the first take is what the voice still has
    // to play: positive means it is buffered, zero or negative means it ran dry
    // (audible as crackle). audio_servo_us is that error folded back into the
    // next sample length.
    u32 audio_supply_us;
    u32 audio_supply_from_ms;
    i32 audio_servo_us;

    // What one round of picture work cost the delivery thread last time,
    // smoothed. A 720p decode is the only thing here that can hold the sound
    // back, so the cushion of samples banked in the engine has to cover it
    // before the picture is allowed to run (see reader_worker).
    u32 video_cost_us;
    u64 video_work_us;

    // Samples handed over but not yet taken by the engine: this is the latency
    // between what it plays and what it shows, so the pacing line reports both.
    u32 video_delivered;
    u32 video_consumed;
    // Set once the "handed over but never read" warning was logged.
    bool video_stall_logged;

    AdvancedView advanced;
    Advanced2View advanced2;
    HeaderInfoView header;
    HeaderInfo2View header2;
    HeaderInfo3View header3;
};

// The guest may release the reader from a delivery callback while another
// thread adds a reference, so the count is atomic.
u32 reader_addref(Reader* r) {
    return __atomic_add_fetch(&r->refs, 1u, __ATOMIC_RELAXED);
}

i32 reader_qi(Reader* r, const GUID* iid, void** out);

typedef i32(MEW4GAPI* WmOnStatus)(void*, u32, i32, u32, void*, void*);
typedef i32(MEW4GAPI* WmOnSample)(void*, u32, u64, u64, u32, void*, void*);
// IWMReaderCallbackAdvanced::AllocateForOutput and the INSSBuffer methods the
// reader calls on the buffer it returns. This build of the movie decoder takes
// five arguments, the trailing flag/context pair included.
typedef i32(MEW4GAPI* WmQueryInterface)(void*, const GUID*, void**);
typedef u32(MEW4GAPI* WmAddRef)(void*);
typedef u32(MEW4GAPI* WmRelease)(void*);

// The reader keeps the caller's callback alive for as long as it can invoke
// OnStatus/OnSample, instead of trusting the guest to outlive the reader.
static void reader_callback_addref(void* callback) {
    if (!callback)
        return;
    void** vt = *(void***)callback;
    if (vt && vt[1]) {
        GuestCallFp fp;
        ((WmAddRef)vt[1])(callback);
    }
}

static void reader_callback_release(void* callback) {
    if (!callback)
        return;
    void** vt = *(void***)callback;
    if (vt && vt[2]) {
        GuestCallFp fp;
        ((WmRelease)vt[2])(callback);
    }
}
typedef i32(MEW4GAPI* WmAllocateForOutput)(void*, u32, u32, void**, u32, void*);
typedef i32(MEW4GAPI* WmBufferGetBuffer)(void*, u8**);
typedef i32(MEW4GAPI* WmBufferGetMaxLength)(void*, u32*);
typedef i32(MEW4GAPI* WmBufferSetLength)(void*, u32);
void reader_status(Reader* r, u32 status, i32 hr) {
    void* callback;
    void* context;
    mew4g_mutex_lock(&r->lock);
    callback = r->callback;
    context = r->context;
    mew4g_mutex_unlock(&r->lock);
    if (!callback)
        return;
    void** vt = *(void***)callback;
    if (!vt || !vt[3])
        return;
    GuestCallFp fp;
    ((WmOnStatus)vt[3])(callback, status, hr, 0, nullptr, context);
}

// Called from the guest thread when the engine consumes a sample. The video
// interval is the period at which frames reach the screen; the audio interval is
// how fast the engine takes samples, which is *not* the same thing - it calls
// CWMFDecoder::Frame, and with it SubmitAudio, more often than it presents a
// frame, so the two have to be measured separately.
void reader_note_presented(Reader* r, u32 kind, u32 duration_us) {
    u64 now = now_us();
    if (kind != SAMPLE_KIND_VIDEO) {
        u64 prev_consumed = r->audio_consumed_us;
        r->audio_consumed_us = now;
        // Keep the voice fed ahead of the clock it plays at. The engine submits
        // one sample per frame, so the level only exists if the samples are
        // slightly longer than the take interval; sizing them from the interval
        // alone leaves the level at whatever rounding error accumulated, and a
        // level of zero is a voice that runs dry between frames.
        u32 now_ms = (u32)(now / 1000ull);
        if (!r->audio_supply_from_ms) {
            r->audio_supply_from_ms = now_ms;
            r->audio_supply_us = duration_us;
            __atomic_store_n(&r->audio_servo_us, 0, __ATOMIC_RELAXED);
        } else {
            u32 dur = duration_us;
            r->audio_supply_us += dur;
            // Both sides of the subtraction are microseconds and both wrap at
            // the same point, so the difference stays right without a 64-bit
            // read shared between two threads.
            u32 elapsed_us = (u32)(now_ms - r->audio_supply_from_ms) * 1000u;
            i32 level = (i32)(r->audio_supply_us - elapsed_us);
            if (level < -300000) {
                // Nothing was playing for a third of a second (pause, seek, the
                // engine stopping the voice): that is not a level to correct,
                // it is a new timeline. Start measuring again from here instead
                // of asking for a quarter second of audio at once.
                r->audio_supply_from_ms = now_ms;
                r->audio_supply_us = dur;
                __atomic_store_n(&r->audio_servo_us, 0, __ATOMIC_RELAXED);
            } else {
                u32 take_us = __atomic_load_n(&r->audio_take_us, __ATOMIC_RELAXED);
                // An eighth of the error per sample, and never more than a
                // quarter of a take: the level is measured on the takes, which
                // run a few samples behind the lengths being chosen, so a
                // faster loop would overshoot and swing the sample length - a
                // wobble in the sound, which is worse than the crackle. An
                // eighth is still far more than the drift it has to cancel and
                // fills the cushion in a quarter of a second.
                i32 cap = (i32)((take_us ? take_us : 33000u) / 4u);
                i32 step = (i32)(((i64)AUDIO_VOICE_TARGET_US - (i64)level) / 8);
                if (step > cap)
                    step = cap;
                if (step < -cap)
                    step = -cap;
                __atomic_store_n(&r->audio_servo_us, step, __ATOMIC_RELAXED);
            }
        }
        if (prev_consumed) {
            u64 dt = now - prev_consumed;
            // Ignore short glitches; what is wanted is the interval the engine
            // settles into, which is the length one sample has to cover. The
            // upper bound is deliberately generous: when the guest stalls for a
            // quarter of a second (level loading while the intro plays) that is
            // the interval a sample has to cover, and ignoring it left the
            // samples at a frame long while takes were ten times apart, i.e.
            // with the sound advancing at a third of realtime.
            if (dt >= 4000 && dt <= 1000000) {
                // Fall fast, rise slowly: a take interval shorter than the
                // estimate means the reader is keeping up and the samples have
                // to shrink with it, while a longer one is often a one-off
                // stall. Staying at a long sample length after the reader has
                // caught up keeps the sound that far behind the picture.
                u32 old = __atomic_load_n(&r->audio_take_us, __ATOMIC_RELAXED);
                u32 next = old ? (dt < (u64)old ? (old + 3u * (u32)dt) / 4u
                                               : (old * 3u + (u32)dt) / 4u)
                               : (u32)dt;
                if (old) {
                    // Grow by at most one frame period per take. A take that was
                    // late because the engine had nothing to take says nothing
                    // about the rate, and a sample that jumps to cover it hands
                    // over seconds of audio at once, which the voice can only
                    // play at realtime - that is a permanent lip-sync error.
                    u32 frame_us = __atomic_load_n(&r->present_interval_us, __ATOMIC_RELAXED);
                    if (!frame_us)
                        frame_us = 33000u;
                    if (next > old + frame_us)
                        next = old + frame_us;
                }
                __atomic_store_n(&r->audio_take_us, next, __ATOMIC_RELAXED);
            }
        }
        __atomic_add_fetch(&r->audio_consumed, 1u, __ATOMIC_RELAXED);
        mew4g_mutex_lock(&r->lock);
        mew4g_cond_broadcast(&r->cond);
        mew4g_mutex_unlock(&r->lock);
        return;
    }
    if (!__atomic_load_n(&r->video_consumed, __ATOMIC_RELAXED))
        LOG_DEBUG("wmvcore: engine read its first video sample");
    __atomic_add_fetch(&r->video_consumed, 1u, __ATOMIC_RELAXED);
    u64 prev = r->present_last_us;
    r->present_last_us = now;
    if (!prev)
        return;
    u64 dt = now - prev;
    // Ignore seeks, pauses and one-off stalls when retuning the sample length.
    if (dt < 4000 || dt > 250000)
        return;
    u32 old = __atomic_load_n(&r->present_interval_us, __ATOMIC_RELAXED);
    u32 next = old ? (old * 3u + (u32)dt) / 4u : (u32)dt;
    __atomic_store_n(&r->present_interval_us, next, __ATOMIC_RELAXED);
}

void reader_sample(Reader* r, u32 output, u64 time, u64 duration, u32 flags,
                   SampleBuffer* buffer) {
    void* callback;
    void* context;
    mew4g_mutex_lock(&r->lock);
    callback = r->callback;
    context = r->context;
    mew4g_mutex_unlock(&r->lock);
    if (!callback) {
        sample_Release(buffer);
        return;
    }
    void** vt = *(void***)callback;
    if (!vt || !vt[4]) {
        sample_Release(buffer);
        return;
    }
    {
        GuestCallFp fp;
        ((WmOnSample)vt[4])(callback, output, time, duration, flags, buffer, context);
    }
    sample_Release(buffer);
}

// Discards the half-built audio sample. Called when the timeline it belongs to
// is torn down (stop, close, restart, seek) so its stale timestamp is not
// delivered later.
void reader_clear_audio(Reader* r) {
    r->audio_pending_len = 0;
    r->audio_pending_start_100ns = 0;
    r->audio_pending_rate = 0;
    r->audio_pending_channels = 0;
}

// Drops up to `ms` of the oldest PCM that has been decoded and not handed over
// yet, and reports how much went. This is how the sound catches up with the
// picture: the samples in that buffer are the ones that play next, so taking the
// excess out of them moves the sound forward by exactly the excess and nothing
// else. Dropping a whole packet instead (what this used to do) takes a chunk of
// the movie's audio with it - up to a packet plus a sample, i.e. 80 ms of sound
// replaced by a click, once every second or so.
u32 reader_skip_audio(Reader* r, u32 ms) {
    if (!ms || !r->audio_pending_len || !r->audio_pending_channels || !r->audio_pending_rate)
        return 0;
    u32 block = r->audio_pending_channels * 2u;
    u64 want = (u64)r->audio_pending_rate * (u64)block * (u64)ms / 1000ull;
    u32 bytes = want < (u64)r->audio_pending_len ? (u32)want : r->audio_pending_len;
    u32 frames = bytes / block;
    if (!frames)
        return 0;
    bytes = frames * block;
    u32 left = r->audio_pending_len - bytes;
    if (left) {
        // Overlap-crossfade the head of the discarded PCM (continuous with the
        // previously emitted sample) into the first frames of the kept PCM so
        // the catch-up splice has no audible step discontinuity.
        u32 left_frames = left / block;
        u32 fade = audio_fade_frames(r->audio_pending_rate,
                                     frames < left_frames ? frames : left_frames);
        i16* old_pcm = (i16*)(void*)r->audio_pending;
        i16* new_pcm = (i16*)(void*)(r->audio_pending + bytes);
        u32 ch = r->audio_pending_channels;
        for (u32 f = 0; f < fade; f++) {
            float w = audio_smoothstep(f, fade);
            float iw = 1.0f - w;
            for (u32 c = 0; c < ch; c++) {
                float v = (float)old_pcm[f * ch + c] * iw +
                          (float)new_pcm[f * ch + c] * w;
                i32 s = (i32)(v >= 0.0f ? v + 0.5f : v - 0.5f);
                if (s > 32767)
                    s = 32767;
                else if (s < -32768)
                    s = -32768;
                new_pcm[f * ch + c] = (i16)s;
            }
        }
        memmove(r->audio_pending, r->audio_pending + bytes, left);
    } else {
        r->audio_need_fade_in = true;
    }
    r->audio_pending_len = left;
    u32 dropped_ms = (u32)((u64)frames * 1000ull / (u64)r->audio_pending_rate);
    r->audio_pending_start_100ns += (u64)frames * 10000000ull / (u64)r->audio_pending_rate;
    if (!left)
        reader_clear_audio(r);
    return dropped_ms;
}

// Length of the PCM waiting to be handed over, in milliseconds.
u32 audio_pending_ms(const Reader* r) {
    if (!r->audio_pending_len || !r->audio_pending_rate || !r->audio_pending_channels)
        return 0;
    u64 frames = (u64)r->audio_pending_len / (u64)(r->audio_pending_channels * 2u);
    return (u32)(frames * 1000ull / (u64)r->audio_pending_rate);
}

void reader_drop_frames(Reader* r) {
    if (r->cur_video) {
        free_video(r->cur_video);
        r->cur_video = nullptr;
    }
    if (r->cur_audio) {
        free_audio(r->cur_audio);
        r->cur_audio = nullptr;
    }
    r->audio_next_100ns = 0;
    r->audio_delivered_end_100ns = 0;
    __atomic_store_n(&r->audio_delivered, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&r->audio_consumed, 0u, __ATOMIC_RELAXED);
    r->audio_consumed_us = 0;
    __atomic_store_n(&r->audio_take_us, 0u, __ATOMIC_RELAXED);
    r->audio_supply_us = 0;
    r->audio_supply_from_ms = 0;
    __atomic_store_n(&r->audio_servo_us, 0, __ATOMIC_RELAXED);
    r->video_cost_us = 0;
    r->video_work_us = 0;
    __atomic_store_n(&r->video_delivered, 0u, __ATOMIC_RELAXED);
    r->video_stall_logged = false;
    __atomic_store_n(&r->video_consumed, 0u, __ATOMIC_RELAXED);
    reader_clear_audio(r);
    memset(r->audio_last_frame, 0, sizeof(r->audio_last_frame));
    r->audio_have_last_frame = false;
    r->audio_need_fade_in = true;
}

// ASF timestamps are in milliseconds, while packet durations need not be whole
// milliseconds. Follow the sample count across rounding jitter or missing PTS;
// preserve a genuine forward discontinuity instead of accumulating that jitter.
u64 audio_packet_time_100ns(Reader* r) {
    u64 t = (u64)r->cur_audio_ms * 10000ull;
    if (r->audio_next_100ns && t <= r->audio_next_100ns + AUDIO_PTS_GAP_100NS)
        t = r->audio_next_100ns;
    return t;
}

// Ends the delivery thread. Safe to call from the delivery thread itself (a
// guest callback may Stop or Start the reader).
void reader_stop_worker(Reader* r) {
    mew4g_mutex_lock(&r->lock);
    r->stop = true;
    r->gen++;
    mew4g_cond_broadcast(&r->cond);
    mew4g_mutex_unlock(&r->lock);
    if (r->worker_started) {
        if (r->worker.id == guest_thread_current_id())
            guest_thread_detach(&r->worker);
        else
            guest_thread_join(&r->worker);
        r->worker_started = false;
    }
    reader_drop_frames(r);
}

void media_free(Media* m) {
    media_close(m);
}

void reader_destroy(Reader* r) {
    void* callback = r->callback;
    r->callback = nullptr;
    mew4g_mutex_lock(&r->lock);
    r->stop = true;
    r->gen++;
    mew4g_cond_broadcast(&r->cond);
    mew4g_mutex_unlock(&r->lock);
    bool self = r->worker.id && r->worker.id == guest_thread_current_id();
    if (r->worker_started) {
        if (self)
            guest_thread_detach(&r->worker);
        else
            guest_thread_join(&r->worker);
        r->worker_started = false;
    }
    if (!self) {
        // A worker that detached itself from a guest callback is still running
        // and still uses the media and the sample buffer below; freeing them
        // under it is what crashed movie playback during teardown.
        mew4g_mutex_lock(&r->lock);
        while (r->worker_live)
            mew4g_cond_wait(&r->cond, &r->lock);
        mew4g_mutex_unlock(&r->lock);
    }
    reader_drop_frames(r);
    free(r->audio_pending);
    media_free(&r->media);
    mew4g_cond_destroy(&r->cond);
    mew4g_mutex_destroy(&r->lock);
    // Releasing the reader without Close used to leak the
    // IWMReaderCallbackAdvanced reference taken when the engine's buffers were
    // first offered.
    callback_advanced_forget(r, true);
    reader_callback_release(callback);
    free(r);
}

u32 reader_release(Reader* r) {
    u32 refs = __atomic_sub_fetch(&r->refs, 1u, __ATOMIC_ACQ_REL);
    if (refs)
        return refs;
    // Released from a delivery callback: the reader is still being used by this
    // thread's own stack, so it cannot be freed here. The worker frees it when
    // it unwinds.
    if (r->worker.id && r->worker.id == guest_thread_current_id()) {
        mew4g_mutex_lock(&r->lock);
        r->self_free = true;
        r->stop = true;
        mew4g_cond_broadcast(&r->cond);
        mew4g_mutex_unlock(&r->lock);
        return 0;
    }
    reader_destroy(r);
    return 0;
}

// ---------------------------------------------------------------------------
// Sample conversion
// ---------------------------------------------------------------------------

// Samples are I420 planes or BGRA with four bytes per pixel, tight rows. The
// engine draws a BGRA sample as a bottom-up DIB (the orientation its own
// BITMAPINFOHEADER describes), so those rows go out in reverse: the last
// decoded row first.
u32 video_frame_size(u32 width, u32 height, bool yuv) {
    if (!yuv)
        return width * height * 4;
    return width * height + ((width + 1) / 2) * ((height + 1) / 2) * 2;
}

// I420 is delivered as the three packed planes sws wrote, top row first.
// BGRA samples are bottom-up because the media type advertises a positive
// biHeight, so their rows are reversed while copying.
bool fill_video_frame(u8* dst, const VideoFrame* f, bool yuv) {
    // A synchronous reader may select a different output after decoding has
    // already queued frames. Convert those frames instead of interpreting
    // their old pixel layout as the newly selected one.
    if (f->yuv != yuv) {
        AVPixelFormat src_fmt = f->yuv ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_BGRA;
        AVPixelFormat dst_fmt = yuv ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_BGRA;
        int size = av_image_get_buffer_size(dst_fmt, f->width, f->height, 1);
        u8* pixels = size > 0 ? (u8*)malloc((size_t)size) : nullptr;
        if (!pixels)
            return false;
        u8* src_data[4] = {};
        u8* dst_data[4] = {};
        int src_lines[4] = {}, dst_lines[4] = {};
        av_image_fill_arrays(src_data, src_lines, f->pixels, src_fmt, f->width, f->height, 1);
        av_image_fill_arrays(dst_data, dst_lines, pixels, dst_fmt, f->width, f->height, 1);
        SwsContext* scale = sws_getContext(f->width, f->height, src_fmt,
                                           f->width, f->height, dst_fmt,
                                           SWS_BILINEAR, nullptr, nullptr, nullptr);
        int rows = scale ? sws_scale(scale, src_data, src_lines, 0, f->height,
                                     dst_data, dst_lines) : 0;
        sws_freeContext(scale);
        VideoFrame converted = *f;
        converted.pixels = pixels;
        converted.yuv = yuv;
        bool ok = rows == (int)f->height && fill_video_frame(dst, &converted, yuv);
        free(pixels);
        return ok;
    }
    if (yuv) {
        u32 luma = f->width * f->height;
        u32 chroma = ((f->width + 1) / 2) * ((f->height + 1) / 2);
        memcpy(dst, f->pixels, luma);
        memcpy(dst + luma, f->pixels + luma, chroma);
        memcpy(dst + luma + chroma, f->pixels + luma + chroma, chroma);
        return true;
    }
    usize stride = (usize)f->width * 4;
    const u8* src = f->pixels + (usize)(f->height - 1) * stride;
    for (u32 y = 0; y < f->height; y++) {
        memcpy(dst + (usize)y * stride, src, stride);
        src -= stride;
    }
    return true;
}

// The engine's movie decoder asks for its own output buffers with
// IWMReaderAdvanced::SetAllocateForOutput and uploads only the buffers that come
// out of its pool: a sample the reader allocated itself is read and dropped,
// which is a movie that plays its sound over a black picture. Its
// IWMReaderAllocatorEx is a stub that always fails, so the buffer has to come
// from IWMReaderCallbackAdvanced::AllocateForOutput.
//
// Resolved from guest code and never while the reader's lock is held:
// QueryInterface runs guest code, which may call back into the reader.
void* resolve_callback_advanced(Reader* r) {
    if (r->callback_advanced_asked)
        return r->callback_advanced;
    if (!r->callback)
        return nullptr;
    r->callback_advanced_asked = true;
    void** vt = *(void***)r->callback;
    void* out = nullptr;
    if (vt && vt[0]) {
        GuestCallFp fp;
        i32 hr = ((WmQueryInterface)vt[0])(r->callback, &IID_IWMReaderCallbackAdvanced_, &out);
        if (hr < 0 || !out)
            out = nullptr;
    }
    r->callback_advanced = out;
    LOG_DEBUG("wmvcore: engine callback %s IWMReaderCallbackAdvanced",
             out ? "offers" : "has no");
    return out;
}

// Drops the interface reference while the engine is still closing the reader,
// never after it may have destroyed the callback object.
void callback_advanced_forget(Reader* r, bool release) {
    void* adv = r->callback_advanced;
    r->callback_advanced = nullptr;
    r->callback_advanced_asked = false;
    if (release && adv) {
        void** vt = *(void***)adv;
        if (vt && vt[2]) {
            GuestCallFp fp;
            ((WmRelease)vt[2])(adv);
        }
    }
}

// True when the engine asked to allocate this output itself. Reading it is safe
// under the lock (resolve_callback_advanced is not).
bool video_uses_engine_buffers(Reader* r) {
    return r->video_out < 2 && r->allocate_output[r->video_out];
}

// The engine's movie decoder keeps its negotiated video format in the object
// behind IWMReaderCallbackAdvanced (obj = adv - 0x30): width at +0x8, height at
// +0xc, pixel layout code at +0x10, frame buffer size at +0x14, and the "pixel
// layout unknown" flag at +0x27. When the pool hands out buffers smaller than a
// frame, these say which branch it took and what it expects.
void log_engine_video_format(Reader* r, void* adv, u32 requested) {
    // The offsets are Bound in Blood's layout; a YUV decoder object is not laid
    // out that way, so there is nothing meaningful to read there.
    if (r->engine_format_logged || !adv || r->media.yuv)
        return;
    r->engine_format_logged = true;
    if ((uptr)adv < 0x10030u || !is_guest_range((const u8*)adv - 0x30, 0x30))
        return;
    const volatile u8* obj = (const volatile u8*)adv - 0x30;
    volatile const u32* words = (volatile const u32*)obj;
    LOG_DEBUG("wmvcore: engine video format %ux%u, layout code %u, frame size %u, "
             "layout-unknown %u, asked for %u bytes",
             words[0x8 / 4], words[0xc / 4], words[0x10 / 4], words[0x14 / 4],
             (u32)obj[0x27], requested);
}

// One video buffer from the engine's pool, or nullptr while the pool has none
// free - which is the reader's flow control on this path.
void* engine_output_buffer(Reader* r, u32 size) {
    void* adv = r->callback_advanced;
    if (!adv)
        return nullptr;
    void** vt = *(void***)adv;
    if (!vt || !vt[8])
        return nullptr;
    void* buffer = nullptr;
    GuestCallFp fp;
    i32 hr = ((WmAllocateForOutput)vt[8])(adv, r->video_out, size, &buffer, 0, r->context);
    log_engine_video_format(r, adv, size);
    if (hr < 0 || !buffer) {
        u64 now = now_us();
        if (now - r->engine_pool_log_us >= 1000000ull) {
            r->engine_pool_log_us = now;
            LOG_DEBUG("wmvcore: engine pool has no free video buffer (%08x)", (u32)hr);
        }
        return nullptr;
    }
    return buffer;
}

// Writes the frame into an INSSBuffer the engine owns. The engine's buffers are
// sized when it creates them and setting the length does not grow them, so the
// capacity has to be checked before the pixels are written.
bool fill_engine_buffer(void* buffer, const VideoFrame* f, u32 size, bool yuv) {
    void** vt = *(void***)buffer;
    if (!vt || !vt[4] || !vt[5] || !vt[6])
        return false;
    u8* dst = nullptr;
    u32 capacity = 0;
    GuestCallFp fp;
    if (((WmBufferGetBuffer)vt[6])(buffer, &dst) < 0 || !dst)
        return false;
    if (((WmBufferGetMaxLength)vt[5])(buffer, &capacity) < 0 || capacity < size) {
        LOG_WARN("wmvcore: engine video buffer holds %u bytes, frame needs %u", capacity, size);
        return false;
    }
    if (!fill_video_frame(dst, f, yuv))
        return false;
    ((WmBufferSetLength)vt[4])(buffer, size);
    return true;
}

// OnSample with a buffer the engine allocated. The reference the engine handed
// over is dropped afterwards, exactly as with the reader's own samples, so its
// pool recycles the buffer.
void reader_sample_engine(Reader* r, u32 output, u64 time, u64 duration, u32 flags,
                          void* buffer) {
    void* callback;
    void* context;
    mew4g_mutex_lock(&r->lock);
    callback = r->callback;
    context = r->context;
    mew4g_mutex_unlock(&r->lock);
    void** vt = callback ? *(void***)callback : nullptr;
    if (vt && vt[4]) {
        GuestCallFp fp;
        ((WmOnSample)vt[4])(callback, output, time, duration, flags, buffer, context);
    }
    void** bvt = *(void***)buffer;
    if (bvt && bvt[2]) {
        GuestCallFp fp;
        ((WmRelease)bvt[2])(buffer);
    }
}

bool deliver_video_frame(Reader* r, const VideoFrame* f) {
    u32 size = video_frame_size(f->width, f->height, r->media.yuv);
    double fps = f->fps > 0.0 ? f->fps : (r->media.fps > 0.0 ? r->media.fps : 30.0);
    u64 dur = (u64)(10000000.0 / fps);
    u32 output = r->video_out;
    u64 time = (u64)f->playms * 10000ull;

    // Engine buffers: fill the one its pool hands out and give that same buffer
    // back through OnSample. A busy pool is flow control, not an error - the
    // caller keeps the frame and tries again.
    if (video_uses_engine_buffers(r) && (r->callback_advanced || resolve_callback_advanced(r))) {
        void* buffer = engine_output_buffer(r, size);
        if (!buffer)
            return false;
        if (fill_engine_buffer(buffer, f, size, r->media.yuv)) {
            if (!__atomic_load_n(&r->video_delivered, __ATOMIC_RELAXED))
                LOG_DEBUG("wmvcore: first video sample handed to the engine (%u bytes, %ux%u, "
                         "%u ms)",
                         size, f->width, f->height, f->playms);
            reader_sample_engine(r, output, time, dur, WM_SF_CLEANPOINT_, buffer);
            __atomic_add_fetch(&r->video_delivered, 1u, __ATOMIC_RELAXED);
            // The engine presents its own buffer inside OnSample, so the frame is
            // taken as soon as that returns; this keeps the pacing arithmetic
            // (which reads both counters) intact.
            reader_note_presented(r, SAMPLE_KIND_VIDEO, (u32)(dur / 10ull));
            return true;
        }
        // The engine's buffers cannot hold this frame, so stop asking for one and
        // hand over a sample of ours rather than retrying a frame that never fits.
        void** bvt = *(void***)buffer;
        if (bvt && bvt[2]) {
            GuestCallFp fp;
            ((WmRelease)bvt[2])(buffer);
        }
        r->allocate_output[output < 2 ? output : 0] = false;
        LOG_WARN("wmvcore: falling back to reader video buffers, which this engine drops");
    }

    SampleBuffer* sb = sample_buffer_create(size);
    if (!sb)
        return false;
    sb->owner = r;
    sb->kind = SAMPLE_KIND_VIDEO;
    reader_addref(r);
    if (!fill_video_frame(sb->data, f, r->media.yuv)) {
        sample_Release(sb);
        return false;
    }

    if (!__atomic_load_n(&r->video_delivered, __ATOMIC_RELAXED))
        LOG_DEBUG("wmvcore: first video sample handed to the engine (%u bytes, %ux%u, %u ms)",
                 size, f->width, f->height, f->playms);
    reader_sample(r, output, time, dur, WM_SF_CLEANPOINT_, sb);
    __atomic_add_fetch(&r->video_delivered, 1u, __ATOMIC_RELAXED);
    return true;
}

// Delivers the first `bytes` of the pending PCM as one sample and keeps the
// rest. Its timestamp is the start time of those samples, so the timeline stays
// a function of the decoded frame count no matter how packets are batched.
bool reader_emit_audio(Reader* r, u32 bytes, bool fade_out = false) {
    if (!bytes || !r->audio_pending_channels || !r->audio_pending_rate) {
        reader_clear_audio(r);
        return true;
    }
    u32 channels = r->audio_pending_channels;
    u32 rate = r->audio_pending_rate;
    u32 block = channels * 2;
    if (bytes > r->audio_pending_len)
        bytes = r->audio_pending_len;
    bytes -= bytes % block;
    if (!bytes) {
        reader_clear_audio(r);
        return true;
    }
    SampleBuffer* sb = sample_buffer_create(bytes);
    if (!sb)
        return false;
    sb->owner = r;
    sb->kind = SAMPLE_KIND_AUDIO;
    reader_addref(r);
    memcpy(sb->data, r->audio_pending, bytes);
    u64 frames = (u64)bytes / (u64)block;
    i16* pcm = (i16*)(void*)sb->data;
    if (r->audio_need_fade_in && frames) {
        u32 fade = audio_fade_frames(rate, (u32)frames);
        bool have_prev = r->audio_have_last_frame && channels <= Reader::kMaxDeclickChannels;
        for (u32 f = 0; f < fade; f++) {
            float w = audio_smoothstep(f, fade);
            float iw = 1.0f - w;
            for (u32 c = 0; c < channels; c++) {
                float prev = have_prev ? (float)r->audio_last_frame[c] : 0.0f;
                float v = prev * iw + (float)pcm[f * channels + c] * w;
                i32 s = (i32)(v >= 0.0f ? v + 0.5f : v - 0.5f);
                if (s > 32767)
                    s = 32767;
                else if (s < -32768)
                    s = -32768;
                pcm[f * channels + c] = (i16)s;
            }
        }
        r->audio_need_fade_in = false;
    }
    if (fade_out && frames) {
        u32 fade = audio_fade_frames(rate, (u32)frames);
        u32 start_f = (u32)frames - fade;
        for (u32 f = 0; f < fade; f++) {
            float iw = 1.0f - audio_smoothstep(f, fade);
            for (u32 c = 0; c < channels; c++) {
                float v = (float)pcm[(start_f + f) * channels + c] * iw;
                i32 s = (i32)(v >= 0.0f ? v + 0.5f : v - 0.5f);
                if (s > 32767)
                    s = 32767;
                else if (s < -32768)
                    s = -32768;
                pcm[(start_f + f) * channels + c] = (i16)s;
            }
        }
        memset(r->audio_last_frame, 0, sizeof(r->audio_last_frame));
        r->audio_have_last_frame = false;
    } else if (frames && channels <= Reader::kMaxDeclickChannels) {
        const i16* tail = pcm + (frames - 1u) * channels;
        for (u32 c = 0; c < channels; c++)
            r->audio_last_frame[c] = tail[c];
        r->audio_have_last_frame = true;
    } else {
        r->audio_have_last_frame = false;
    }
    u64 dur = frames * 10000000ull / (u64)rate;
    // Both streams use media time. The guest compares their OnSample stamps
    // against one another; shifting audio to the wall clock makes it skip
    // video or flush audio even though the PCM itself was not shifted.
    u64 time = r->audio_pending_start_100ns;
    sb->duration_us = (u32)(dur / 10u);
    u32 left = r->audio_pending_len - bytes;
    if (left)
        memmove(r->audio_pending, r->audio_pending + bytes, left);
    r->audio_pending_len = left;
    r->audio_pending_start_100ns += dur;
    if (!left)
        reader_clear_audio(r);
    r->audio_delivered_end_100ns = time + dur;
    reader_sample(r, r->audio_out, time, dur, WM_SF_CLEANPOINT_, sb);
    __atomic_add_fetch(&r->audio_delivered, 1u, __ATOMIC_RELAXED);
    return true;
}

// Hands over everything pending as a single sample: stop, EOF, or a change of
// PCM format. Nothing follows it, so its length does not matter.
bool reader_flush_audio(Reader* r, bool fade_out = false) {
    return reader_emit_audio(r, r->audio_pending_len, fade_out);
}

u32 audio_sample_us(Reader* r);

// True when the engine may be given another audio sample: it has taken the last
// one, or it stopped taking any at all and the reader should keep the timeline
// moving by itself.
bool audio_room(Reader* r) {
    u32 delivered = __atomic_load_n(&r->audio_delivered, __ATOMIC_RELAXED);
    u32 consumed = __atomic_load_n(&r->audio_consumed, __ATOMIC_RELAXED);
    u32 pending = delivered - consumed;
    if (pending < AUDIO_MAX_PENDING)
        return true;
    u64 last = r->audio_consumed_us;
    if (!last)
        return false;
    u64 idle = now_us() - last;
    return idle > (u64)audio_sample_us(r) * AUDIO_STALL_PERIODS && pending < 8u;
}

// Samples the engine has been given but not yet taken: the cushion the sound
// runs on. It is also the budget the picture may spend on the delivery thread
// (see reader_worker).
u32 audio_queued(Reader* r) {
    return __atomic_load_n(&r->audio_delivered, __ATOMIC_RELAXED) -
           __atomic_load_n(&r->audio_consumed, __ATOMIC_RELAXED);
}

// True when the picture may be handed another frame: the engine presents one
// as soon as it pops it, so the queue depth is how far the picture is ahead.
bool video_room(Reader* r) {
    // With engine buffers the pool is the limit: AllocateForOutput fails while
    // the engine still shows the ones it has, and the frame waits for it.
    if (video_uses_engine_buffers(r))
        return true;
    u32 delivered = __atomic_load_n(&r->video_delivered, __ATOMIC_RELAXED);
    u32 consumed = __atomic_load_n(&r->video_consumed, __ATOMIC_RELAXED);
    return delivered - consumed < VIDEO_MAX_PENDING;
}

// Bytes of PCM in one sample: one frame period of audio.
u32 audio_target_bytes(Reader* r, u32 channels, u32 rate) {
    u32 block = channels * 2;
    u32 max_bytes = AUDIO_SAMPLE_MAX_BYTES - AUDIO_SAMPLE_MAX_BYTES % block;
    u64 bytes = (u64)rate * block * audio_sample_us(r) / 1000000u;
    u32 target = bytes < max_bytes ? (u32)bytes : max_bytes;
    target -= target % block;
    return target ? target : block;
}

// True when the pending PCM already covers one whole sample.
bool reader_has_sample(Reader* r) {
    if (!r->audio_pending_len || !r->audio_pending_channels || !r->audio_pending_rate)
        return false;
    return r->audio_pending_len >=
           audio_target_bytes(r, r->audio_pending_channels, r->audio_pending_rate);
}

// Hands over one sample of the pending PCM, leaving the remainder for the next
// presented frame. A packet that covers more than one sample is therefore
// spread over several frames instead of being submitted all at once.
bool reader_flush_one_audio(Reader* r) {
    if (!reader_has_sample(r))
        return true;
    u32 target = audio_target_bytes(r, r->audio_pending_channels, r->audio_pending_rate);
    return reader_emit_audio(r, target);
}

// Length of one delivered audio sample, in microseconds: the interval at which
// the engine is actually taking samples, so that the one sample it submits per
// frame adds up to exactly realtime playback. Whole milliseconds are not enough
// here - a sample rounded to 33 ms while takes come every 33.3 ms supplies 1%
// less audio than is played, which is a quarter of a second of growing lip-sync
// error over a movie intro.
//
// That interval is not the frame period: the movie thread calls Frame, and with
// it SubmitAudio, more often than it presents video (the logs show takes every
// 23 ms while frames come every 33 ms), so a sample sized to a frame period is
// swallowed a third faster than it plays - the voice queue grows and the sound
// slides behind the picture by about 0.4 s per second.
// Falls back to the frame period until the first takes have been measured.
u32 audio_sample_us(Reader* r) {
    u32 take_us = __atomic_load_n(&r->audio_take_us, __ATOMIC_RELAXED);
    u32 us = take_us;
    if (!us) {
        u32 frame_us = __atomic_load_n(&r->present_interval_us, __ATOMIC_RELAXED);
        if (!frame_us) {
            double fps = r->media.fps > 0.0 ? r->media.fps : 30.0;
            frame_us = (u32)(1000000.0 / fps + 0.5);
        }
        us = frame_us;
    }
    // Add the voice cushion correction calculated from the actual submitted
    // sample durations (see reader_note_presented).
    i64 adjusted = (i64)us + (i64)__atomic_load_n(&r->audio_servo_us, __ATOMIC_RELAXED);
    if (adjusted < (i64)AUDIO_SAMPLE_MIN_MS * 1000)
        adjusted = (i64)AUDIO_SAMPLE_MIN_MS * 1000;
    if (adjusted > (i64)AUDIO_SAMPLE_MAX_MS * 1000)
        adjusted = (i64)AUDIO_SAMPLE_MAX_MS * 1000;
    return (u32)adjusted;
}

bool deliver_audio_packet(Reader* r, const AudioPacket* a, u64 time_100ns, u32 skip_frames) {
    u32 frames = (u32)(a->frames > 0 ? a->frames : 0);
    u32 channels = (u32)(a->channels > 0 ? a->channels : 0);
    if (!frames || !channels)
        return true;
    u32 rate = a->freq > 0 ? (u32)a->freq
                           : (r->media.audio_rate > 0 ? (u32)r->media.audio_rate : 44100u);
    u32 block = channels * 2;
    // The head of the packet is the part the picture has already passed (see
    // reader_worker); everything after it is still wanted. `time_100ns` is the
    // start of what is kept.
    if (skip_frames >= frames)
        return true;
    const float* src = a->samples + (u64)skip_frames * (u64)channels;
    frames -= skip_frames;
    if (r->audio_pending_len) {
        u64 pending_frames = r->audio_pending_len / (r->audio_pending_channels * 2u);
        u64 pending_end = r->audio_pending_start_100ns +
                          pending_frames * 10000000ull / r->audio_pending_rate;
        bool fmt_changed = channels != r->audio_pending_channels || rate != r->audio_pending_rate;
        bool pts_gap = time_100ns > pending_end + AUDIO_PTS_GAP_100NS;
        // A sample cannot describe PCM from both sides of a timestamp gap.
        // This preserves its stamp; XAudio still plays buffers back-to-back.
        if (fmt_changed || skip_frames || pts_gap) {
            if (!reader_flush_audio(r, fmt_changed))
                return false;
            if (fmt_changed || pts_gap)
                r->audio_need_fade_in = true;
        }
    }
    // Append the whole packet, but hand the engine only one sample: it submits
    // at most one per presented frame, so anything beyond that would sit in its
    // queue, where a sample that is already due makes SubmitAudio drop the
    // queue and flush the voice. The remainder stays pending and goes out on
    // the following frames (see reader_flush_one_audio).
    u32 need = r->audio_pending_len + frames * block;
    if (need > r->audio_pending_cap) {
        u8* buf = (u8*)realloc(r->audio_pending, need);
        if (!buf)
            return false;
        r->audio_pending = buf;
        r->audio_pending_cap = need;
    }
    if (!r->audio_pending_len) {
        r->audio_pending_start_100ns = time_100ns;
        r->audio_pending_rate = rate;
        r->audio_pending_channels = channels;
    }
    i16* dst = (i16*)(void*)(r->audio_pending + r->audio_pending_len);
    u32 count = frames * channels;
    for (u32 i = 0; i < count; i++)
        dst[i] = float_to_s16(src[i]);
    if (skip_frames && !r->audio_need_fade_in) {
        // Overlap-crossfade the discarded head of this packet (continuous with
        // the sample we just flushed) into the kept audio so the cut is silent.
        u32 fade = audio_fade_frames(rate, skip_frames < frames ? skip_frames : frames);
        for (u32 f = 0; f < fade; f++) {
            float w = audio_smoothstep(f, fade);
            float iw = 1.0f - w;
            for (u32 c = 0; c < channels; c++) {
                i16 pre = float_to_s16(a->samples[f * channels + c]);
                float v = (float)pre * iw + (float)dst[f * channels + c] * w;
                i32 s = (i32)(v >= 0.0f ? v + 0.5f : v - 0.5f);
                if (s > 32767)
                    s = 32767;
                else if (s < -32768)
                    s = -32768;
                dst[f * channels + c] = (i16)s;
            }
        }
    }
    r->audio_pending_len = need;
    return reader_flush_one_audio(r);
}

// ---------------------------------------------------------------------------
// Delivery thread
// ---------------------------------------------------------------------------

void reader_finish(Reader* r, u32 gen) {
    mew4g_mutex_lock(&r->lock);
    bool notify = !r->eof_sent && r->gen == gen;
    r->eof_sent = true;
    r->playing = false;
    mew4g_mutex_unlock(&r->lock);
    if (!notify)
        return;
    reader_status(r, WMT_END_OF_STREAMING_, S_OK_);
    reader_status(r, WMT_EOF_, S_OK_);
}

void* reader_worker(void* arg) {
    Reader* r = (Reader*)arg;
    u32 gen;
    u64 wait_from = 0;
    mew4g_mutex_lock(&r->lock);
    gen = r->gen;
    mew4g_mutex_unlock(&r->lock);

    for (;;) {
        mew4g_mutex_lock(&r->lock);
        if (r->stop || r->gen != gen) {
            mew4g_mutex_unlock(&r->lock);
            break;
        }
        if (r->paused) {
            cond_wait_ms(&r->cond, &r->lock, 20);
            mew4g_mutex_unlock(&r->lock);
            continue;
        }

        u64 pos;
        if (r->user_clock) {
            if (!r->clock_set) {
                cond_wait_ms(&r->cond, &r->lock, 20);
                mew4g_mutex_unlock(&r->lock);
                continue;
            }
            pos = r->clock_ms;
        } else {
            // The picture waits for the sound: a clock that starts before the
            // first audio sample exists leaves the sound exactly that much
            // behind for the whole movie, and it can never win it back (the
            // engine submits at most one sample per presented frame). The clock
            // stays at start_ms while this loop keeps running, so the sample is
            // still produced - only the frames wait.
            if (!r->start_wall_us) {
                if (!wait_from)
                    wait_from = now_us();
                if (!r->media.has_audio || !r->audio_on ||
                    __atomic_load_n(&r->audio_delivered, __ATOMIC_RELAXED) ||
                    now_us() - wait_from > 2000000ull)
                    r->start_wall_us = now_us();
            }
            u64 elapsed = r->start_wall_us ? now_us() - r->start_wall_us : 0;
            pos = r->start_ms + (u64)((double)elapsed * (double)r->rate / 1000.0);
        }
        // Hold the picture to the clock that says when it is due. The engine
        // presents one queued frame per presented frame and never skips one, so
        // a frame handed over late is shown late and everything after it carries
        // that delay: a render loop that dips below the movie's rate for a while
        // (a level finishing its load behind the intro, a decode burst on this
        // thread) leaves the picture behind the sound for the rest of the movie,
        // while the sound stays realtime and keeps its sample length following
        // the take interval - heard as playback slowly turning to slow motion.
        //
        // The frames the clock has passed are already decoded into the prefetch,
        // so freeing them costs nothing and, at one prefetch per pass, cannot sit
        // in the decoder under this lock: a long stall can leave seconds of
        // frames behind, and decoding that backlog here is the stall the sound
        // cannot afford. The loop comes straight back until the picture is back
        // on the movie's own time.
        bool video_behind = false;
        if (r->video_on) {
            u64 late = (u64)VIDEO_MAX_LAG_MS;
            if (r->cur_video && pos > (u64)r->cur_video->playms + late) {
                free_video(r->cur_video);
                r->cur_video = nullptr;
                video_behind = true;
            }
            for (int i = 0; i < MEDIA_BUFFER_FRAMES && r->media.video_head &&
                            pos > (u64)r->media.video_head->playms + late; ++i) {
                VideoFrame* stale = r->media.video_head;
                r->media.video_head = stale->next;
                if (!r->media.video_head)
                    r->media.video_tail = nullptr;
                --r->media.video_count;
                stale->next = nullptr;
                free_video(stale);
                video_behind = true;
            }
        }
        if (r->end_ms && pos >= r->end_ms) {
            mew4g_mutex_unlock(&r->lock);
            reader_flush_audio(r, true);
            reader_finish(r, gen);
            break;
        }

        // Drop outputs the application turned off so the decoder queue keeps
        // moving.
        if (r->cur_video && !r->video_on) {
            free_video(r->cur_video);
            r->cur_video = nullptr;
        }
        if (r->cur_audio && !r->audio_on) {
            free_audio(r->cur_audio);
            r->cur_audio = nullptr;
            reader_clear_audio(r);
        }

        r->media.want_video = r->video_on;
        r->media.want_audio = r->audio_on;
        if (!r->video_on) while (const VideoFrame* f = media_next_video(&r->media)) free_video(f);
        if (!r->audio_on) while (const AudioPacket* a = media_next_audio(&r->media)) free_audio(a);
        // Audio first. The engine takes one sample per presented frame, so the
        // loop has to come round at that rate, and a 720p decode here costs more
        // than a whole sample - decoding video unconditionally is what leaves
        // the voice dry. The picture may only run while the sound banked in the
        // engine can pay for it: that cushion is what the voice plays while this
        // thread sits inside the decode, so the work measured last time is what
        // it has to cover, plus half a sample of margin. A cheap decode needs
        // one sample banked, an expensive one waits for a deeper queue - and a
        // full queue always lets it through, so a sound that is itself behind
        // can never starve the picture. The measured work is also what the
        // picture's own prefetch is refilled from, so it does not lose frames.
        // A picture that has just been dropped back onto the clock is the one
        // case that overrides the cushion: it has no frames left to hand over,
        // and waiting for the sound to bank another sample first would turn the
        // catch-up into a freeze - the frames it does decode next would be stale
        // again by the time the gate opens.
        // Nothing left to hand over also frees the picture (end of the movie),
        // otherwise the tail would freeze waiting for sound that is gone.
        bool audio_left = r->cur_audio || r->audio_pending_len || r->media.audio_count;
        // A fast guest can take samples far faster than XAudio plays them. The
        // pending-sample count only measures its input queue, not the voice, so
        // also bound the delivered PCM timeline against the movie clock. Allow
        // the voice target as lead and at most one additional sample.
        bool audio_clock_full = r->audio_delivered_end_100ns &&
            r->audio_delivered_end_100ns >= (pos * 10000ull +
                                              (u64)AUDIO_VOICE_TARGET_US * 10ull);
        u32 take_us = audio_sample_us(r);
        u32 cost_us = r->video_cost_us ? r->video_cost_us : take_us;
        u32 banked = audio_queued(r);
        bool video_work = !r->media.has_audio || !r->audio_on || !audio_left ||
                          banked >= AUDIO_MAX_PENDING || audio_clock_full || video_behind ||
                          (u64)banked * take_us >= (u64)cost_us + take_us / 2u ||
                          !r->video_work_us || now_us() - r->video_work_us > 250000ull;
        if (r->video_on && video_work) {
            u64 work_from = now_us();
            media_pump(&r->media, false);
            if (!r->cur_video)
                r->cur_video = media_next_video(&r->media);
            // Only the passes that actually decoded something say what a decode
            // costs; a call that found the prefetch full returns at once and
            // would drag the estimate down to nothing.
            u32 took = (u32)(now_us() - work_from);
            if (took >= 2000u) {
                r->video_cost_us = r->video_cost_us ? (r->video_cost_us * 3u + took) / 4u : took;
                if (r->video_cost_us > 200000u)
                    r->video_cost_us = 200000u;
            }
            r->video_work_us = work_from;
        }
        if (!r->cur_audio && r->audio_on) {
            r->cur_audio = media_next_audio(&r->media);
            if (r->cur_audio)
                r->cur_audio_ms = r->media.audio_taken_ms;
        }

        // PCM left over from a packet that covered more than one sample is
        // delivered like a packet of its own, so the engine is still handed a
        // single sample at a time.
        bool have_pending = r->audio_pending_len != 0;
        bool have_video = r->cur_video != nullptr;
        bool have_packet = r->cur_audio != nullptr;
        if (!have_video && !have_packet) {
            bool finished = media_finished(&r->media);
            if (finished) {
                mew4g_mutex_unlock(&r->lock);
                if (r->media.failed) reader_status(r, WMT_ERROR_, E_FAIL_);
                reader_flush_audio(r, true);
                reader_finish(r, gen);
                break;
            }
            if (!have_pending) {
                cond_wait_ms(&r->cond, &r->lock, 5);
                mew4g_mutex_unlock(&r->lock);
                continue;
            }
            // Nothing left to decode but PCM that does not fill a sample: hand
            // over what is there rather than waiting for a packet that will not
            // come (the lock stays held for the delivery code below).
        }
        bool have_audio = have_packet || have_pending;
        // The guest may take samples much faster than the voice plays them.
        // Bound both its pending queue and the delivered media timeline; queue
        // depth alone cannot limit how much PCM has accumulated in XAudio.
        u64 vtime = have_video ? (u64)r->cur_video->playms : ~0ull;
        bool video_due = have_video && vtime <= pos && video_room(r);
        bool audio_due = have_audio && !audio_clock_full && audio_room(r);
        // Frames queued for the engine that it never reads mean the picture can
        // never appear, whatever the decode did; say so once instead of letting
        // a black screen look like a codec problem.
        u32 delivered = __atomic_load_n(&r->video_delivered, __ATOMIC_RELAXED);
        u32 consumed = __atomic_load_n(&r->video_consumed, __ATOMIC_RELAXED);
        bool video_stall = !r->video_stall_logged && have_video && delivered >= 8 &&
                           consumed == 0 && __atomic_load_n(&r->audio_consumed, __ATOMIC_RELAXED) != 0;
        if (video_stall)
            r->video_stall_logged = true;
        mew4g_mutex_unlock(&r->lock);
        if (video_stall)
            LOG_WARN("wmvcore: %u video samples handed over, none read by the engine", delivered);

        if (!audio_due && !video_due) {
            u64 next = vtime;
            u64 delta = next > pos ? next - pos : 1;
            // Audio waiting for the engine to take the previous sample is the
            // common case here; its consumption wakes this wait directly, so
            // do not spin on the short poll.
            if (delta < 4)
                delta = 4;
            if (delta > 10)
                delta = 10;
            mew4g_mutex_lock(&r->lock);
            if (!r->stop && r->gen == gen)
                cond_wait_ms(&r->cond, &r->lock, (u32)delta);
            mew4g_mutex_unlock(&r->lock);
            continue;
        }

        // Hand over the audio that is due, one sample per iteration: the engine
        // presents at most one sample per frame, so delivering several at once
        // only puts samples in its pool that are already due by the time it
        // submits them. When audio is behind, the loop comes straight back here
        // instead of waiting.
        if (audio_due) {
            u32 delivered_before = __atomic_load_n(&r->audio_delivered, __ATOMIC_RELAXED);
            mew4g_mutex_lock(&r->lock);
            bool live = !r->stop && r->gen == gen;
            // A packet that covers more than one sample leaves PCM pending; let
            // that go out before the next packet is taken.
            const AudioPacket* a = (live && !reader_has_sample(r)) ? r->cur_audio : nullptr;
            u64 at = audio_packet_time_100ns(r);
            u32 skip_frames = 0;
            if (a) {
                u32 frames = a->frames > 0 ? (u32)a->frames : 0;
                u32 rate = a->freq > 0 ? (u32)a->freq
                                       : (r->media.audio_rate > 0 ? (u32)r->media.audio_rate
                                                                  : 44100u);
                if (frames && rate) {
                    // Sound the picture has already passed cannot be caught up
                    // with - the engine submits at most one sample per presented
                    // frame, so a backlog is never worked off, and playing it
                    // leaves the intro with the sound seconds late.
                    //
                    // But most of what looks like lateness is not a backlog: the
                    // samples handed over and not yet taken, plus the PCM decoded
                    // and waiting, are the cushion the movie runs on - up to
                    // AUDIO_MAX_PENDING sample lengths by design - and cancelling
                    // that by throwing audio away removes sound the voice never
                    // gets to play, heard as a stutter, while the queue keeps
                    // playing at exactly the same distance behind the picture.
                    // So only the lateness beyond the cushion AND the lag bound
                    // is removed, and only from the front of the audio that is
                    // about to play, so a correction costs the lag itself and
                    // not a whole packet.
                    u32 cushion = audio_queued(r) * (audio_sample_us(r) / 1000u) +
                                  audio_pending_ms(r);
                    u32 start = (u32)(((r->audio_pending_len && r->audio_pending_rate &&
                                        r->audio_pending_channels)
                                           ? r->audio_pending_start_100ns
                                           : at) /
                                      10000ull);
                    if ((i64)pos > (i64)start + (i64)(AUDIO_MAX_LAG_MS + cushion)) {
                        u32 late = (u32)((i64)pos - (i64)start);
                        // Preserve the same cushion used by the lateness test;
                        // dropping it too cuts extra PCM at every catch-up.
                        u32 excess = late - AUDIO_MAX_LAG_MS - cushion;
                        u32 dropped = reader_skip_audio(r, excess);
                        excess -= dropped;
                        if (excess) {
                            skip_frames = (u32)((u64)rate * excess / 1000u);
                            if (skip_frames >= frames)
                                skip_frames = frames - 1u;
                        }
                    }
                }
                u64 used = skip_frames ? (u64)skip_frames * 10000000ull / (u64)rate : 0ull;
                at += used;
                r->audio_next_100ns =
                    at + (u64)(frames - skip_frames) * 10000000ull / (u64)rate;
                r->cur_audio = nullptr;
                if (r->audio_on) {
                    r->cur_audio = media_next_audio(&r->media);
                    if (r->cur_audio)
                        r->cur_audio_ms = r->media.audio_taken_ms;
                }
            }
            mew4g_mutex_unlock(&r->lock);
            if (a) {
                deliver_audio_packet(r, a, at, skip_frames);
                free_audio(a);
            } else if (live) {
                // No packet in hand, but the previous one may have left a full
                // sample of PCM behind (it covered more than one frame period).
                reader_flush_one_audio(r);
            }
            // A packet was decoded but did not fill a sample, so loop straight
            // back and decode the next one. Sleeping between packets capped the
            // reader at one packet per 5 ms, which is what stretched one sample
            // over a hundred milliseconds and left the engine taking audio only
            // as fast as the reader could produce it - heard as the sound
            // trailing the picture and as crackle at every late join.
            if (__atomic_load_n(&r->audio_delivered, __ATOMIC_RELAXED) == delivered_before && !a) {
                // Nothing was handed over and nothing new was decoded: wait
                // instead of spinning - the engine taking a sample or the
                // reader stopping wakes this up.
                mew4g_mutex_lock(&r->lock);
                if (!r->stop && r->gen == gen)
                    cond_wait_ms(&r->cond, &r->lock, 5);
                mew4g_mutex_unlock(&r->lock);
            }
        }
        if (video_due) {
            mew4g_mutex_lock(&r->lock);
            // A callback above may have stopped the reader; do not hand the
            // engine another sample after it tore the timeline down.
            const VideoFrame* f = nullptr;
            if (!r->stop && r->gen == gen) {
                f = r->cur_video;
                r->cur_video = nullptr;
            }
            mew4g_mutex_unlock(&r->lock);
            if (f) {
                bool kept = false;
                if (!deliver_video_frame(r, f)) {
                    // The engine's pool had no free buffer for this frame. Keep
                    // it and come back instead of losing the picture.
                    mew4g_mutex_lock(&r->lock);
                    if (!r->stop && r->gen == gen && !r->cur_video) {
                        r->cur_video = f;
                        kept = true;
                        cond_wait_ms(&r->cond, &r->lock, 2);
                    }
                    mew4g_mutex_unlock(&r->lock);
                }
                if (!kept)
                    free_video(f);
            }
        }
    }

    mew4g_mutex_lock(&r->lock);
    bool self_free = r->self_free;
    r->worker_live = false;
    mew4g_cond_broadcast(&r->cond);
    mew4g_mutex_unlock(&r->lock);
    // Released from a callback: the guest dropped the reader while this thread
    // was still inside it, so the thread frees it now that it is done with it.
    if (self_free)
        reader_destroy(r);
    return nullptr;
}

// ---------------------------------------------------------------------------
// Path handling
// ---------------------------------------------------------------------------

bool resolve_media_path(const u16* url, char* out, usize out_size) {
    if (!url)
        return false;
    char path[1024];
    if (utf16_to_utf8(url, -1, path, (i32)sizeof(path)) < 0)
        return false;
    const char* p = path;
    if (!strncmp(p, "file://", 7)) {
        p += 7;
        // file:///C:/foo -> C:/foo so the VFS can map the drive.
        if (p[0] == '/' && ((p[1] >= 'A' && p[1] <= 'Z') || (p[1] >= 'a' && p[1] <= 'z')) &&
            p[2] == ':')
            p++;
    }
    if (vfs_resolve(p, out, out_size, false))
        return true;
    struct stat st;
    if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
        snprintf(out, out_size, "%s", p);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// IWMReader
// ---------------------------------------------------------------------------

i32 MEW4GAPI reader_QueryInterface(Reader* r, const GUID* iid, void** out) {
    return reader_qi(r, iid, out);
}

u32 MEW4GAPI reader_AddRef(Reader* r) {
    return reader_addref(r);
}

u32 MEW4GAPI reader_Release(Reader* r) {
    return reader_release(r);
}

void reader_reset_outputs(Reader* r) {
    r->callback_advanced = nullptr;
    r->callback_advanced_asked = false;
    r->engine_pool_log_us = 0;
    r->engine_format_logged = false;
    r->video_out = WMV_NO_OUTPUT;
    r->audio_out = WMV_NO_OUTPUT;
    r->video_on = false;
    r->audio_on = false;
}

i32 MEW4GAPI reader_Open(Reader* r, const u16* url, void* callback, void* context) {
    reader_stop_worker(r);
    media_close(&r->media);
    // Re-opening without Close drops the advanced interface of the previous
    // callback object; release that reference before replacing the callback.
    callback_advanced_forget(r, true);

    reader_callback_addref(callback);
    mew4g_mutex_lock(&r->lock);
    void* old_callback = r->callback;
    r->callback = callback;
    r->context = context;
    r->opened = false;
    r->media_ok = false;
    r->playing = false;
    r->paused = false;
    r->eof_sent = false;
    r->user_clock = false;
    r->clock_set = false;
    reader_reset_outputs(r);
    r->path[0] = 0;
    mew4g_mutex_unlock(&r->lock);
    reader_callback_release(old_callback);

    bool resolved = resolve_media_path(url, r->path, sizeof(r->path));
    bool ok = resolved && media_open(&r->media, r->path);
    if (!ok) {
        LOG_WARN("wmvcore: cannot decode movie %s", resolved ? r->path : "(unresolved)");
        media_close(&r->media);
    }

    mew4g_mutex_lock(&r->lock);
    r->opened = true;
    r->media_ok = ok;
    if (ok) {
        if (r->media.has_video) {
            r->video_out = WMV_VIDEO_OUT;
            r->video_on = true;
        }
        if (r->media.has_audio) {
            r->audio_out = r->video_on ? WMV_AUDIO_OUT : WMV_VIDEO_OUT;
            r->audio_on = true;
        }
    }
    mew4g_mutex_unlock(&r->lock);

    if (ok) {
        LOG_DEBUG("wmvcore: opened %s (%ux%u, %.3f fps, %u ms)", r->path, r->media.width,
                 r->media.height, r->media.fps, r->media.duration_ms);
    }
    reader_status(r, WMT_OPENED_, S_OK_);
    return S_OK_;
}

i32 MEW4GAPI reader_Close(Reader* r) {
    reader_stop_worker(r);
    media_close(&r->media);
    callback_advanced_forget(r, true);
    mew4g_mutex_lock(&r->lock);
    r->opened = false;
    r->playing = false;
    reader_reset_outputs(r);
    mew4g_mutex_unlock(&r->lock);
    reader_status(r, WMT_CLOSED_, S_OK_);
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputCount(Reader* r, u32* count) {
    if (!count)
        return E_POINTER_;
    u32 n = 0;
    if (r->media_ok) {
        if (r->media.has_video)
            n++;
        if (r->media.has_audio)
            n++;
    }
    *count = n;
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputProps(Reader* r, u32 output, MediaProps** props) {
    if (!props)
        return E_POINTER_;
    *props = nullptr;
    if (!r->media_ok)
        return E_INVALIDARG_;
    MediaProps* p = props_create();
    if (!p)
        return E_OUTOFMEMORY_;
    if (r->media.has_video && output == r->video_out)
        props_set_video(p, r->media.width, r->media.height, r->media.yuv);
    else if (r->media.has_audio && output == r->audio_out)
        props_set_audio(p, r->media.audio_channels, r->media.audio_rate);
    else {
        free(p);
        return E_INVALIDARG_;
    }
    *props = p;
    return S_OK_;
}

i32 MEW4GAPI reader_SetOutputProps(Reader* r, u32 output, MediaProps* props) {
    if (!props)
        return E_POINTER_;
    if (!r->media_ok)
        return E_INVALIDARG_;
    if (r->media.has_video && output == r->video_out) {
        bool yuv;
        if (!props_video_format(props, &r->media, &yuv))
            return E_INVALIDARG_;
        mew4g_mutex_lock(&r->lock);
        // The worker may hold an already-converted frame outside its lock.
        // Require Stop before changing layouts so no old-format sample escapes.
        if (r->playing || r->worker_live) {
            mew4g_mutex_unlock(&r->lock);
            return E_UNEXPECTED_;
        }
        r->media.yuv = yuv;
        mew4g_mutex_unlock(&r->lock);
        LOG_DEBUG("wmvcore: selected %s video output %u", yuv ? "I420" : "RGB32", output);
        return S_OK_;
    }
    if (r->media.has_audio && output == r->audio_out) {
        LOG_DEBUG("wmvcore: engine set audio output %u to '%s'", output,
                 subtype_tag(&props->type.subtype));
        return S_OK_;
    }
    return E_INVALIDARG_;
}

i32 MEW4GAPI reader_GetOutputFormatCount(Reader* r, u32 output, u32* count) {
    if (!count)
        return E_POINTER_;
    *count = 0;
    if (!r->media_ok)
        return S_OK_;
    if (r->media.has_video && output == r->video_out)
        *count = r->media.default_yuv ? 2 : 1; // Omit I420 when the guest cannot consume it
    else if (r->media.has_audio && output == r->audio_out)
        *count = 1; // PCM16
    return S_OK_;
}

i32 MEW4GAPI reader_GetOutputFormat(Reader* r, u32 output, u32 index, MediaProps** props) {
    if (!props)
        return E_POINTER_;
    *props = nullptr;
    if (!r->media_ok)
        return E_INVALIDARG_;
    MediaProps* p = props_create();
    if (!p)
        return E_OUTOFMEMORY_;
    u32 video_formats = r->media.default_yuv ? 2 : 1;
    if (r->media.has_video && output == r->video_out && index < video_formats) {
        bool yuv = index == 0 ? r->media.default_yuv : !r->media.default_yuv;
        props_set_video(p, r->media.width, r->media.height, yuv);
    } else if (r->media.has_audio && output == r->audio_out && index == 0) {
        props_set_audio(p, r->media.audio_channels, r->media.audio_rate);
    } else {
        free(p);
        return E_INVALIDARG_;
    }
    *props = p;
    return S_OK_;
}

i32 MEW4GAPI reader_Start(Reader* r, u64 start, u64 duration, float rate, void*) {
    reader_stop_worker(r);

    mew4g_mutex_lock(&r->lock);
    if (!r->opened || !r->media_ok) {
        bool was_opened = r->opened;
        mew4g_mutex_unlock(&r->lock);
        if (was_opened) {
            // Unplayable file: report the end straight away so the engine
            // moves on.
            r->eof_sent = true;
            reader_status(r, WMT_EOF_, S_OK_);
        }
        return S_OK_;
    }
    r->paused = false;
    r->stop = false;
    r->eof_sent = false;
    r->playing = true;
    r->start_ms = start / 10000ull;
    r->end_ms = duration ? (r->start_ms + duration / 10000ull) : 0;
    r->rate = rate > 0.0f ? rate : 1.0f;
    r->clock_set = false;
    LOG_DEBUG("wmvcore: Start at %u ms duration %llu ms, video %s, audio %s",
             (u32)r->start_ms, (unsigned long long)(duration / 10000ull),
             r->video_on ? "enabled" : "disabled", r->audio_on ? "enabled" : "disabled");
    u32 seek_to = (u32)r->start_ms;
    mew4g_mutex_unlock(&r->lock);

    if (!media_restart(&r->media, r->path, seek_to)) {
        mew4g_mutex_lock(&r->lock);
        r->playing = false;
        r->eof_sent = true;
        mew4g_mutex_unlock(&r->lock);
        reader_status(r, WMT_EOF_, S_OK_);
        return S_OK_;
    }

    LOG_DEBUG("wmvcore: starting reader with video %s, audio %s",
             r->video_on ? "enabled" : "disabled", r->audio_on ? "enabled" : "disabled");
    if (r->media.has_audio)
        LOG_DEBUG("wmvcore: audio %d ch at %u Hz, %u ms samples",
                 r->media.audio_channels, r->media.audio_rate,
                 (audio_sample_us(r) + 500u) / 1000u);

    mew4g_mutex_lock(&r->lock);
    // Zero until the first audio sample is ready (see reader_worker): the
    // picture must not start without the sound or the two never line up again.
    r->start_wall_us = r->media.has_audio ? 0 : now_us();
    r->gen++;
    r->worker_live = true;
    r->worker_started = true;
    mew4g_mutex_unlock(&r->lock);

    reader_status(r, WMT_STARTED_, S_OK_);
    if (!guest_thread_create(512 * 1024, reader_worker, r, &r->worker, false)) {
        LOG_ERROR("wmvcore: cannot create playback thread");
        mew4g_mutex_lock(&r->lock);
        r->worker_live = false;
        r->worker_started = false;
        r->playing = false;
        r->eof_sent = true;
        mew4g_mutex_unlock(&r->lock);
        reader_status(r, WMT_EOF_, S_OK_);
        return E_FAIL_;
    }
    return S_OK_;
}

i32 MEW4GAPI reader_Stop(Reader* r) {
    mew4g_mutex_lock(&r->lock);
    r->playing = false;
    mew4g_mutex_unlock(&r->lock);
    reader_stop_worker(r);
    // CWMFDecoder::Close (FUN_007187d0) calls Stop and then blocks on the
    // decoder's async event until OnStatus(WMT_STOPPED) arrives, so the status
    // has to be delivered even when playback already reached EOF.
    reader_status(r, WMT_STOPPED_, S_OK_);
    return S_OK_;
}

i32 MEW4GAPI reader_Pause(Reader* r) {
    mew4g_mutex_lock(&r->lock);
    if (!r->playing) {
        mew4g_mutex_unlock(&r->lock);
        return E_UNEXPECTED_;
    }
    if (!r->paused) {
        r->paused_at_us = now_us();
        r->paused = true;
        mew4g_cond_broadcast(&r->cond);
    }
    mew4g_mutex_unlock(&r->lock);
    return S_OK_;
}

i32 MEW4GAPI reader_Resume(Reader* r) {
    mew4g_mutex_lock(&r->lock);
    if (!r->playing) {
        mew4g_mutex_unlock(&r->lock);
        return E_UNEXPECTED_;
    }
    if (r->paused) {
        if (r->start_wall_us)
            r->start_wall_us += now_us() - r->paused_at_us;
        r->paused = false;
        mew4g_cond_broadcast(&r->cond);
    }
    mew4g_mutex_unlock(&r->lock);
    return S_OK_;
}

// ---------------------------------------------------------------------------
// IWMReaderAdvanced
// ---------------------------------------------------------------------------

i32 MEW4GAPI adv_QueryInterface(AdvancedView* v, const GUID* iid, void** out) {
    return reader_qi(v->reader, iid, out);
}
u32 MEW4GAPI adv_AddRef(AdvancedView* v) {
    return reader_addref(v->reader);
}
u32 MEW4GAPI adv_Release(AdvancedView* v) {
    return reader_release(v->reader);
}

i32 MEW4GAPI adv_SetUserProvidedClock(InterfaceView* v, u32 enabled) {
    Reader* r = v->reader;
    (void)r;
    mew4g_mutex_lock(&r->lock);
    r->user_clock = enabled != 0;
    if (r->user_clock) {
        r->clock_set = false;
        r->clock_ms = r->start_ms;
    }
    mew4g_cond_broadcast(&r->cond);
    mew4g_mutex_unlock(&r->lock);
    return S_OK_;
}

i32 MEW4GAPI adv_GetUserProvidedClock(InterfaceView* v, u32* enabled) {
    Reader* r = v->reader;
    (void)r;
    if (!enabled)
        return E_POINTER_;
    *enabled = r->user_clock;
    return S_OK_;
}

i32 MEW4GAPI adv_DeliverTime(InterfaceView* v, u64 time) {
    Reader* r = v->reader;
    (void)r;
    mew4g_mutex_lock(&r->lock);
    if (!r->clock_set)
        LOG_DEBUG("wmvcore: user clock begins at %llu ms", (unsigned long long)(time / 10000ull));
    r->clock_ms = time / 10000ull;
    r->clock_set = true;
    mew4g_cond_broadcast(&r->cond);
    mew4g_mutex_unlock(&r->lock);
    return S_OK_;
}

i32 MEW4GAPI adv_SetManualStreamSelection(InterfaceView* v, u32 manual) {
    Reader* r = v->reader;
    (void)r;
    r->manual_selection = manual != 0;
    return S_OK_;
}

i32 MEW4GAPI adv_GetManualStreamSelection(InterfaceView* v, u32* manual) {
    Reader* r = v->reader;
    (void)r;
    if (!manual)
        return E_POINTER_;
    *manual = r->manual_selection;
    return S_OK_;
}

i32 MEW4GAPI adv_SetStreamsSelected(InterfaceView* v, u16 count, u16* numbers, i32* selections) {
    Reader* r = v->reader;
    if (count && (!numbers || !selections))
        return E_POINTER_;
    LOG_DEBUG("wmvcore: engine selected %u stream(s)", count);
    mew4g_mutex_lock(&r->lock);
    for (u16 i = 0; i < count; i++) {
        i32 sel = selections[i];
        if (numbers[i] == 1 && r->media.has_video) {
            r->video_on = sel != WMT_OFF_;
            LOG_DEBUG("wmvcore: engine %s video stream 1", r->video_on ? "selected" : "disabled");
        } else if (numbers[i] == 2 && r->media.has_audio) {
            r->audio_on = sel != WMT_OFF_;
            LOG_DEBUG("wmvcore: engine %s audio stream 2", r->audio_on ? "selected" : "disabled");
        } else {
            continue; // unknown stream number
        }
        u32 idx = (numbers[i] == 1) ? 0 : 1;
        r->stream_selection[idx] = sel;
    }
    mew4g_mutex_unlock(&r->lock);
    return S_OK_;
}

i32 MEW4GAPI adv_GetStreamSelected(InterfaceView* v, u16 number, i32* selection) {
    Reader* r = v->reader;
    (void)r;
    if (!selection)
        return E_POINTER_;
    if (number == 1 && r->media.has_video)
        *selection = r->video_on ? WMT_ON_ : WMT_OFF_;
    else if (number == 2 && r->media.has_audio)
        *selection = r->audio_on ? WMT_ON_ : WMT_OFF_;
    else
        return E_INVALIDARG_;
    return S_OK_;
}

i32 MEW4GAPI adv_SetReceiveSelectionCallbacks(InterfaceView* v, u32 enabled) {
    Reader* r = v->reader;
    (void)r;
    r->receive_selection = enabled != 0;
    return S_OK_;
}

i32 MEW4GAPI adv_GetReceiveSelectionCallbacks(InterfaceView* v, u32* enabled) {
    Reader* r = v->reader;
    (void)r;
    if (!enabled)
        return E_POINTER_;
    *enabled = r->receive_selection;
    return S_OK_;
}

// Stream numbers are 1-based and only 1 and 2 exist, so an unknown number has
// to be rejected instead of being folded onto stream 1 or 2.
static bool stream_index(u16 number, u32* index) {
    if (number < 1 || number > 2)
        return false;
    *index = (u32)(number - 1);
    return true;
}

i32 MEW4GAPI adv_SetReceiveStreamSamples(InterfaceView* v, u16 number, u32 enabled) {
    Reader* r = v->reader;
    u32 idx = 0;
    if (!stream_index(number, &idx))
        return E_INVALIDARG_;
    r->receive_stream_samples[idx] = enabled != 0;
    return S_OK_;
}

i32 MEW4GAPI adv_GetReceiveStreamSamples(InterfaceView* v, u16 number, u32* enabled) {
    Reader* r = v->reader;
    if (!enabled)
        return E_POINTER_;
    u32 idx = 0;
    if (!stream_index(number, &idx))
        return E_INVALIDARG_;
    *enabled = r->receive_stream_samples[idx];
    return S_OK_;
}

i32 MEW4GAPI adv_SetAllocateForOutput(InterfaceView* v, u32 output, u32 allocate) {
    Reader* r = v->reader;
    (void)r;
    if (output > 1)
        return E_INVALIDARG_;
    r->allocate_output[output] = allocate != 0;
    LOG_DEBUG("wmvcore: engine %s its own buffers for output %u",
             allocate ? "allocates" : "does not allocate", output);
    return S_OK_;
}

i32 MEW4GAPI adv_GetAllocateForOutput(InterfaceView* v, u32 output, u32* allocate) {
    Reader* r = v->reader;
    (void)r;
    if (!allocate)
        return E_POINTER_;
    if (output > 1)
        return E_INVALIDARG_;
    *allocate = r->allocate_output[output];
    return S_OK_;
}

i32 MEW4GAPI adv_SetAllocateForStream(InterfaceView* v, u16 number, u32 allocate) {
    Reader* r = v->reader;
    u32 idx = 0;
    if (!stream_index(number, &idx))
        return E_INVALIDARG_;
    r->allocate_stream[idx] = allocate != 0;
    LOG_DEBUG("wmvcore: engine %s its own buffers for stream %u",
             allocate ? "allocates" : "does not allocate", number);
    return S_OK_;
}

i32 MEW4GAPI adv_GetAllocateForStream(InterfaceView* v, u16 number, u32* allocate) {
    Reader* r = v->reader;
    if (!allocate)
        return E_POINTER_;
    u32 idx = 0;
    if (!stream_index(number, &idx))
        return E_INVALIDARG_;
    *allocate = r->allocate_stream[idx];
    return S_OK_;
}

i32 MEW4GAPI adv_SetClientInfo(InterfaceView* v, void* info) {
    Reader* r = v->reader;
    (void)r;
    (void)r;
    (void)info;
    return S_OK_;
}

i32 MEW4GAPI adv_GetMaxOutputSampleSize(InterfaceView* v, u32, u32* size) {
    Reader* r = v->reader;
    (void)r;
    (void)r;
    if (!size)
        return E_POINTER_;
    *size = MAX_SAMPLE_SIZE_;
    return S_OK_;
}

i32 MEW4GAPI adv_GetMaxStreamSampleSize(InterfaceView* v, u16, u32* size) {
    Reader* r = v->reader;
    (void)r;
    (void)r;
    if (!size)
        return E_POINTER_;
    *size = MAX_SAMPLE_SIZE_;
    return S_OK_;
}

i32 MEW4GAPI adv_NotifyLateDelivery(Reader*, u64) {
    return S_OK_;
}

// ---------------------------------------------------------------------------
// IWMReaderAdvanced2
// ---------------------------------------------------------------------------

i32 MEW4GAPI adv2_QueryInterface(Advanced2View* v, const GUID* iid, void** out) {
    return reader_qi(v->reader, iid, out);
}
u32 MEW4GAPI adv2_AddRef(Advanced2View* v) {
    return reader_addref(v->reader);
}
u32 MEW4GAPI adv2_Release(Advanced2View* v) {
    return reader_release(v->reader);
}

i32 MEW4GAPI adv2_SetPlayMode(InterfaceView* v, u32 mode) {
    Reader* r = v->reader;
    (void)r;
    r->play_mode = mode;
    return S_OK_;
}

i32 MEW4GAPI adv2_GetPlayMode(InterfaceView* v, u32* mode) {
    Reader* r = v->reader;
    if (!mode)
        return E_POINTER_;
    // Report the mode SetPlayMode stored; AUTOSELECT would tell the engine its
    // download/local choice was ignored.
    *mode = r->play_mode ? r->play_mode : WMT_PLAY_MODE_AUTOSELECT_;
    return S_OK_;
}

i32 MEW4GAPI adv2_GetBufferProgress(InterfaceView* v, u32* percent, u64* downloaded) {
    Reader* r = v->reader;
    (void)r;
    if (percent)
        *percent = 100;
    if (downloaded)
        *downloaded = 0;
    return S_OK_;
}

i32 MEW4GAPI adv2_GetDownloadProgress(InterfaceView* v, u32* percent, u64* downloaded,
                                      u64* download_time) {
    Reader* r = v->reader;
    (void)r;
    if (download_time)
        *download_time = 0;
    return adv2_GetBufferProgress(v, percent, downloaded);
}

i32 MEW4GAPI adv2_GetSaveAsProgress(Reader*, u32* percent) {
    if (percent)
        *percent = 0;
    return S_OK_;
}

i32 MEW4GAPI adv2_GetProtocolName(Reader*, u16* name, u32* len) {
    if (len)
        *len = 0;
    if (name)
        name[0] = 0;
    return S_OK_;
}

i32 MEW4GAPI adv2_StartAtMarker(InterfaceView* v, u16 marker, u64 duration,
                                float rate, void* ctx) {
    Reader* r = v->reader;
    (void)r;
    (void)marker;
    return reader_Start(r, 0, duration, rate, ctx);
}

i32 MEW4GAPI adv2_Preroll(Reader*, u64, u64, float) {
    return S_OK_;
}

i32 MEW4GAPI adv2_SetLogClientID(Reader*, u32) {
    return S_OK_;
}

i32 MEW4GAPI adv2_GetLogClientID(Reader*, u32* enabled) {
    if (enabled)
        *enabled = 0;
    return S_OK_;
}

// ---------------------------------------------------------------------------
// IWMHeaderInfo family
// ---------------------------------------------------------------------------

// Attributes the engine asks the reader for. It does not take the frame
// geometry from the output media type: CWMFDecoder reads WM/VideoWidth and
// WM/VideoHeight from the header and sizes its frame buffer from them, so a
// reader that reports no attributes leaves it with a hardcoded 1280x720
// buffer that no decoded frame can ever fill and the picture never appears.
struct HeaderAttrValue {
    u32 type;
    u32 size;
    u64 value;
};

bool header_attribute_lookup(Reader* r, const u16* name, HeaderAttrValue* out) {
    char key[64];
    if (!name || utf16_to_utf8(name, -1, key, (i32)sizeof(key)) < 0)
        return false;
    const Media& m = r->media;
    if (!strcmp(key, "WM/VideoWidth")) {
        out->type = WMT_TYPE_DWORD_;
        out->size = 4;
        out->value = m.width;
        return true;
    }
    if (!strcmp(key, "WM/VideoHeight")) {
        out->type = WMT_TYPE_DWORD_;
        out->size = 4;
        out->value = m.height;
        return true;
    }
    if (!strcmp(key, "WM/VideoFrameRate")) {
        out->type = WMT_TYPE_DWORD_;
        out->size = 4;
        out->value = (u32)(m.fps + 0.5);
        return true;
    }
    if (!strcmp(key, "Duration")) {
        out->type = WMT_TYPE_QWORD_;
        out->size = 8;
        out->value = (u64)m.duration_ms * 10000ull;
        return true;
    }
    if (!strcmp(key, "NumberOfFrames")) {
        out->type = WMT_TYPE_DWORD_;
        out->size = 4;
        out->value = (u32)((double)m.duration_ms * m.fps / 1000.0);
        return true;
    }
    if (!strcmp(key, "Seekable")) {
        out->type = WMT_TYPE_BOOL_;
        out->size = 4;
        out->value = 1;
        return true;
    }
    return false;
}

u16 header_attribute_count() {
    return 6;
}

const char* header_attribute_name(u16 index) {
    static const char* names[] = {"WM/VideoWidth",  "WM/VideoHeight", "WM/VideoFrameRate",
                                  "Duration",       "NumberOfFrames", "Seekable"};
    return index < 6 ? names[index] : nullptr;
}

i32 MEW4GAPI hi_GetAttributeCount(Reader*, u16, u16* count) {
    if (!count)
        return E_POINTER_;
    *count = header_attribute_count();
    return S_OK_;
}

// The engine treats NS_E_INVALID_NAME as "this attribute does not exist", so an
// attribute it does not know must report exactly that instead of E_NOTIMPL:
// E_NOTIMPL aborts CWMFDecoder::Open and the movie never plays.
i32 MEW4GAPI hi_GetAttributeByName(HeaderInfoView* v, u16* stream, const u16* name,
                                  u32* type, void* value, u16* value_len) {
    HeaderAttrValue attr;
    if (stream)
        *stream = 0;
    if (!header_attribute_lookup(v->reader, name, &attr) || !value_len) {
        if (type)
            *type = 0;
        if (value_len)
            *value_len = 0;
        return NS_E_INVALID_NAME_;
    }
    if (type)
        *type = attr.type;
    if (!value) {
        *value_len = (u16)attr.size;
        return S_OK_;
    }
    if (*value_len < attr.size) {
        *value_len = (u16)attr.size;
        return ASF_E_BUFFERTOOSMALL_;
    }
    memcpy(value, &attr.value, attr.size);
    *value_len = (u16)attr.size;
    return S_OK_;
}

i32 MEW4GAPI hi_GetAttributeByIndex(HeaderInfoView* v, u16 index, u16* stream, u16* name,
                                   u16* name_len, u32* type, void* value, u16* value_len) {
    const char* key = header_attribute_name(index);
    HeaderAttrValue attr;
    u16 name_cap = name_len ? *name_len : 0;
    u16 value_cap = value_len ? *value_len : 0;
    if (stream)
        *stream = 0;
    if (type)
        *type = 0;
    if (name_len)
        *name_len = 0;
    if (value_len)
        *value_len = 0;
    if (!key)
        return E_INVALIDARG_;
    u16 wide[64];
    i32 wide_len = utf8_to_utf16(key, -1, wide, (i32)(sizeof(wide) / sizeof(wide[0])));
    if (wide_len <= 0 || wide_len >= (i32)(sizeof(wide) / sizeof(wide[0])))
        return E_FAIL_;
    u16 name_units = (u16)(wide_len + 1); // includes NUL terminator
    attr.value = 0;
    if (!header_attribute_lookup(v->reader, wide, &attr))
        return E_FAIL_;
    if (name_len)
        *name_len = name_units;
    if (type)
        *type = attr.type;
    if (name) {
        if (!name_len || name_cap < name_units)
            return ASF_E_BUFFERTOOSMALL_;
        memcpy(name, wide, (usize)name_units * sizeof(u16));
    }
    if (value_len)
        *value_len = (u16)attr.size;
    if (!value)
        return S_OK_;
    if (!value_len || value_cap < attr.size)
        return ASF_E_BUFFERTOOSMALL_;
    memcpy(value, &attr.value, attr.size);
    return S_OK_;
}

i32 MEW4GAPI hi_GetAttributeCountEx(Reader*, u16, u16* count) {
    if (!count)
        return E_POINTER_;
    *count = header_attribute_count();
    return S_OK_;
}

i32 MEW4GAPI hi_GetMarkerCount(Reader*, u16* count) {
    if (!count)
        return E_POINTER_;
    *count = 0;
    return S_OK_;
}

i32 MEW4GAPI hi_GetScriptCount(Reader*, u16* count) {
    if (!count)
        return E_POINTER_;
    *count = 0;
    return S_OK_;
}

i32 MEW4GAPI hi_GetCodecInfoCount(Reader*, u32* count) {
    if (!count)
        return E_POINTER_;
    *count = 0;
    return S_OK_;
}

// The engine hands its cutscenes to the reader as an in-memory IStream (it
// wraps the file bytes itself instead of passing a URL), so OpenStream pulls
// the whole stream out and decodes the movie from that buffer.
typedef i32(MEW4GAPI* StreamRead)(void*, void*, u32, u32*);
typedef i32(MEW4GAPI* StreamSeek)(void*, u32, u32, u32, u64*);

i32 MEW4GAPI adv2_OpenStream(InterfaceView* v, void* stream, void* callback,
                             void* context) {
    Reader* r = v->reader;
    if (!stream)
        return E_INVALIDARG_;

    reader_stop_worker(r);
    media_close(&r->media);

    // The stream only needs Read (slot 3) and Seek (slot 5); a stream that
    // does not expose them is treated like the unplayable-file case below.
    void** vt = *(void***)stream;
    u8* data = nullptr;
    size_t len = 0;
    size_t cap = 0;
    bool read_ok = vt && vt[3] && vt[5];
    if (read_ok) {
        {
            GuestCallFp fp;
            ((StreamSeek)vt[5])(stream, 0, 0, 0, nullptr); // STREAM_SEEK_SET
        }
        for (;;) {
            if (len == cap) {
                size_t want = cap ? cap * 2 : 65536;
                u8* grown = (u8*)realloc(data, want);
                if (!grown) {
                    read_ok = false;
                    break;
                }
                data = grown;
                cap = want;
            }
            u32 got = 0;
            i32 hr;
            {
                GuestCallFp fp;
                hr = ((StreamRead)vt[3])(stream, data + len, (u32)(cap - len), &got);
            }
            if (hr < 0 || got > cap - len) {
                read_ok = false;
                break;
            }
            len += got;
            if (got == 0)
                break;
        }
    }

    reader_callback_addref(callback);
    mew4g_mutex_lock(&r->lock);
    void* old_callback = r->callback;
    r->callback = callback;
    r->context = context;
    r->opened = false;
    r->media_ok = false;
    r->playing = false;
    r->paused = false;
    r->eof_sent = false;
    r->user_clock = false;
    r->clock_set = false;
    reader_reset_outputs(r);
    snprintf(r->path, sizeof(r->path), "(memory stream)");
    mew4g_mutex_unlock(&r->lock);
    reader_callback_release(old_callback);

    bool ok = false;
    if (read_ok && len > 0)
        ok = media_start_memory(&r->media, data, len, 0);
    else
        free(data);
    if (!read_ok || len == 0)
        LOG_WARN("wmvcore: OpenStream could not read the movie stream");
    else if (!ok)
        LOG_WARN("wmvcore: cannot decode memory stream (%zu bytes)", len);

    mew4g_mutex_lock(&r->lock);
    r->opened = true;
    r->media_ok = ok;
    if (ok) {
        if (r->media.has_video) {
            r->video_out = WMV_VIDEO_OUT;
            r->video_on = true;
        }
        if (r->media.has_audio) {
            r->audio_out = r->video_on ? WMV_AUDIO_OUT : WMV_VIDEO_OUT;
            r->audio_on = true;
        }
    }
    mew4g_mutex_unlock(&r->lock);

    if (ok) {
        LOG_DEBUG("wmvcore: opened memory stream (%zu bytes, %ux%u, %.3f fps, %u ms, %d ch audio "
                 "at %u Hz)",
                 len, r->media.width, r->media.height, r->media.fps, r->media.duration_ms,
                 r->media.audio_channels, r->media.audio_rate);
    }
    reader_status(r, WMT_OPENED_, S_OK_);
    return S_OK_;
}

// ---------------------------------------------------------------------------
// Interface lookup
// ---------------------------------------------------------------------------

i32 reader_qi(Reader* r, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IWMReader_)) {
        *out = r;
        reader_addref(r);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IWMReaderAdvanced_)) {
        *out = &r->advanced;
        reader_addref(r);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IWMReaderAdvanced2_)) {
        *out = &r->advanced2;
        reader_addref(r);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IWMHeaderInfo_)) {
        *out = &r->header;
        reader_addref(r);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IWMHeaderInfo2_)) {
        *out = &r->header2;
        reader_addref(r);
        return S_OK_;
    }
    if (guid_eq(iid, &IID_IWMHeaderInfo3_)) {
        *out = &r->header3;
        reader_addref(r);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

// ---------------------------------------------------------------------------
// Sync reader
// ---------------------------------------------------------------------------

struct SyncReader {
    void** vtbl;
    u32 refs;
    Media media;
    char path[1024];
    bool opened;
    bool media_ok;
    u32 video_out;
    u32 audio_out;
    bool video_on;
    bool audio_on;
    bool read_stream_samples[2];
    i32 stream_selection[2];
    u64 range_start_ms;
    u64 range_end_ms;
    u32 loaded_start_ms;
    const VideoFrame* cur_video;
    const AudioPacket* cur_audio;
};

u32 sync_addref(SyncReader* s) {
    return __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
}

u32 sync_release(SyncReader* s) {
    u32 refs = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (refs)
        return refs;
    if (s->cur_video)
        free_video(s->cur_video);
    if (s->cur_audio)
        free_audio(s->cur_audio);
    media_close(&s->media);
    free(s);
    return 0;
}

i32 sync_qi(SyncReader* s, const GUID* iid, void** out) {
    if (!out)
        return E_POINTER_;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IWMSyncReader_)) {
        *out = s;
        sync_addref(s);
        return S_OK_;
    }
    *out = nullptr;
    return E_NOINTERFACE_;
}

void sync_drop_frames(SyncReader* s) {
    if (s->cur_video) {
        free_video(s->cur_video);
        s->cur_video = nullptr;
    }
    if (s->cur_audio) {
        free_audio(s->cur_audio);
        s->cur_audio = nullptr;
    }
}

bool sync_restart(SyncReader* s, u32 seek_ms) {
    sync_drop_frames(s);
    if (!s->media_ok)
        return false;
    if (!media_restart(&s->media, s->path, seek_ms)) {
        s->media_ok = false;
        return false;
    }
    s->loaded_start_ms = seek_ms;
    return true;
}

i32 MEW4GAPI sync_QueryInterface(SyncReader* s, const GUID* iid, void** out) {
    return sync_qi(s, iid, out);
}
u32 MEW4GAPI sync_AddRef(SyncReader* s) {
    return sync_addref(s);
}
u32 MEW4GAPI sync_Release(SyncReader* s) {
    return sync_release(s);
}

i32 MEW4GAPI sync_Open(SyncReader* s, const u16* url) {
    sync_drop_frames(s);
    media_close(&s->media);
    s->opened = false;
    s->media_ok = false;
    s->video_on = false;
    s->audio_on = false;
    s->range_start_ms = 0;
    s->range_end_ms = 0;
    s->loaded_start_ms = 0;
    s->path[0] = 0;

    bool resolved = resolve_media_path(url, s->path, sizeof(s->path));
    bool ok = resolved && media_open(&s->media, s->path);
    if (!ok) {
        LOG_WARN("wmvcore: sync reader cannot decode %s", resolved ? s->path : "(unresolved)");
        media_close(&s->media);
    }
    s->media_ok = ok;
    if (ok) {
        if (s->media.has_video) {
            s->video_out = WMV_VIDEO_OUT;
            s->video_on = true;
        }
        if (s->media.has_audio) {
            s->audio_out = s->video_on ? WMV_AUDIO_OUT : WMV_VIDEO_OUT;
            s->audio_on = true;
        }
    }
    s->opened = true;
    return S_OK_;
}

i32 MEW4GAPI sync_Close(SyncReader* s) {
    sync_drop_frames(s);
    media_close(&s->media);
    s->opened = false;
    s->media_ok = false;
    return S_OK_;
}

// QWORD start, QWORD duration
i32 MEW4GAPI sync_SetRange(SyncReader* s, u64 start, u64 duration) {
    s->range_start_ms = start / 10000ull;
    s->range_end_ms = duration ? (s->range_start_ms + duration / 10000ull) : 0;
    u32 seek = (u32)s->range_start_ms;
    if (seek != s->loaded_start_ms)
        sync_restart(s, seek);
    return S_OK_;
}

i32 MEW4GAPI sync_SetRangeByFrame(SyncReader* s, u16 stream, u64 first, i64 count) {
    (void)stream;
    if (!s->opened)
        return E_UNEXPECTED_;
    if (!first || count < 0 || (count && (u64)count > ~0ull - (first - 1)))
        return E_INVALIDARG_;
    double fps = s->media.fps > 0.0 ? s->media.fps : 30.0;
    double start = (double)(first - 1) * 1000.0 / fps;
    double end = count ? (double)(first - 1 + (u64)count) * 1000.0 / fps : 0.0;
    if (start > 0xffffffffu || (count && end > 0xffffffffu))
        return E_INVALIDARG_;
    s->range_start_ms = (u64)start;
    s->range_end_ms = count ? (u64)(end + 0.999999) : 0;
    sync_restart(s, (u32)s->range_start_ms);
    return S_OK_;
}

i32 MEW4GAPI sync_GetNextSample(SyncReader* s, u16 wStreamNum, SampleBuffer** buffer, u64* time,
                                u64* duration, u32* flags, u32* out_num, u16* stream_num) {
    if (!buffer || !time || !duration)
        return E_POINTER_;
    *buffer = nullptr;
    if (!s->opened)
        return E_UNEXPECTED_;
    if (wStreamNum != 0 && wStreamNum != 1 && wStreamNum != 2)
        return E_INVALIDARG_;
    if (!s->media_ok)
        return NS_E_NO_MORE_SAMPLES_;

    HostCallFp fp;
    bool want_video = s->video_on && (wStreamNum == 0 || wStreamNum == 1);
    bool want_audio = s->audio_on && (wStreamNum == 0 || wStreamNum == 2);

    for (;;) {
        if (s->cur_video && !s->video_on) {
            free_video(s->cur_video);
            s->cur_video = nullptr;
        }
        if (s->cur_audio && !s->audio_on) {
            free_audio(s->cur_audio);
            s->cur_audio = nullptr;
        }
        s->media.want_video = s->video_on;
        s->media.want_audio = s->audio_on;
        if (!s->video_on) while (const VideoFrame* f = media_next_video(&s->media)) free_video(f);
        if (!s->audio_on) while (const AudioPacket* a = media_next_audio(&s->media)) free_audio(a);
        if (!s->cur_video && want_video)
            s->cur_video = media_next_video(&s->media);
        if (!s->cur_audio && want_audio)
            s->cur_audio = media_next_audio(&s->media);

        bool have_video = want_video && s->cur_video != nullptr;
        bool have_audio = want_audio && s->cur_audio != nullptr;

        if (!have_video && !have_audio) {
            if ((!want_video && !want_audio) || s->media.drained || media_finished(&s->media))
                return s->media.failed ? E_FAIL_ : NS_E_NO_MORE_SAMPLES_;
            continue;
        }

        u64 vtime = have_video ? (u64)s->cur_video->playms : ~0ull;
        u64 atime = have_audio ? (u64)s->cur_audio->playms : ~0ull;
        bool take_video = vtime <= atime;
        u64 stamp = take_video ? vtime : atime;

        if (stamp < s->range_start_ms) {
            if (take_video) {
                free_video(s->cur_video);
                s->cur_video = nullptr;
            } else {
                free_audio(s->cur_audio);
                s->cur_audio = nullptr;
            }
            continue;
        }
        if (s->range_end_ms && stamp >= s->range_end_ms)
            return NS_E_NO_MORE_SAMPLES_;

        if (take_video) {
            const VideoFrame* f = s->cur_video;
            s->cur_video = nullptr;
            SampleBuffer* sb = sample_buffer_create(video_frame_size(f->width, f->height, s->media.yuv));
            if (!sb) {
                free_video(f);
                return E_OUTOFMEMORY_;
            }
            if (!fill_video_frame(sb->data, f, s->media.yuv)) {
                sample_Release(sb);
                free_video(f);
                return E_FAIL_;
            }
            double fps = f->fps > 0.0 ? f->fps : (s->media.fps > 0.0 ? s->media.fps : 30.0);
            *time = (u64)f->playms * 10000ull;
            *duration = (u64)(10000000.0 / fps);
            if (flags)
                *flags = WM_SF_CLEANPOINT_;
            if (out_num)
                *out_num = s->video_out;
            if (stream_num)
                *stream_num = 1;
            *buffer = sb;
            free_video(f);
            return S_OK_;
        }

        const AudioPacket* a = s->cur_audio;
        s->cur_audio = nullptr;
        u32 frames = a->frames > 0 ? (u32)a->frames : 0;
        u32 channels = a->channels > 0 ? (u32)a->channels : 0;
        SampleBuffer* sb = sample_buffer_create(frames * channels * 2);
        if (!sb) {
            free_audio(a);
            return E_OUTOFMEMORY_;
        }
        i16* dst = (i16*)sb->data;
        u32 count = frames * channels;
        for (u32 i = 0; i < count; i++)
            dst[i] = float_to_s16(a->samples[i]);
        *time = (u64)a->playms * 10000ull;
        *duration = a->freq > 0 ? ((u64)frames * 10000000ull / (u64)a->freq) : 0;
        if (flags)
            *flags = WM_SF_CLEANPOINT_;
        if (out_num)
            *out_num = s->audio_out;
        if (stream_num)
            *stream_num = 2;
        *buffer = sb;
        free_audio(a);
        return S_OK_;
    }
}

i32 MEW4GAPI sync_SetReadStreamSamples(SyncReader* s, u16 number, u32 compressed) {
    if (number == 1)
        s->read_stream_samples[0] = compressed != 0;
    else if (number == 2)
        s->read_stream_samples[1] = compressed != 0;
    else
        return E_INVALIDARG_;
    return S_OK_;
}

i32 MEW4GAPI sync_GetReadStreamSamples(SyncReader* s, u16 number, u32* compressed) {
    if (!compressed)
        return E_POINTER_;
    if (number == 1)
        *compressed = s->read_stream_samples[0];
    else if (number == 2)
        *compressed = s->read_stream_samples[1];
    else
        return E_INVALIDARG_;
    return S_OK_;
}

i32 MEW4GAPI sync_GetOutputCount(SyncReader* s, u32* count) {
    if (!count)
        return E_POINTER_;
    u32 n = 0;
    if (s->media_ok) {
        if (s->media.has_video)
            n++;
        if (s->media.has_audio)
            n++;
    }
    *count = n;
    return S_OK_;
}

i32 MEW4GAPI sync_GetOutputProps(SyncReader* s, u32 output, MediaProps** props) {
    if (!props)
        return E_POINTER_;
    *props = nullptr;
    if (!s->media_ok)
        return E_INVALIDARG_;
    MediaProps* p = props_create();
    if (!p)
        return E_OUTOFMEMORY_;
    if (s->media.has_video && output == s->video_out)
        props_set_video(p, s->media.width, s->media.height, s->media.yuv);
    else if (s->media.has_audio && output == s->audio_out)
        props_set_audio(p, s->media.audio_channels, s->media.audio_rate);
    else {
        free(p);
        return E_INVALIDARG_;
    }
    *props = p;
    return S_OK_;
}

i32 MEW4GAPI sync_SetOutputProps(SyncReader* s, u32 output, MediaProps* props) {
    if (!props)
        return E_POINTER_;
    if (s->media_ok && s->media.has_video && output == s->video_out) {
        bool yuv;
        if (!props_video_format(props, &s->media, &yuv))
            return E_INVALIDARG_;
        s->media.yuv = yuv;
        return S_OK_;
    }
    if (s->media_ok && s->media.has_audio && output == s->audio_out)
        return S_OK_;
    return E_INVALIDARG_;
}

i32 MEW4GAPI sync_GetOutputFormatCount(SyncReader* s, u32 output, u32* count) {
    if (!count)
        return E_POINTER_;
    *count = 0;
    if (!s->media_ok)
        return S_OK_;
    if (s->media.has_video && output == s->video_out)
        *count = s->media.default_yuv ? 2 : 1;
    else if (s->media.has_audio && output == s->audio_out)
        *count = 1;
    return S_OK_;
}

i32 MEW4GAPI sync_GetOutputFormat(SyncReader* s, u32 output, u32 index, MediaProps** props) {
    if (!props)
        return E_POINTER_;
    *props = nullptr;
    if (!s->media_ok)
        return E_INVALIDARG_;
    MediaProps* p = props_create();
    if (!p)
        return E_OUTOFMEMORY_;
    u32 video_formats = s->media.default_yuv ? 2 : 1;
    if (s->media.has_video && output == s->video_out && index < video_formats)
        props_set_video(p, s->media.width, s->media.height,
                        index == 0 ? s->media.default_yuv : !s->media.default_yuv);
    else if (s->media.has_audio && output == s->audio_out && index == 0)
        props_set_audio(p, s->media.audio_channels, s->media.audio_rate);
    else {
        free(p);
        return E_INVALIDARG_;
    }
    *props = p;
    return S_OK_;
}

i32 MEW4GAPI sync_GetOutputNumberForStream(SyncReader* s, u16 stream, u32* output) {
    if (!output)
        return E_POINTER_;
    if (stream == 1 && s->media.has_video)
        *output = s->video_out;
    else if (stream == 2 && s->media.has_audio)
        *output = s->audio_out;
    else
        return E_INVALIDARG_;
    return S_OK_;
}

i32 MEW4GAPI sync_GetStreamNumberForOutput(SyncReader* s, u32 output, u16* stream) {
    if (!stream)
        return E_POINTER_;
    if (s->media.has_video && output == s->video_out)
        *stream = 1;
    else if (s->media.has_audio && output == s->audio_out)
        *stream = 2;
    else
        return E_INVALIDARG_;
    return S_OK_;
}

i32 MEW4GAPI sync_GetMaxOutputSampleSize(SyncReader*, u32, u32* size) {
    if (!size)
        return E_POINTER_;
    *size = MAX_SAMPLE_SIZE_;
    return S_OK_;
}

i32 MEW4GAPI sync_GetMaxStreamSampleSize(SyncReader*, u16, u32* size) {
    if (!size)
        return E_POINTER_;
    *size = MAX_SAMPLE_SIZE_;
    return S_OK_;
}

// --------------------------------------------------------------------------
// Header info object methods
// --------------------------------------------------------------------------

i32 MEW4GAPI hi_QueryInterface(HeaderInfoView* v, const GUID* iid, void** out) {
    return reader_qi(v->reader, iid, out);
}
u32 MEW4GAPI hi_AddRef(HeaderInfoView* v) {
    return reader_addref(v->reader);
}
u32 MEW4GAPI hi_Release(HeaderInfoView* v) {
    return reader_release(v->reader);
}

// --------------------------------------------------------------------------
// Vtables
// --------------------------------------------------------------------------

void* g_reader_vtbl[] = {
    (void*)&reader_QueryInterface, (void*)&reader_AddRef,   (void*)&reader_Release,
    (void*)&reader_Open,           (void*)&reader_Close,    (void*)&reader_GetOutputCount,
    (void*)&reader_GetOutputProps, (void*)&reader_SetOutputProps,
    (void*)&reader_GetOutputFormatCount, (void*)&reader_GetOutputFormat,
    (void*)&reader_Start,          (void*)&reader_Stop,     (void*)&reader_Pause,
    (void*)&reader_Resume,
};

void* g_advanced_vtbl[] = {
    (void*)&adv_QueryInterface,               (void*)&adv_AddRef,
    (void*)&adv_Release,                      (void*)&adv_SetUserProvidedClock,
    (void*)&adv_GetUserProvidedClock,         (void*)&adv_DeliverTime,
    (void*)&adv_SetManualStreamSelection,     (void*)&adv_GetManualStreamSelection,
    (void*)&adv_SetStreamsSelected,           (void*)&adv_GetStreamSelected,
    (void*)&adv_SetReceiveSelectionCallbacks, (void*)&adv_GetReceiveSelectionCallbacks,
    (void*)&adv_SetReceiveStreamSamples,      (void*)&adv_GetReceiveStreamSamples,
    (void*)&adv_SetAllocateForOutput,         (void*)&adv_GetAllocateForOutput,
    (void*)&adv_SetAllocateForStream,         (void*)&adv_GetAllocateForStream,
    (void*)&stub8,                            (void*)&adv_SetClientInfo,
    (void*)&adv_GetMaxOutputSampleSize,       (void*)&adv_GetMaxStreamSampleSize,
    (void*)&adv_NotifyLateDelivery,
};

void* g_advanced2_vtbl[] = {
    (void*)&adv2_QueryInterface,              (void*)&adv2_AddRef,
    (void*)&adv2_Release,                     (void*)&adv_SetUserProvidedClock,
    (void*)&adv_GetUserProvidedClock,         (void*)&adv_DeliverTime,
    (void*)&adv_SetManualStreamSelection,     (void*)&adv_GetManualStreamSelection,
    (void*)&adv_SetStreamsSelected,           (void*)&adv_GetStreamSelected,
    (void*)&adv_SetReceiveSelectionCallbacks, (void*)&adv_GetReceiveSelectionCallbacks,
    (void*)&adv_SetReceiveStreamSamples,      (void*)&adv_GetReceiveStreamSamples,
    (void*)&adv_SetAllocateForOutput,         (void*)&adv_GetAllocateForOutput,
    (void*)&adv_SetAllocateForStream,         (void*)&adv_GetAllocateForStream,
    (void*)&stub8,                            (void*)&adv_SetClientInfo,
    (void*)&adv_GetMaxOutputSampleSize,       (void*)&adv_GetMaxStreamSampleSize,
    (void*)&adv_NotifyLateDelivery,           (void*)&adv2_SetPlayMode,
    (void*)&adv2_GetPlayMode,                 (void*)&adv2_GetBufferProgress,
    (void*)&adv2_GetDownloadProgress,         (void*)&adv2_GetSaveAsProgress,
    (void*)&stub8,                            (void*)&adv2_GetProtocolName,
    (void*)&adv2_StartAtMarker,               (void*)&stub24,
    (void*)&stub24,                           (void*)&adv2_Preroll,
    (void*)&adv2_SetLogClientID,              (void*)&adv2_GetLogClientID,
    (void*)&stub4,                            (void*)&adv2_OpenStream,
};

// IWMHeaderInfo family. The stub sizes follow the argument lists of the
// Windows Media Format SDK, e.g. GetAttributeByIndex takes seven arguments
// (32 bytes) and GetCodecInfo eight (36 bytes).
void* g_header_vtbl[] = {
    (void*)&hi_QueryInterface,    (void*)&hi_AddRef,             (void*)&hi_Release,
    (void*)&hi_GetAttributeCount, (void*)&hi_GetAttributeByIndex,
    (void*)&hi_GetAttributeByName, (void*)&stub24,
    (void*)&hi_GetMarkerCount,    (void*)&stub20,
    (void*)&stub16,               (void*)&stub8,                 (void*)&hi_GetScriptCount,
    (void*)&stub28,               (void*)&stub20,                (void*)&stub8,
};

void* g_header2_vtbl[] = {
    (void*)&hi_QueryInterface,    (void*)&hi_AddRef,             (void*)&hi_Release,
    (void*)&hi_GetAttributeCount, (void*)&hi_GetAttributeByIndex,
    (void*)&hi_GetAttributeByName, (void*)&stub24,
    (void*)&hi_GetMarkerCount,    (void*)&stub20,
    (void*)&stub16,               (void*)&stub8,                 (void*)&hi_GetScriptCount,
    (void*)&stub28,               (void*)&stub20,                (void*)&stub8,
    (void*)&hi_GetCodecInfoCount, (void*)&stub36,
};

void* g_header3_vtbl[] = {
    (void*)&hi_QueryInterface,    (void*)&hi_AddRef,             (void*)&hi_Release,
    (void*)&hi_GetAttributeCount, (void*)&hi_GetAttributeByIndex,
    (void*)&hi_GetAttributeByName, (void*)&stub24,
    (void*)&hi_GetMarkerCount,    (void*)&stub20,
    (void*)&stub16,               (void*)&stub8,                 (void*)&hi_GetScriptCount,
    (void*)&stub28,               (void*)&stub20,                (void*)&stub8,
    (void*)&hi_GetCodecInfoCount, (void*)&stub36,                (void*)&hi_GetAttributeCountEx,
    (void*)&stub24,               (void*)&stub36,                (void*)&stub28,
    (void*)&stub32,               (void*)&stub12,                (void*)&stub24,
};

void* g_sync_vtbl[] = {
    (void*)&sync_QueryInterface,       (void*)&sync_AddRef,
    (void*)&sync_Release,              (void*)&sync_Open,
    (void*)&sync_Close,                (void*)&sync_SetRange,
    (void*)&sync_SetRangeByFrame,      (void*)&sync_GetNextSample,
    (void*)&stub16,                    (void*)&stub12,
    (void*)&sync_SetReadStreamSamples, (void*)&sync_GetReadStreamSamples,
    (void*)&stub24,                    (void*)&stub24,
    (void*)&sync_GetOutputCount,       (void*)&sync_GetOutputProps,
    (void*)&sync_SetOutputProps,       (void*)&sync_GetOutputFormatCount,
    (void*)&sync_GetOutputFormat,      (void*)&sync_GetOutputNumberForStream,
    (void*)&sync_GetStreamNumberForOutput, (void*)&sync_GetMaxOutputSampleSize,
    (void*)&sync_GetMaxStreamSampleSize,   (void*)&stub8,
};

void* g_sample_vtbl_[] = {
    (void*)&sample_QueryInterface, (void*)&sample_AddRef,
    (void*)&sample_Release,        (void*)&sample_GetLength,
    (void*)&sample_SetLength,      (void*)&sample_GetMaxLength,
    (void*)&sample_GetBuffer,      (void*)&sample_GetBufferAndLength,
};

void* g_props_vtbl_[] = {
    (void*)&props_QueryInterface,      (void*)&props_AddRef,
    (void*)&props_Release,             (void*)&props_GetType,
    (void*)&props_GetMediaType,        (void*)&props_SetMediaType,
    (void*)&props_GetStreamGroupName,  (void*)&props_GetConnectionName,
};

i32 MEW4GAPI WMCreateReader_impl(void* certificate, u32 rights, void** out) {
    (void)certificate;
    (void)rights;
    if (!out)
        return E_POINTER_;
    Reader* r = (Reader*)calloc(1, sizeof(Reader));
    if (!r)
        return E_OUTOFMEMORY_;
    mew4g_mutex_init(&r->lock, 0);
    mew4g_cond_init(&r->cond);
    r->vtbl = g_reader_vtbl;
    r->refs = 1;
    r->video_out = WMV_NO_OUTPUT;
    r->audio_out = WMV_NO_OUTPUT;
    r->rate = 1.0f;
    r->stream_selection[0] = WMT_ON_;
    r->stream_selection[1] = WMT_ON_;
    r->advanced.vtbl = g_advanced_vtbl;
    r->advanced.reader = r;
    r->advanced2.vtbl = g_advanced2_vtbl;
    r->advanced2.reader = r;
    r->header.vtbl = g_header_vtbl;
    r->header.reader = r;
    r->header2.vtbl = g_header2_vtbl;
    r->header2.reader = r;
    r->header3.vtbl = g_header3_vtbl;
    r->header3.reader = r;
    *out = r;
    return S_OK_;
}

i32 MEW4GAPI WMCreateSyncReader_impl(void* certificate, u32 rights, void** out) {
    (void)certificate;
    (void)rights;
    if (!out)
        return E_POINTER_;
    SyncReader* s = (SyncReader*)calloc(1, sizeof(SyncReader));
    if (!s)
        return E_OUTOFMEMORY_;
    s->vtbl = g_sync_vtbl;
    s->refs = 1;
    s->video_out = WMV_NO_OUTPUT;
    s->audio_out = WMV_NO_OUTPUT;
    s->stream_selection[0] = WMT_ON_;
    s->stream_selection[1] = WMT_ON_;
    *out = s;
    return S_OK_;
}

} // namespace

extern "C" {

i32 MEW4GAPI WMCreateReader(void* certificate, u32 rights, void** out) {
    return WMCreateReader_impl(certificate, rights, out);
}

i32 MEW4GAPI WMCreateSyncReader(void* certificate, u32 rights, void** out) {
    return WMCreateSyncReader_impl(certificate, rights, out);
}

} // extern "C"

static const ModuleExport g_wmvcore_exports[] = {
    {"WMCreateReader", 0, (void*)(uptr)&WMCreateReader, nullptr},
    {"WMCreateSyncReader", 0, (void*)(uptr)&WMCreateSyncReader, nullptr},
};

void wmvcore_init(void) {
    // FFmpeg reports stream details straight to the process output (the wmv3 /
    // vc1 "Extra data: N bits left" notice is logged at AV_LOG_INFO, so the
    // default level prints it). It is noise in the emulator log, and the
    // failures that matter are reported by the reader itself, so drop it all.
    av_log_set_level(AV_LOG_QUIET);
    module_register_builtin("wmvcore.dll", g_wmvcore_exports,
                            (u32)ARRAY_SIZE(g_wmvcore_exports), 0, nullptr);
}

#endif // MEW4G_NO_WMV

