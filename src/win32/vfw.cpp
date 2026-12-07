// msvfw32.dll + avifil32.dll: Video for Windows / AVI surface.
//
// Reading: Chrome Engine titles (Call of Juarez: Gunslinger) use the AVI
// splitter for their WMV cutscenes. mew4g has no codec plumbing on that path,
// but reporting a hard error made the engine abort startup. Present an empty
// video stream instead: the file/stream open successfully, expose one video
// stream with a single black frame, then report end-of-stream from
// AVIStreamRead. The engine continues to its menu after that frame.
//
// Writing: Unreal Engine 3's AviWriter captures with AVIFileOpenW +
// AVIFileCreateStreamW + AVISaveOptions + AVIMakeCompressedStream +
// AVIStreamWrite. With MEW4G_ENABLE_AVIFILE the frames are muxed by the
// vendored FFmpeg into a real AVI file. There is no compressor dialog to show,
// so AVISaveOptions hands back MJPEG at high quality; the encoder is also able
// to write uncompressed BI_RGB frames when the caller asks for DIB/RGB.

#include "win32/vfw.h"
#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <limits.h>
#include <sys/stat.h>

#include <string.h>

#ifndef MEW4G_NO_AVIFILE
// The vendored FFmpeg headers carry no `extern "C"` guards of their own.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libswscale/swscale.h>
}
#endif

#if defined(MEW4G_STATIC_MUSL) && !defined(MEW4G_NO_AVIFILE)
#include <unistd.h>

// libavutil's av_cpu_count() calls sched_getaffinity(). musl implements it in
// affinity.o together with the pthread_getaffinity_np/pthread_setaffinity_np
// wrappers, which would drag musl's pthread implementation into the runtime and
// trip tools/check_no_musl_pthread.sh. FFmpeg only wants the CPU mask, so fill
// it here and keep that object file out of the link.
extern "C" int sched_getaffinity(int pid, usize set_size, void* mask) {
    (void)pid;
    u8* bits = (u8*)mask;
    memset(bits, 0, set_size);
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (cpus < 1)
        cpus = 1;
    for (long i = 0; i < cpus && (usize)i < set_size * 8; i++)
        bits[i / 8] |= (u8)(1u << (i % 8));
    return 0;
}
#endif

