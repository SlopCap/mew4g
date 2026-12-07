#pragma once

#include "core/common.h"

void crypto_init(void);
extern "C" bool crypto_random_bytes(void* buffer, u32 len);
