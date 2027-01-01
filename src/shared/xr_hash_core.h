/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_hash_core.h - The bit mixer of the runtime's pointer tables
 */

#ifndef XR_HASH_CORE_H
#define XR_HASH_CORE_H

#include <stdint.h>

static inline uint64_t xr_hash_core_mix_u64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

#endif /* XR_HASH_CORE_H */