namespace {

constexpr u32 kFakeFileMagic = 0x46494c45u;   // "FILE"
constexpr u32 kFakeStreamMagic = 0x5354524du; // "STRM"
constexpr u32 kWriterMagic = 0x41564957u;     // "AVIW"

constexpr u32 kFccVids = 0x73646976u; // 'vids'
constexpr u32 kFccMjpg = 0x47504a4du; // 'MJPG'
constexpr u32 kFccDib = 0x20424944u;  // 'DIB '
constexpr u32 kFccRgb = 0x20424752u;  // 'RGB '

constexpr u32 kOfWrite = 0x0001;
constexpr u32 kOfReadWrite = 0x0002;
constexpr u32 kOfCreate = 0x1000;

constexpr i32 kPointerError = (i32)0x80004003u;
constexpr i32 kAviErrBadHandle = (i32)0x8004406cu;
constexpr i32 kAviErrUnsupported = (i32)0x80044065u;
constexpr i32 kAviErrBadFormat = (i32)0x80044066u;
constexpr i32 kAviErrMemory = (i32)0x80044067u;
constexpr i32 kAviErrBadParam = (i32)0x8004406au;
constexpr i32 kAviErrFileOpen = (i32)0x8004406fu;
constexpr i32 kAviErrNoCompressor = (i32)0x80044071u;

constexpr u32 kAviCompressfValid = 0x00000008u;
constexpr u32 kAviifKeyframe = 0x00000010u;

#ifdef MEW4G_NO_AVIFILE
constexpr bool kWriterAvailable = false;
#else
constexpr bool kWriterAvailable = true;
#endif

struct FakeFile {
    u32 magic;
};

struct FakeStream {
    u32 magic;
};

FakeFile g_fake_file = {kFakeFileMagic};
FakeStream g_fake_stream = {kFakeStreamMagic};

struct AviStreamInfoA {
    u32 fccType;
    u32 fccHandler;
    u32 dwFlags;
    u32 dwCaps;
    u16 wPriority;
    u16 wLanguage;
    u32 dwScale;
    u32 dwRate;
    u32 dwStart;
    u32 dwLength;
    u32 dwInitialFrames;
    u32 dwSuggestedBufferSize;
    u32 dwQuality;
    u32 dwSampleSize;
    i32 rcFrame_left;
    i32 rcFrame_top;
    i32 rcFrame_right;
    i32 rcFrame_bottom;
    u32 dwEditCount;
    u32 dwFormatChangeCount;
    char szName[64];
};

struct BitmapInfoHeader {
    u32 biSize;
    i32 biWidth;
    i32 biHeight;
    u16 biPlanes;
    u16 biBitCount;
    u32 biCompression;
    u32 biSizeImage;
    i32 biXPelsPerMeter;
    i32 biYPelsPerMeter;
    u32 biClrUsed;
    u32 biClrImportant;
};

// AVICOMPRESSOPTIONS: the guest calls AVIMakeCompressedStream with one of these
// and AVISaveOptions hands an allocated copy back.
struct AviCompressOptions {
    u32 fccType;
    u32 fccHandler;
    u32 dwKeyFrameEvery;
    u32 dwQuality;
    u32 dwBytesPerSecond;
    u32 dwFlags;
    void* lpFormat;
    u32 cbFormat;
    void* lpParms;
    u32 cbParms;
    u32 dwInterleaveEvery;
};

// The file and stream handles share a writer, with one reference per handle.
struct AviWriter {
    u32 magic;
    u32 refs;
    // AVIMakeCompressedStream records the caller's compressor choice even in a
    // build without FFmpeg (where no encoder consumes it), so these fields are
    // unconditional.
    u32 handler;
    int quality;
    int keyframe_every;
#ifndef MEW4G_NO_AVIFILE
    AVFormatContext* fmt;
    AVStream* stream;
    AVCodecContext* codec;
    SwsContext* sws;
    AVPixelFormat in_format;
    int width;
    int height;
    int bit_count;
    bool bottom_up;
    int fps_num;
    int fps_den;
    bool header_written;
    bool finished;
    int64_t next_pts;
#endif
};

bool is_fake_stream(void* stream) {
    return stream == &g_fake_stream;
}

bool is_writer(const void* handle) {
    return handle && ((const FakeFile*)handle)->magic == kWriterMagic;
}

#ifndef MEW4G_NO_AVIFILE

AviWriter* writer_open(const char* path) {
    if (!path || !*path)
        return nullptr;
    AviWriter* w = (AviWriter*)calloc(1, sizeof(AviWriter));
    if (!w)
        return nullptr;
    w->magic = kWriterMagic;
    w->refs = 1;
    w->quality = -1;
    w->fps_num = 30;
    w->fps_den = 1;
    HostCallFp fp;
    if (avformat_alloc_output_context2(&w->fmt, nullptr, "avi", path) < 0 || !w->fmt) {
        free(w);
        return nullptr;
    }
    if (avio_open(&w->fmt->pb, path, AVIO_FLAG_WRITE) < 0) {
        avformat_free_context(w->fmt);
        free(w);
        return nullptr;
    }
    LOG_DEBUG("avifil32: writing %s", path);
    return w;
}

i32 writer_create_stream(AviWriter* w, const AviStreamInfoA* info) {
    if (!w || !w->fmt)
        return kAviErrBadHandle;
    if (w->stream)
        return 0;
    if (info) {
        int width = info->rcFrame_right - info->rcFrame_left;
        int height = info->rcFrame_bottom - info->rcFrame_top;
        if (width > 0)
            w->width = width;
        if (height > 0)
            w->height = height;
        if (info->dwRate && info->dwScale) {
            w->fps_num = (int)info->dwRate;
            w->fps_den = (int)info->dwScale;
        }
    }
    w->stream = avformat_new_stream(w->fmt, nullptr);
    if (!w->stream)
        return kAviErrMemory;
    w->stream->time_base = AVRational{w->fps_den, w->fps_num};
    return 0;
}

i32 writer_set_format(AviWriter* w, const void* format, i32 size) {
    HostCallFp fp;
    if (!w || !w->stream)
        return kAviErrBadHandle;
    if (w->header_written)
        return 0;
    if (!format || size < (i32)sizeof(BitmapInfoHeader))
        return kAviErrBadFormat;

    const BitmapInfoHeader* bih = (const BitmapInfoHeader*)format;
    if (bih->biWidth <= 0 || bih->biHeight == 0 || bih->biHeight == INT_MIN ||
        bih->biCompression != 0 || bih->biPlanes != 1)
        return kAviErrBadFormat;
    if (bih->biBitCount != 24 && bih->biBitCount != 32)
        return kAviErrUnsupported;

    u32 handler = w->handler ? w->handler : bih->biCompression;
    bool raw = handler == 0 || handler == kFccDib || handler == kFccRgb;
    if (!raw && handler != kFccMjpg)
        LOG_DEBUG("avifil32: handler %08x has no encoder, using MJPEG", handler);

    w->width = bih->biWidth;
    w->height = bih->biHeight < 0 ? -bih->biHeight : bih->biHeight;
    w->bit_count = bih->biBitCount;
    w->bottom_up = bih->biHeight > 0;
    w->in_format = bih->biBitCount == 32 ? AV_PIX_FMT_BGRA : AV_PIX_FMT_BGR24;

    const AVCodec* codec = avcodec_find_encoder(raw ? AV_CODEC_ID_RAWVIDEO
                                                     : AV_CODEC_ID_MJPEG);
    if (!codec)
        return kAviErrNoCompressor;

    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx)
        return kAviErrMemory;
    ctx->width = w->width;
    ctx->height = w->height;
    ctx->pix_fmt = raw ? w->in_format : AV_PIX_FMT_YUVJ420P;
    ctx->time_base = AVRational{w->fps_den, w->fps_num};
    ctx->framerate = AVRational{w->fps_num, w->fps_den};
    if (w->fmt->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (!raw) {
        ctx->color_range = AVCOL_RANGE_JPEG;
        if (w->keyframe_every > 0)
            ctx->gop_size = w->keyframe_every;
        if (w->quality >= 0) {
            int q = 31 - (w->quality * 31) / 10000;
            if (q < 2)
                q = 2;
            if (q > 31)
                q = 31;
            ctx->global_quality = q * FF_QP2LAMBDA;
            ctx->flags |= AV_CODEC_FLAG_QSCALE;
        }
    }

    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        avcodec_free_context(&ctx);
        return kAviErrNoCompressor;
    }
    if (avcodec_parameters_from_context(w->stream->codecpar, ctx) < 0) {
        avcodec_free_context(&ctx);
        return kAviErrNoCompressor;
    }
    w->stream->codecpar->bits_per_coded_sample = w->bit_count;
    w->stream->time_base = ctx->time_base;
    w->codec = ctx;

