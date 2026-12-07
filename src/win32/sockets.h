#pragma once

#include "core/common.h"

void sockets_init(void);

// Abort blocking socket connects that were already in progress. Called on a
// guest close/quit request so game shutdown does not wait out the kernel's SYN
// retry schedule.
extern "C" void ws2_32_abort_pending(void);
