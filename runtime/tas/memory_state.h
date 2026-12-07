#pragma once

#include <stdbool.h>
#include <stdio.h>

// Stream the committed guest address space while CPUs and devices are parked.
// The caller owns the surrounding checkpoint file and discards incomplete output.
bool tas_memory_capture(FILE *file);

// Restore into the reserved window of a fresh process. The caller must discard
// the process if this fails, since earlier ranges may have already been written.
bool tas_memory_restore(FILE *file);