    if (avformat_write_header(w->fmt, nullptr) < 0) {
        avcodec_free_context(&w->codec);
        return kAviErrFileOpen;
    }
    w->header_written = true;
    return 0;
}

static i32 writer_encode_frame(AviWriter* w, i32 pts_hint, const u8* base,
                                int row_bytes, int stride, u32 flags,
                                i32* bytes_out);

i32 writer_write(AviWriter* w, i32 start, i32 samples, const void* buffer, i32 length,
                 u32 flags, i32* samples_written, i32* bytes_written) {
    HostCallFp fp;
    if (samples_written)
        *samples_written = 0;
    if (bytes_written)
        *bytes_written = 0;
    if (!w || !w->header_written || !w->codec)
        return kAviErrBadParam;
    if (!buffer || samples <= 0)
        return kAviErrBadParam;

    i64 row_size = (i64)w->width * (w->bit_count / 8);
    i64 stride_size = (row_size + 3) & ~3ll;
    if (stride_size <= 0 || stride_size > INT_MAX || w->height <= 0)
        return kAviErrBadParam;
    i64 frame_bytes = stride_size * w->height;
    if (frame_bytes <= 0 || frame_bytes > INT_MAX)
        return kAviErrBadParam;
    // AVIStreamWrite hands over one buffer holding `samples` frames; encode
    // every frame it contains instead of only the first one.
    i64 available = (i64)length / frame_bytes;
    i64 count = samples < available ? samples : available;
    if (count <= 0)
        return kAviErrBadParam;
    int row_bytes = (int)row_size;
    int stride = (int)stride_size;
    i32 result = 0;
    i32 total_bytes = 0;
    i32 written = 0;
    for (i32 sample = 0; sample < (i32)count; sample++) {
        const u8* base = (const u8*)buffer + (i64)sample * frame_bytes;
        i32 bytes = 0;
        result = writer_encode_frame(w, start >= 0 ? start + sample : -1, base,
                                     row_bytes, stride, flags, &bytes);
        if (result != 0)
            break;
        total_bytes += bytes;
        written++;
    }
    if (result == 0) {
        if (samples_written)
            *samples_written = written;
        if (bytes_written)
            *bytes_written = total_bytes;
    }
    return result;
}

