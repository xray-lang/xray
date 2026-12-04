/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fixture.c - Shared C scalar for package compilation and VM binding tests
 */
#include <stdint.h>

int64_t fixture_double(int64_t value) {
    return value * 2;
}
