#pragma once

#include "core/common.h"

void opengl32_init(void);
// Release the calling guest thread's current WGL context when it exits.
void opengl32_thread_detach(void);