// Encodes one frame whose rows start at `base` (the last row when the buffer is
// bottom-up) and hands back the number of packet bytes written.
static i32 writer_encode_frame(AviWriter* w, i32 pts_hint, const u8* base,
                                int row_bytes, int stride, u32 flags,
                                i32* bytes_out) {
    *bytes_out = 0;
    const u8* first_row = base;
    if (w->bottom_up)
        first_row += (usize)(w->height - 1) * stride;
    int src_stride = w->bottom_up ? -stride : stride;

    AVFrame* frame = av_frame_alloc();
    if (!frame)
        return kAviErrMemory;
    frame->format = w->codec->pix_fmt;
    frame->width = w->width;
    frame->height = w->height;
    if (av_frame_get_buffer(frame, 32) < 0) {
        av_frame_free(&frame);
        return kAviErrMemory;
    }

    if (w->in_format == w->codec->pix_fmt) {
        for (int y = 0; y < w->height; y++)
            memcpy(frame->data[0] + (usize)y * frame->linesize[0],
                   first_row + (i64)y * src_stride, (usize)row_bytes);
    } else {
        w->sws = sws_getCachedContext(w->sws, w->width, w->height, w->in_format,
                                      w->width, w->height, w->codec->pix_fmt,
                                      SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!w->sws) {
            av_frame_free(&frame);
            return kAviErrMemory;
        }
        const u8* src_data[4] = {first_row, nullptr, nullptr, nullptr};
        int src_lines[4] = {src_stride, 0, 0, 0};
        sws_scale(w->sws, src_data, src_lines, 0, w->height, frame->data, frame->linesize);
    }

    int64_t pts = pts_hint >= 0 ? pts_hint : w->next_pts;
    frame->pts = pts;
    if ((flags & kAviifKeyframe) != 0 ||
        (w->keyframe_every > 0 && pts % w->keyframe_every == 0))
        frame->pict_type = AV_PICTURE_TYPE_I;

    if (avcodec_send_frame(w->codec, frame) < 0) {
        av_frame_free(&frame);
        return kAviErrBadParam;
    }
    av_frame_free(&frame);

    i32 result = 0;
    i32 total_bytes = 0;
    AVPacket* packet = av_packet_alloc();
    if (!packet)
        return kAviErrMemory;
    while (true) {
        int ret = avcodec_receive_packet(w->codec, packet);
        if (ret < 0) {
            if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF)
                result = kAviErrBadParam;
            break;
        }
        av_packet_rescale_ts(packet, w->codec->time_base, w->stream->time_base);
        packet->stream_index = w->stream->index;
        total_bytes += packet->size;
        if (av_interleaved_write_frame(w->fmt, packet) < 0) {
            result = kAviErrBadParam;
            break;
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);

    w->next_pts = pts + 1;
    if (result == 0)
        *bytes_out = total_bytes;
    return result;
}

void writer_finish(AviWriter* w) {
    if (!w || w->finished)
        return;
    HostCallFp fp;
    w->finished = true;
    if (w->codec) {
        avcodec_send_frame(w->codec, nullptr);
        AVPacket* packet = av_packet_alloc();
        if (packet && w->stream) {
            while (avcodec_receive_packet(w->codec, packet) >= 0) {
                av_packet_rescale_ts(packet, w->codec->time_base, w->stream->time_base);
                packet->stream_index = w->stream->index;
                av_interleaved_write_frame(w->fmt, packet);
                av_packet_unref(packet);
            }
        }
        av_packet_free(&packet);
        avcodec_free_context(&w->codec);
    }
    if (w->fmt) {
        if (w->header_written)
            av_write_trailer(w->fmt);
        if (w->fmt->pb)
            avio_closep(&w->fmt->pb);
        avformat_free_context(w->fmt);
        w->fmt = nullptr;
        w->stream = nullptr;
    }
    if (w->sws) {
        sws_freeContext(w->sws);
        w->sws = nullptr;
    }
    LOG_DEBUG("avifil32: closed %s", w->header_written ? "capture" : "empty file");
}

#else // MEW4G_NO_AVIFILE

AviWriter* writer_open(const char*) {
    return nullptr;
}

