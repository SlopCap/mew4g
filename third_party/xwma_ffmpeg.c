/* xWMA decoding for FAudio's non-Windows backend. */
#include "FAudio_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>

struct FAudioWMADEC
{
    AVCodecContext *codec;
    AVFrame *frame;
    AVPacket *packet;
    float *samples;
    size_t frames, capacity, input_pos;
    int draining, failed;
};

static void report_error(FAudioVoice *voice, const char *operation, int error)
{
    char text[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(error, text, sizeof(text));
    const FAudioWaveFormatEx *fmt = voice->src.format;
    fprintf(stderr, "xWMA %s: %s (voice=%p, %u Hz, %u channels, "
            "%u bytes/sec, block=%u)\n", operation, text, (void *)voice,
            fmt->nSamplesPerSec, fmt->nChannels, fmt->nAvgBytesPerSec,
            fmt->nBlockAlign);
}

/* FFmpeg writes decoder diagnostics (e.g. "Could not update timestamps for
 * skipped samples") straight to stderr. Discard all of them: errors already
 * go through report_error above. */
static void discard_ffmpeg_log(void *avcl, int level, const char *fmt, va_list vl)
{
    (void) avcl;
    (void) level;
    (void) fmt;
    (void) vl;
}

static void silence_ffmpeg(void)
{
    av_log_set_callback(discard_ffmpeg_log);
    av_log_set_level(AV_LOG_QUIET);
}

uint32_t FAudio_WMADEC_init(FAudioSourceVoice *voice, uint32_t type)
{
    silence_ffmpeg();

    const FAudioWaveFormatEx *fmt = voice->src.format;
    const AVCodec *codec;
    struct FAudioWMADEC *dec;
    int ret;
    uint8_t wma2_extra[6] = {0, 0, 0, 0, 31, 0};
    uint8_t wma3_extra[18] = {0};
    const uint8_t *extra;
    size_t extra_size;

    if (type == FAUDIO_FORMAT_WMAUDIO2)
    {
        codec = avcodec_find_decoder(AV_CODEC_ID_WMAV2);
        /* Some XACT banks encode 32 kHz mono speech with three variable
         * block-size bits, rather than the four assumed by generic xWMA. */
        if (fmt->nChannels == 1 && fmt->nSamplesPerSec == 32000 &&
            fmt->nAvgBytesPerSec == 2500 && fmt->nBlockAlign == 1280)
            wma2_extra[4] = 23;
        extra = wma2_extra;
        extra_size = sizeof(wma2_extra);
    }
    else if (type == FAUDIO_FORMAT_WMAUDIO3)
    {
        codec = avcodec_find_decoder(AV_CODEC_ID_WMAPRO);
        wma3_extra[0] = fmt->wBitsPerSample & 0xff;
        wma3_extra[1] = fmt->wBitsPerSample >> 8;
        wma3_extra[2] = fmt->nChannels < 8 ? (1u << fmt->nChannels) - 1 : 0xff;
        wma3_extra[14] = 224;
        extra = wma3_extra;
        extra_size = sizeof(wma3_extra);
    }
    else
        return FAUDIO_E_UNSUPPORTED_FORMAT;
    if (!codec || !fmt->nChannels || !fmt->nBlockAlign)
        return FAUDIO_E_UNSUPPORTED_FORMAT;

    dec = voice->audio->pMalloc(sizeof(*dec));
    if (!dec) return FAUDIO_E_OUT_OF_MEMORY;
    FAudio_zero(dec, sizeof(*dec));
    dec->codec = avcodec_alloc_context3(codec);
    dec->frame = av_frame_alloc();
    dec->packet = av_packet_alloc();
    if (!dec->codec || !dec->frame || !dec->packet) goto nomem;
    dec->codec->sample_rate = fmt->nSamplesPerSec;
    dec->codec->bit_rate = (int64_t) fmt->nAvgBytesPerSec * 8;
    dec->codec->block_align = fmt->nBlockAlign;
    dec->codec->bits_per_coded_sample = fmt->wBitsPerSample;
    av_channel_layout_default(&dec->codec->ch_layout, fmt->nChannels);
    dec->codec->extradata = av_mallocz(extra_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!dec->codec->extradata) goto nomem;
    FAudio_memcpy(dec->codec->extradata, extra, extra_size);
    dec->codec->extradata_size = (int) extra_size;
    ret = avcodec_open2(dec->codec, codec, NULL);
    if (ret < 0)
    {
        report_error(voice, "initialization failed", ret);
        avcodec_free_context(&dec->codec);
        av_frame_free(&dec->frame);
        av_packet_free(&dec->packet);
        voice->audio->pFree(dec);
        return FAUDIO_E_UNSUPPORTED_FORMAT;
    }
    voice->src.wmadec = dec;
    return 0;
nomem:
    avcodec_free_context(&dec->codec);
    av_frame_free(&dec->frame);
    av_packet_free(&dec->packet);
    voice->audio->pFree(dec);
    return FAUDIO_E_OUT_OF_MEMORY;
}

static int append_frame(FAudioVoice *voice)
{
    struct FAudioWMADEC *dec = voice->src.wmadec;
    AVFrame *frame = dec->frame;
    const unsigned channels = voice->src.format->nChannels;
    const size_t count = frame->nb_samples;
    size_t i, ch, needed = dec->frames + count;
    float *output;
    if (frame->ch_layout.nb_channels != (int) channels || needed < dec->frames ||
        needed > SIZE_MAX / channels / sizeof(float)) return AVERROR_INVALIDDATA;
    if (needed > dec->capacity)
    {
        output = voice->audio->pRealloc(dec->samples, needed * channels * sizeof(float));
        if (!output) return AVERROR(ENOMEM);
        dec->samples = output;
        dec->capacity = needed;
    }
    output = dec->samples + dec->frames * channels;
    for (i = 0; i < count; ++i)
        for (ch = 0; ch < channels; ++ch)
        {
            switch (frame->format)
            {
            case AV_SAMPLE_FMT_FLTP: output[i * channels + ch] = ((float *)frame->extended_data[ch])[i]; break;
            case AV_SAMPLE_FMT_FLT: output[i * channels + ch] = ((float *)frame->extended_data[0])[i * channels + ch]; break;
            case AV_SAMPLE_FMT_S16P: output[i * channels + ch] = ((int16_t *)frame->extended_data[ch])[i] / 32768.0f; break;
            case AV_SAMPLE_FMT_S16: output[i * channels + ch] = ((int16_t *)frame->extended_data[0])[i * channels + ch] / 32768.0f; break;
            default: return AVERROR(ENOSYS);
            }
        }
    dec->frames = needed;
    return 0;
}

void decode_wma(FAudioVoice *voice, struct queued_buffer *buffer, float *dst, uint32_t samples)
{
    struct FAudioWMADEC *dec = voice->src.wmadec;
    size_t start = voice->src.curBufferOffset, wanted = start + (size_t)samples;
    size_t channels = voice->src.format->nChannels, available;
    int ret;
    while (!dec->failed && dec->frames < wanted)
    {
        ret = avcodec_receive_frame(dec->codec, dec->frame);
        if (ret == 0)
        {
            ret = append_frame(voice);
            av_frame_unref(dec->frame);
            if (ret < 0) goto fail;
            continue;
        }
        if (ret == AVERROR_EOF) break;
        if (ret != AVERROR(EAGAIN)) goto fail;
        if (dec->input_pos < buffer->buffer.AudioBytes)
        {
            size_t size = FAudio_min((size_t)voice->src.format->nBlockAlign,
                                     buffer->buffer.AudioBytes - dec->input_pos);
            ret = av_new_packet(dec->packet, (int)size);
            if (ret < 0) goto fail;
            FAudio_memcpy(dec->packet->data, buffer->buffer.pAudioData + dec->input_pos, size);
            ret = avcodec_send_packet(dec->codec, dec->packet);
            av_packet_unref(dec->packet);
            if (ret < 0) goto fail;
            dec->input_pos += size;
        }
        else if (!dec->draining)
        {
            ret = avcodec_send_packet(dec->codec, NULL);
            if (ret < 0 && ret != AVERROR_EOF) goto fail;
            dec->draining = 1;
        }
        else break;
    }
    available = start < dec->frames ? FAudio_min((size_t)samples, dec->frames - start) : 0;
    if (available) FAudio_memcpy(dst, dec->samples + start * channels, available * channels * sizeof(float));
    if (available < samples) FAudio_zero(dst + available * channels, (samples - available) * channels * sizeof(float));
    return;
fail:
    report_error(voice, "decoding failed", ret);
    dec->failed = 1;
    FAudio_zero(dst, samples * channels * sizeof(float));
}

void FAudio_WMADEC_end_buffer(FAudioSourceVoice *voice)
{
    struct FAudioWMADEC *dec = voice->src.wmadec;
    avcodec_flush_buffers(dec->codec);
    dec->frames = dec->input_pos = 0;
    dec->draining = dec->failed = 0;
}

void FAudio_WMADEC_free(FAudioSourceVoice *voice)
{
    struct FAudioWMADEC *dec = voice->src.wmadec;
    avcodec_free_context(&dec->codec);
    av_frame_free(&dec->frame);
    av_packet_free(&dec->packet);
    voice->audio->pFree(dec->samples);
    voice->audio->pFree(dec);
    voice->src.wmadec = NULL;
}
