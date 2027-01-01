/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_decimal.c - Decimal parsing and float formatting
 */
#include "shared/xr_decimal_float.h"
#include "xir/xxir_float.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); abort(); } } while (0)
#include "xir_decimal_cases.h"
#include "xir_float_format_cases.h"
static void integer_steps(void) {
    XrDecimalInteger n={{UINT32_MAX},1};
    CHECK(xr_decimal_multiply(&n,10,9) && n.count==2 && n.words[0]==UINT32_MAX && n.words[1]==9);
    n=(XrDecimalInteger){{1},1};
    CHECK(xr_decimal_shift(&n,32) && n.count==2 && !n.words[0] && n.words[1]==1);
    CHECK(xr_decimal_compare(&n,&n)==0);
    n=(XrDecimalInteger){{8},1};
    CHECK(xr_decimal_bits(&n)==4);
}
int main(void) { integer_steps();decimal_cases();float_format_cases();return 0; }
