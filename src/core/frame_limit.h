#pragma once

// Read the environment override before starting guest threads.
void frame_limit_init(void);

// Pace presents to MEW4G_FRAME_LIMIT. Called once per presented frame by both
// the DXVK swap chains and the WGL swap path. A limit of 0 or less is a no-op.
void frame_limit_wait(void);