i32 writer_create_stream(AviWriter*, const AviStreamInfoA*) {
    return kAviErrUnsupported;
}

i32 writer_set_format(AviWriter*, const void*, i32) {
    return kAviErrUnsupported;
}

i32 writer_write(AviWriter*, i32, i32, const void*, i32, u32, i32*, i32*) {
    return kAviErrUnsupported;
}

void writer_finish(AviWriter*) {}

#endif // MEW4G_NO_AVIFILE

u32 writer_release(AviWriter* w) {
    u32 refs = __atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        writer_finish(w);
        free(w);
    }
    return refs;
}

i32 file_open(void** file, const char* path, u32 mode) {
    if (!file)
        return kPointerError;
    if ((mode & (kOfWrite | kOfReadWrite | kOfCreate)) != 0) {
        char host[1024];
        if (!path || !vfs_resolve(path, host, sizeof(host), true))
            return kAviErrFileOpen;
        AviWriter* w = writer_open(host);
        if (!w)
            return kWriterAvailable ? kAviErrFileOpen : kAviErrUnsupported;
        *file = w;
        return 0;
    }
    *file = nullptr;
    char host[1024];
    struct stat st;
    if (!path || !vfs_resolve(path, host, sizeof(host), false) ||
        stat(host, &st) != 0 || !S_ISREG(st.st_mode))
        return kAviErrFileOpen;
    *file = &g_fake_file;
    return 0;
}

i32 file_create_stream(void* file, void** stream, const AviStreamInfoA* info) {
    if (!stream)
        return kPointerError;
    if (is_writer(file)) {
        i32 result = writer_create_stream((AviWriter*)file, info);
        if (result < 0)
            return result;
        __atomic_add_fetch(&((AviWriter*)file)->refs, 1, __ATOMIC_RELAXED);
        *stream = file;
        return 0;
    }
    *stream = &g_fake_stream;
    return 0;
}

} // namespace

