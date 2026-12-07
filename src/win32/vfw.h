#pragma once

// Builtin msvfw32.dll / avifil32.dll. Reads are served by an empty fake video
// stream so titles that only use AVI for intro movies load and skip them;
// writes are muxed by the vendored FFmpeg when MEW4G_ENABLE_AVIFILE is on.
void vfw_init(void);
