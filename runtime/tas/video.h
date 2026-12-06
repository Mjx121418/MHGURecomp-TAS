#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { TAS_VIDEO_AUDIO_RATE = 48000 };

void tas_video_configure(bool fixed_replay);
bool tas_video_enabled(void);
void tas_video_write(uint32_t width, uint32_t height, bool bgra, bool flip_y, const uint8_t *pixels);
void tas_video_finish(uint64_t tick);

// Capture up to a virtual tick before changing a playing audio source.
void tas_video_audio_until(uint64_t tick);
// The audio services mix their active buffers at the export's sample times.
void tas_video_mix_audio(float *stereo, uint32_t frames, uint64_t tick);