extern "C" {

// --- AVIFIL32 --------------------------------------------------------------

void MEW4GAPI AVIFileInit(void) {}

void MEW4GAPI AVIFileExit(void) {}

i32 MEW4GAPI AVIFileOpenA(void** file, const char* path, u32 mode, const GUID* handler) {
    (void)handler;
    return file_open(file, path, mode);
}

i32 MEW4GAPI AVIFileOpenW(void** file, const u16* path, u32 mode, const GUID* handler) {
    (void)handler;
    if (!path)
        return kPointerError;
    char utf8[1024] = {};
    utf16_to_utf8(path, -1, utf8, (i32)sizeof(utf8));
    return file_open(file, utf8, mode);
}

i32 MEW4GAPI AVIFileCreateStreamA(void* file, void** stream, void* info) {
    return file_create_stream(file, stream, (const AviStreamInfoA*)info);
}

i32 MEW4GAPI AVIFileCreateStreamW(void* file, void** stream, void* info) {
    // AVISTREAMINFOW matches AVISTREAMINFOA up to the szName field, which the
    // writer does not read.
    return file_create_stream(file, stream, (const AviStreamInfoA*)info);
}

i32 MEW4GAPI AVIFileGetStream(void* file, void** stream, u32 type, i32 index) {
    if (!stream) return kPointerError;
    *stream = nullptr;
    if (file != &g_fake_file) return kAviErrBadHandle;
    if (index != 0 || (type && type != kFccVids))
        return (i32)0x80044073u; // AVIERR_NODATA
    *stream = &g_fake_stream;
    return 0;
}

u32 MEW4GAPI AVIFileRelease(void* file) {
    if (is_writer(file))
        return writer_release((AviWriter*)file);
    return 0;
}

i32 MEW4GAPI AVIMakeCompressedStream(void** compressed, void* source,
                                     AviCompressOptions* options,
                                     const GUID* handler) {
    (void)handler;
    if (!compressed)
        return kPointerError;
    if (is_writer(source)) {
        AviWriter* w = (AviWriter*)source;
        if (options) {
            if (options->fccHandler)
                w->handler = options->fccHandler;
            if ((options->dwFlags & kAviCompressfValid) != 0)
                w->quality = (int)options->dwQuality;
            w->keyframe_every = (int)options->dwKeyFrameEvery;
        }
        __atomic_add_fetch(&w->refs, 1, __ATOMIC_RELAXED);
        *compressed = source;
        return 0;
    }
    if (is_fake_stream(source)) {
        *compressed = source;
        return 0;
    }
    return kAviErrBadHandle;
}

// AVISaveOptions allocates the AVICOMPRESSOPTIONS entries whose pointer the
// caller passed as NULL. AVISaveOptionsFree has to free exactly those and never
// a structure that belongs to the caller, so the allocated ones are recorded.
constexpr u32 kMaxSavedOptions = 8;
static AviCompressOptions* g_saved_options[kMaxSavedOptions];
static mew4g_mutex_t g_saved_options_lock = MEW4G_MUTEX_INITIALIZER;

static void remember_saved_options(AviCompressOptions* o) {
    mew4g_mutex_lock(&g_saved_options_lock);
    for (u32 i = 0; i < kMaxSavedOptions; i++) {
        if (!g_saved_options[i]) {
            g_saved_options[i] = o;
            break;
        }
    }
    mew4g_mutex_unlock(&g_saved_options_lock);
}

static bool forget_saved_options(AviCompressOptions* o) {
    bool found = false;
    mew4g_mutex_lock(&g_saved_options_lock);
    for (u32 i = 0; i < kMaxSavedOptions; i++) {
        if (g_saved_options[i] == o) {
            g_saved_options[i] = nullptr;
            found = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_saved_options_lock);
    return found;
}

i32 MEW4GAPI AVISaveOptionsFree(i32 stream_count, AviCompressOptions** options) {
    if (stream_count <= 0 || !options)
        return FALSE_;
    for (i32 i = 0; i < stream_count; i++) {
        AviCompressOptions* o = options[i];
        if (!o)
            continue;
        // Entries AVISaveOptions allocated are freed; a caller's own structure
        // (commonly stack-allocated) is only cleared in place.
        if (forget_saved_options(o)) {
            free(o);
            continue;
        }
        o->lpFormat = nullptr;
        o->cbFormat = 0;
        o->lpParms = nullptr;
        o->cbParms = 0;
    }
    return TRUE_;
}

i32 MEW4GAPI AVISaveOptions(u32 hwnd, u32 flags, i32 stream_count, void** streams,
                            AviCompressOptions** options) {
    (void)hwnd;
    (void)flags;
    (void)streams;
    if (stream_count <= 0 || !options)
        return FALSE_;
    for (i32 i = 0; i < stream_count; i++) {
        AviCompressOptions* o = options[i];
        bool allocated = false;
        if (!o) {
            o = (AviCompressOptions*)calloc(1, sizeof(AviCompressOptions));
            if (!o)
                return FALSE_;
            options[i] = o;
            allocated = true;
        } else {
            memset(o, 0, sizeof(*o));
        }
        // There is no compressor dialog: capture with MJPEG at high quality,
        // keyframes every half second at 24 fps.
        o->fccType = kFccVids;
        o->fccHandler = kFccMjpg;
        o->dwKeyFrameEvery = 12;
        o->dwQuality = 7500;
        o->dwFlags = kAviCompressfValid;
        if (allocated)
            remember_saved_options(o);
    }
    // AVISaveOptions returns a BOOL, not the number of streams.
    return TRUE_;
}

i32 MEW4GAPI AVIStreamRead(void* stream, i32 start, i32 samples, void* buffer,
                           i32 buffer_len, i32* bytes_read, i32* samples_read) {
    if (bytes_read)
        *bytes_read = 0;
    if (samples_read)
        *samples_read = 0;
    if (!is_fake_stream(stream)) return kAviErrBadHandle;
    if (start < 0 || samples < 0 || buffer_len < 0) return kAviErrBadParam;
    if (samples == 0 || start > 0) return 0;
    // One black 1920x1080 BGRA frame, enough for the player to run a single
    // frame and fire its end-of-movie callback.
    constexpr u32 kFrameBytes = 1920u * 1080u * 4u;
    if (!buffer) {
        if (bytes_read) *bytes_read = (i32)kFrameBytes;
        if (samples_read) *samples_read = 1;
        return 0;
    }
    if ((u32)buffer_len < kFrameBytes) return (i32)0x80044074u; // AVIERR_BUFFERTOOSMALL
    memset(buffer, 0, kFrameBytes);
    if (bytes_read)
        *bytes_read = (i32)kFrameBytes;
    if (samples_read)
        *samples_read = 1;
    return 0;
}

i32 MEW4GAPI AVIStreamWrite(void* stream, i32 start, i32 samples, const void* buffer,
                            i32 buffer_len, u32 flags, i32* samples_written,
                            i32* bytes_written) {
    if (is_writer(stream))
        return writer_write((AviWriter*)stream, start, samples, buffer, buffer_len,
                            flags, samples_written, bytes_written);
    (void)start;
    (void)samples;
    (void)buffer;
    (void)buffer_len;
    (void)flags;
    if (samples_written)
        *samples_written = 0;
    if (bytes_written)
        *bytes_written = 0;
    return 0;
}

i32 MEW4GAPI AVIStreamFindSample(void* stream, i32 position, u32 flags) {
    (void)stream;
    (void)position;
    (void)flags;
    return -1;
}

i32 MEW4GAPI AVIStreamInfoA(void* stream, void* info, i32 size) {
    if (!is_fake_stream(stream) || !info || size <= 0)
        return kAviErrBadHandle;
    AviStreamInfoA tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.fccType = kFccVids;
    tmp.fccHandler = 0;
    tmp.dwScale = 1;
    tmp.dwRate = 30;
    tmp.dwStart = 0;
    tmp.dwLength = 1;
    tmp.dwSuggestedBufferSize = 1920u * 1080u * 4u;
    tmp.rcFrame_right = 1920;
    tmp.rcFrame_bottom = 1080;
    strncpy(tmp.szName, "mew4g", sizeof(tmp.szName) - 1);
    memcpy(info, &tmp, (usize)size < sizeof(tmp) ? (usize)size : sizeof(tmp));
    return 0;
}

i32 MEW4GAPI AVIStreamLength(void* stream) {
    return is_fake_stream(stream) ? 1 : 0;
}

i32 MEW4GAPI AVIStreamReadFormat(void* stream, i32 position, void* format, i32* size) {
    (void)position;
    if (!is_fake_stream(stream))
        return kAviErrBadHandle;
    BitmapInfoHeader bih;
    memset(&bih, 0, sizeof(bih));
    bih.biSize = sizeof(bih);
    bih.biWidth = 1920;
    bih.biHeight = 1080;
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = 0; // BI_RGB
    bih.biSizeImage = 1920 * 1080 * 4;
    i32 cap = size && *size > 0 ? *size : (i32)sizeof(bih);
    if (size)
        *size = (i32)sizeof(bih);
    if (format)
        memcpy(format, &bih, (u32)cap < sizeof(bih) ? (usize)cap : sizeof(bih));
    return 0;
}

i32 MEW4GAPI AVIStreamSetFormat(void* stream, i32 position, void* format, i32 size) {
    (void)position;
    if (is_writer(stream))
        return writer_set_format((AviWriter*)stream, format, size);
    (void)format;
    (void)size;
    return 0;
}

u32 MEW4GAPI AVIStreamRelease(void* stream) {
    if (is_writer(stream))
        return writer_release((AviWriter*)stream);
    return 0;
}

// --- MSVFW32 ---------------------------------------------------------------

void* MEW4GAPI ICOpen(u32 type, u32 handler, u32 mode) {
    (void)type;
    (void)handler;
    (void)mode;
    return nullptr;
}

void* MEW4GAPI ICLocate(u32 type, u32 handler, void* in_format, void* out_format,
                        u16 flags) {
    (void)type;
    (void)handler;
    (void)in_format;
    (void)out_format;
    (void)flags;
    return nullptr;
}

i32 MEW4GAPI ICGetInfo(void* hic, void* info, u32 size) {
    (void)hic;
    (void)info;
    (void)size;
    return 0;
}

u32 MEW4GAPI ICClose(void* hic) {
    (void)hic;
    return 0;
}

u32 MEW4GCDECL ICDecompress(void* hic, u32 flags, void* in_format, const void* in_bits,
                            void* out_format, void* out_bits) {
    (void)hic;
    (void)flags;
    (void)in_format;
    (void)in_bits;
    (void)out_format;
    (void)out_bits;
    return (u32)-1; // ICERR_UNSUPPORTED
}

void* MEW4GAPI ICSeqCompressFrameStart(void* seq, void* params) {
    (void)seq;
    (void)params;
    return nullptr;
}

void MEW4GAPI ICSeqCompressFrameEnd(void* seq) {
    (void)seq;
}

void* MEW4GAPI ICSeqCompressFrame(void* seq, u32 flags, void* bits, i32* key,
                                  i32* quality) {
    (void)seq;
    (void)flags;
    (void)bits;
    if (key)
        *key = 0;
    if (quality)
        *quality = 0;
    return nullptr;
}

BOOL MEW4GAPI ICCompressorChoose(u32 hwnd, u32 flags, void* in_format, void* in_bits,
                                 void* compressor, const char* title) {
    (void)hwnd;
    (void)flags;
    (void)in_format;
    (void)in_bits;
    (void)compressor;
    (void)title;
    return FALSE_;
}

u32 MEW4GAPI ICSendMessage(void* hic, u32 msg, u32 p1, u32 p2) {
    (void)msg;
    (void)p1;
    (void)p2;
    return hic ? (u32)-1 /* ICERR_UNSUPPORTED */ : (u32)-8 /* ICERR_BADHANDLE */;
}

} // extern "C"

static const ModuleExport g_avifil32_exports[] = {
    {"AVIFileInit", 0, (void*)(uptr)&AVIFileInit, nullptr},
    {"AVIFileExit", 0, (void*)(uptr)&AVIFileExit, nullptr},
    {"AVIFileOpenA", 0, (void*)(uptr)&AVIFileOpenA, nullptr},
    {"AVIFileOpenW", 0, (void*)(uptr)&AVIFileOpenW, nullptr},
    {"AVIFileCreateStreamA", 0, (void*)(uptr)&AVIFileCreateStreamA, nullptr},
    {"AVIFileCreateStreamW", 0, (void*)(uptr)&AVIFileCreateStreamW, nullptr},
    {"AVIFileGetStream", 0, (void*)(uptr)&AVIFileGetStream, nullptr},
    {"AVIFileRelease", 0, (void*)(uptr)&AVIFileRelease, nullptr},
    {"AVIMakeCompressedStream", 0, (void*)(uptr)&AVIMakeCompressedStream, nullptr},
    {"AVISaveOptions", 0, (void*)(uptr)&AVISaveOptions, nullptr},
    {"AVISaveOptionsFree", 0, (void*)(uptr)&AVISaveOptionsFree, nullptr},
    {"AVIStreamRead", 0, (void*)(uptr)&AVIStreamRead, nullptr},
    {"AVIStreamWrite", 0, (void*)(uptr)&AVIStreamWrite, nullptr},
    {"AVIStreamFindSample", 0, (void*)(uptr)&AVIStreamFindSample, nullptr},
    {"AVIStreamInfoA", 0, (void*)(uptr)&AVIStreamInfoA, nullptr},
    {"AVIStreamLength", 0, (void*)(uptr)&AVIStreamLength, nullptr},
    {"AVIStreamReadFormat", 0, (void*)(uptr)&AVIStreamReadFormat, nullptr},
    {"AVIStreamSetFormat", 0, (void*)(uptr)&AVIStreamSetFormat, nullptr},
    {"AVIStreamRelease", 0, (void*)(uptr)&AVIStreamRelease, nullptr},
};

static const ModuleExport g_msvfw32_exports[] = {
    {"ICOpen", 0, (void*)(uptr)&ICOpen, nullptr},
    {"ICLocate", 0, (void*)(uptr)&ICLocate, nullptr},
    {"ICGetInfo", 0, (void*)(uptr)&ICGetInfo, nullptr},
    {"ICClose", 0, (void*)(uptr)&ICClose, nullptr},
    {"ICDecompress", 0, (void*)(uptr)&ICDecompress, nullptr},
    {"ICSeqCompressFrameStart", 0, (void*)(uptr)&ICSeqCompressFrameStart, nullptr},
    {"ICSeqCompressFrameEnd", 0, (void*)(uptr)&ICSeqCompressFrameEnd, nullptr},
    {"ICSeqCompressFrame", 0, (void*)(uptr)&ICSeqCompressFrame, nullptr},
    {"ICCompressorChoose", 0, (void*)(uptr)&ICCompressorChoose, nullptr},
    {"ICSendMessage", 0, (void*)(uptr)&ICSendMessage, nullptr},
};

void vfw_init(void) {
    module_register_builtin("avifil32.dll", g_avifil32_exports,
                            (u32)ARRAY_SIZE(g_avifil32_exports), 0, nullptr);
    module_register_builtin("msvfw32.dll", g_msvfw32_exports,
                            (u32)ARRAY_SIZE(g_msvfw32_exports), 0, nullptr);
}
