#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>

#include "kernel.h"
#include "video.h"

// The replay writes timestamped raw video and PCM into NUT. FFmpeg handles MP4 encoding
// in a separate process, with backpressure from the pipe instead of a frame queue.
static bool enabled;
static AVFormatContext *output;
static AVStream *video_stream, *audio_stream;
static uint8_t *flipped;
static uint64_t origin, audio_frames;
static int64_t last_pts = -1;

enum { AUDIO_SAMPLE_TICKS = TAS_TICK_HZ / TAS_VIDEO_AUDIO_RATE, AUDIO_PACKET_FRAMES = 1024 };

void tas_video_configure(bool fixed_replay) {
    const char *value = getenv("MHGU_TAS_VIDEO");
    if (!value) return;
    if (strcmp(value, "1") || !fixed_replay || getenv("MHGU_TAS_VM_VSOCK") || getenv("MHGU_TAS_FRONTEND_PORT"))
        FATAL("TAS video requires MHGU_TAS_VIDEO=1 and an automatic native replay\n");
#ifdef MHGU_NULL_BACKEND
    FATAL("TAS video requires the Vulkan renderer\n");
#endif
    enabled = true;
}

bool tas_video_enabled(void) { return enabled; }

static void check(int result, const char *operation) {
    if (result < 0) FATAL("TAS video: %s: %s\n", operation, av_err2str(result));
}

static void start(int width, int height, enum AVPixelFormat format) {
    check(avformat_alloc_output_context2(&output, NULL, "nut", NULL), "create capture stream");
    video_stream = avformat_new_stream(output, NULL);
    audio_stream = avformat_new_stream(output, NULL);
    if (!video_stream || !audio_stream) FATAL("TAS video: could not allocate capture streams\n");
    video_stream->time_base = (AVRational){1, TAS_TICK_HZ};
    video_stream->avg_frame_rate = (AVRational){30, 1};
    AVCodecParameters *params = video_stream->codecpar;
    params->codec_type = AVMEDIA_TYPE_VIDEO;
    params->codec_id = AV_CODEC_ID_RAWVIDEO;
    params->codec_tag = avcodec_pix_fmt_to_codec_tag(format);
    params->format = format;
    params->width = width;
    params->height = height;
    params->sample_aspect_ratio = (AVRational){1, 1};

    audio_stream->time_base = (AVRational){1, TAS_VIDEO_AUDIO_RATE};
    params = audio_stream->codecpar;
    params->codec_type = AVMEDIA_TYPE_AUDIO;
    params->codec_id = AV_CODEC_ID_PCM_F32LE;
    params->format = AV_SAMPLE_FMT_FLT;
    params->sample_rate = TAS_VIDEO_AUDIO_RATE;
    params->bits_per_coded_sample = 8 * sizeof(float);
    params->block_align = 2 * sizeof(float);
    av_channel_layout_default(&params->ch_layout, 2);
    check(avio_open(&output->pb, "pipe:1", AVIO_FLAG_WRITE), "open stdout");
    check(avformat_write_header(output, NULL), "write capture header");
}

void tas_video_audio_until(uint64_t tick) {
    if (!output || tick <= origin) return;
    uint64_t elapsed = tick - origin;
    uint64_t limit = elapsed / AUDIO_SAMPLE_TICKS + (elapsed % AUDIO_SAMPLE_TICKS != 0);
    while (audio_frames < limit) {
        float samples[2 * AUDIO_PACKET_FRAMES];
        uint64_t remaining = limit - audio_frames;
        uint32_t count = remaining < AUDIO_PACKET_FRAMES ? (uint32_t)remaining : AUDIO_PACKET_FRAMES;
        tas_video_mix_audio(samples, count, origin + audio_frames * AUDIO_SAMPLE_TICKS);
        AVPacket packet = {.data = (uint8_t *)samples, .size = (int)(count * 2 * sizeof(float)),
                           .stream_index = audio_stream->index, .pts = (int64_t)audio_frames, .dts = (int64_t)audio_frames,
                           .duration = count, .flags = AV_PKT_FLAG_KEY};
        av_packet_rescale_ts(&packet, (AVRational){1, TAS_VIDEO_AUDIO_RATE}, audio_stream->time_base);
        check(av_write_frame(output, &packet), "write game audio");
        audio_frames += count;
    }
}

void tas_video_write(uint32_t width, uint32_t height, bool bgra, bool flip_y, const uint8_t *pixels) {
    pthread_mutex_lock(&g_klock);
    uint64_t tick = tas_kernel_now_locked();
    pthread_mutex_unlock(&g_klock);

    enum AVPixelFormat format = bgra ? AV_PIX_FMT_BGRA : AV_PIX_FMT_RGBA;
    if (!width || !height || (uint64_t)width * height > INT_MAX / 4)
        FATAL("TAS video: invalid frame dimensions\n");
    if (!video_stream) {
        origin = tick;
        start((int)width, (int)height, format);
    }
    AVCodecParameters *params = video_stream->codecpar;
    if (width != (uint32_t)params->width || height != (uint32_t)params->height || format != params->format)
        FATAL("TAS video: the game changed the presentation format\n");
    size_t row = (size_t)width * 4;
    size_t size = row * height;
    if (flip_y) {
        if (!flipped) flipped = malloc(size);
        if (!flipped) FATAL("TAS video: could not allocate a flipped frame\n");
        for (uint32_t y = 0; y < height; y++) memcpy(flipped + y * row, pixels + (height - 1 - y) * row, row);
        pixels = flipped;
    }

    if (tick < origin || tick - origin >= INT64_MAX) FATAL("TAS video: invalid presentation tick\n");
    int64_t pts = (int64_t)(tick - origin);
    // A burst of presents at the same game tick still needs ordered MP4 timestamps.
    if (pts <= last_pts) pts = last_pts + 1;
    last_pts = pts;
    tas_video_audio_until(tick);
    AVPacket packet = {.data = (uint8_t *)pixels, .size = (int)size, .stream_index = video_stream->index,
                       .pts = pts, .dts = pts, .duration = TAS_FRAME_TICKS, .flags = AV_PKT_FLAG_KEY};
    av_packet_rescale_ts(&packet, (AVRational){1, TAS_TICK_HZ}, video_stream->time_base);
    check(av_write_frame(output, &packet), "write presented frame");
}

void tas_video_finish(uint64_t tick) {
    if (!output) FATAL("TAS video: the replay finished without a presented frame\n");
    tas_video_audio_until(tick > origin ? tick : origin + 1);
    check(av_write_trailer(output), "finish capture stream");
    check(avio_closep(&output->pb), "close capture stream");
    avformat_free_context(output);
    free(flipped);
}
