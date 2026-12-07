#pragma once

#include <stdbool.h>

// Pause host playback and discard queued audio for native savestate sessions.
void audio_checkpoint_pause_output(bool paused);
