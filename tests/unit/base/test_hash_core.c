/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_hash_core.c - Unit tests for runtime-neutral AOT/CGen hash primitives
 */

#include "../test_framework.h"
#include "shared/xr_hash_core.h"

TEST(hash_core_mix_is_stable) {
    ASSERT_EQ_UINT(xr_hash_core_mix_u64(1), UINT64_C(0x5692161d100b05e5));
    ASSERT_EQ_UINT(xr_hash_core_mix_u64(42), UINT64_C(0xa759ea27d4727622));
}

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("Hash Core");
RUN_TEST(hash_core_mix_is_stable);

TEST_MAIN_END()
