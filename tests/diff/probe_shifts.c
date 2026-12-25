#include <stdint.h>
#include <stdio.h>
#ifdef _MSC_VER
#include <intrin.h>
#define APART __declspec(noinline)
#define _sar(b, n) __shiftright128((b), (uint64_t)((int64_t)(b) >> 63), (unsigned char)(n))
#else
#define APART __attribute__((noinline))
#define _sar(b, n) ((int64_t)(b) >> (n))
#endif

/* loop product inverted 46 */
static APART int64_t f0(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product filled 46 */
static APART int64_t f1(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product flipped 46 */
static APART int64_t f2(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product biased 46 */
static APART int64_t f3(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product signed 46 */
static APART int64_t f4(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product compared 46 */
static APART int64_t f5(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product called 46 */
static APART int64_t f6(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)_sar(bits, amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted inverted 46 */
static APART int64_t f7(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted filled 46 */
static APART int64_t f8(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted flipped 46 */
static APART int64_t f9(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted biased 46 */
static APART int64_t f10(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted signed 46 */
static APART int64_t f11(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted compared 46 */
static APART int64_t f12(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop shifted called 46 */
static APART int64_t f13(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v9 << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)_sar(bits, amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked inverted 46 */
static APART int64_t f14(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked filled 46 */
static APART int64_t f15(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked flipped 46 */
static APART int64_t f16(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63))) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked biased 46 */
static APART int64_t f17(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked signed 46 */
static APART int64_t f18(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked compared 46 */
static APART int64_t f19(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop masked called 46 */
static APART int64_t f20(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v9 & 1) << 63;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)_sar(bits, amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 1 */
static APART int64_t f21(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(1);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 17 */
static APART int64_t f22(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(17);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 45 */
static APART int64_t f23(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(45);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 47 */
static APART int64_t f24(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(47);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 62 */
static APART int64_t f25(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(62);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop product inverted 63 */
static APART int64_t f26(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(63);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -2^62 */
static APART int64_t f27(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(4611686018427387904));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -2^62 signed */
static APART int64_t f28(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(4611686018427387904));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor 2^62 */
static APART int64_t f29(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(4611686018427387904);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor 2^62 signed */
static APART int64_t f30(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(4611686018427387904);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -1 */
static APART int64_t f31(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -1 signed */
static APART int64_t f32(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -3*2^61 */
static APART int64_t f33(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(6917529027641081856));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -3*2^61 signed */
static APART int64_t f34(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(6917529027641081856));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -5 */
static APART int64_t f35(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(5));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor -5 signed */
static APART int64_t f36(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(5));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor 2^40+1 */
static APART int64_t f37(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(1099511627777);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor 2^40+1 signed */
static APART int64_t f38(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(1099511627777);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor max */
static APART int64_t f39(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(9223372036854775807);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop factor max signed */
static APART int64_t f40(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = INT64_C(9223372036854775807);
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = ((uint64_t)((int64_t)bits >> amount)) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop without masks */
static APART int64_t f41(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 6) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1));
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = (uint64_t)v11 * (uint64_t)v9;
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 6) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop 1 rounds */
static APART int64_t f42(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 1) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 1) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop 2 rounds */
static APART int64_t f43(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 2) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 2) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop 3 rounds */
static APART int64_t f44(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 3) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 3) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop 7 rounds */
static APART int64_t f45(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 7) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 7) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* loop 100 rounds */
static APART int64_t f46(void) {
    int64_t v1 = 1, v2 = 0, v3, v9, v11, v12, v13, v14;
    uint64_t v17;
    if (v2 < 100) goto bb3; else goto bb7;
bb3: ;
    v17 = ((uint64_t)v2 + (uint64_t)(int64_t)UINT64_C(1)) & UINT64_C(18446744073709551615);
    v9 = (int64_t)v17;
    v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));
    (void)v11;
    v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    v12 = (int64_t)v17;
    v13 = (int64_t)UINT64_C(46);
    { uint64_t bits = (uint64_t)v12, amount = (uint64_t)v13 & UINT64_C(63);
        v17 = (bits >> 63 ? ~(~bits >> amount) : bits >> amount) & UINT64_C(18446744073709551615); }
    v14 = (int64_t)v17;
    v17 = ((uint64_t)v1 + (uint64_t)v14) & UINT64_C(18446744073709551615);
    v3 = (int64_t)v17;
    v1 = v3;
    v2 = v9;
    if (v2 < 100) goto bb3; else goto bb7;
bb7: ;
    return v1;
}

/* one product inverted */
static APART int64_t f47(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = bits >> 63 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one product filled */
static APART int64_t f48(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount)); }
    return (int64_t)v17;
}

/* one product flipped */
static APART int64_t f49(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63)); }
    return (int64_t)v17;
}

/* one product biased */
static APART int64_t f50(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount); }
    return (int64_t)v17;
}

/* one product signed */
static APART int64_t f51(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)((int64_t)bits >> amount); }
    return (int64_t)v17;
}

/* one product compared */
static APART int64_t f52(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one product called */
static APART int64_t f53(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v11 * (uint64_t)v9) & UINT64_C(18446744073709551615);
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)_sar(bits, amount); }
    return (int64_t)v17;
}

/* one shifted inverted */
static APART int64_t f54(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = bits >> 63 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one shifted filled */
static APART int64_t f55(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount)); }
    return (int64_t)v17;
}

/* one shifted flipped */
static APART int64_t f56(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63)); }
    return (int64_t)v17;
}

/* one shifted biased */
static APART int64_t f57(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount); }
    return (int64_t)v17;
}

/* one shifted signed */
static APART int64_t f58(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)((int64_t)bits >> amount); }
    return (int64_t)v17;
}

/* one shifted compared */
static APART int64_t f59(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one shifted called */
static APART int64_t f60(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = (uint64_t)v9 << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)_sar(bits, amount); }
    return (int64_t)v17;
}

/* one masked inverted */
static APART int64_t f61(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = bits >> 63 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one masked filled */
static APART int64_t f62(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (bits >> amount) | ((UINT64_C(0) - (bits >> 63)) << 1 << (63 - amount)); }
    return (int64_t)v17;
}

/* one masked flipped */
static APART int64_t f63(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(0) - (bits >> 63))) >> amount) ^ (UINT64_C(0) - (bits >> 63)); }
    return (int64_t)v17;
}

/* one masked biased */
static APART int64_t f64(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = ((bits ^ (UINT64_C(1) << 63)) >> amount) - ((UINT64_C(1) << 63) >> amount); }
    return (int64_t)v17;
}

/* one masked signed */
static APART int64_t f65(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)((int64_t)bits >> amount); }
    return (int64_t)v17;
}

/* one masked compared */
static APART int64_t f66(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (int64_t)bits < 0 ? ~(~bits >> amount) : bits >> amount; }
    return (int64_t)v17;
}

/* one masked called */
static APART int64_t f67(int64_t given) {
    const int64_t v11 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807)), v9 = given;
    (void)v11;
    uint64_t v17 = ((uint64_t)v9 & 1) << 63;
    const int64_t v12 = (int64_t)v17;
    { uint64_t bits = (uint64_t)v12, amount = UINT64_C(46) & UINT64_C(63);
        v17 = (uint64_t)_sar(bits, amount); }
    return (int64_t)v17;
}

int main(void) {
    volatile int64_t odd = 3, even = 4;
    printf("loop product inverted 46: %lld\n", (long long)f0());
    printf("loop product filled 46: %lld\n", (long long)f1());
    printf("loop product flipped 46: %lld\n", (long long)f2());
    printf("loop product biased 46: %lld\n", (long long)f3());
    printf("loop product signed 46: %lld\n", (long long)f4());
    printf("loop product compared 46: %lld\n", (long long)f5());
    printf("loop product called 46: %lld\n", (long long)f6());
    printf("loop shifted inverted 46: %lld\n", (long long)f7());
    printf("loop shifted filled 46: %lld\n", (long long)f8());
    printf("loop shifted flipped 46: %lld\n", (long long)f9());
    printf("loop shifted biased 46: %lld\n", (long long)f10());
    printf("loop shifted signed 46: %lld\n", (long long)f11());
    printf("loop shifted compared 46: %lld\n", (long long)f12());
    printf("loop shifted called 46: %lld\n", (long long)f13());
    printf("loop masked inverted 46: %lld\n", (long long)f14());
    printf("loop masked filled 46: %lld\n", (long long)f15());
    printf("loop masked flipped 46: %lld\n", (long long)f16());
    printf("loop masked biased 46: %lld\n", (long long)f17());
    printf("loop masked signed 46: %lld\n", (long long)f18());
    printf("loop masked compared 46: %lld\n", (long long)f19());
    printf("loop masked called 46: %lld\n", (long long)f20());
    printf("loop product inverted 1: %lld\n", (long long)f21());
    printf("loop product inverted 17: %lld\n", (long long)f22());
    printf("loop product inverted 45: %lld\n", (long long)f23());
    printf("loop product inverted 47: %lld\n", (long long)f24());
    printf("loop product inverted 62: %lld\n", (long long)f25());
    printf("loop product inverted 63: %lld\n", (long long)f26());
    printf("loop factor -2^62: %lld\n", (long long)f27());
    printf("loop factor -2^62 signed: %lld\n", (long long)f28());
    printf("loop factor 2^62: %lld\n", (long long)f29());
    printf("loop factor 2^62 signed: %lld\n", (long long)f30());
    printf("loop factor -1: %lld\n", (long long)f31());
    printf("loop factor -1 signed: %lld\n", (long long)f32());
    printf("loop factor -3*2^61: %lld\n", (long long)f33());
    printf("loop factor -3*2^61 signed: %lld\n", (long long)f34());
    printf("loop factor -5: %lld\n", (long long)f35());
    printf("loop factor -5 signed: %lld\n", (long long)f36());
    printf("loop factor 2^40+1: %lld\n", (long long)f37());
    printf("loop factor 2^40+1 signed: %lld\n", (long long)f38());
    printf("loop factor max: %lld\n", (long long)f39());
    printf("loop factor max signed: %lld\n", (long long)f40());
    printf("loop without masks: %lld\n", (long long)f41());
    printf("loop 1 rounds: %lld\n", (long long)f42());
    printf("loop 2 rounds: %lld\n", (long long)f43());
    printf("loop 3 rounds: %lld\n", (long long)f44());
    printf("loop 7 rounds: %lld\n", (long long)f45());
    printf("loop 100 rounds: %lld\n", (long long)f46());
    printf("one product inverted: %lld %lld\n", (long long)f47(odd), (long long)f47(even));
    printf("one product filled: %lld %lld\n", (long long)f48(odd), (long long)f48(even));
    printf("one product flipped: %lld %lld\n", (long long)f49(odd), (long long)f49(even));
    printf("one product biased: %lld %lld\n", (long long)f50(odd), (long long)f50(even));
    printf("one product signed: %lld %lld\n", (long long)f51(odd), (long long)f51(even));
    printf("one product compared: %lld %lld\n", (long long)f52(odd), (long long)f52(even));
    printf("one product called: %lld %lld\n", (long long)f53(odd), (long long)f53(even));
    printf("one shifted inverted: %lld %lld\n", (long long)f54(odd), (long long)f54(even));
    printf("one shifted filled: %lld %lld\n", (long long)f55(odd), (long long)f55(even));
    printf("one shifted flipped: %lld %lld\n", (long long)f56(odd), (long long)f56(even));
    printf("one shifted biased: %lld %lld\n", (long long)f57(odd), (long long)f57(even));
    printf("one shifted signed: %lld %lld\n", (long long)f58(odd), (long long)f58(even));
    printf("one shifted compared: %lld %lld\n", (long long)f59(odd), (long long)f59(even));
    printf("one shifted called: %lld %lld\n", (long long)f60(odd), (long long)f60(even));
    printf("one masked inverted: %lld %lld\n", (long long)f61(odd), (long long)f61(even));
    printf("one masked filled: %lld %lld\n", (long long)f62(odd), (long long)f62(even));
    printf("one masked flipped: %lld %lld\n", (long long)f63(odd), (long long)f63(even));
    printf("one masked biased: %lld %lld\n", (long long)f64(odd), (long long)f64(even));
    printf("one masked signed: %lld %lld\n", (long long)f65(odd), (long long)f65(even));
    printf("one masked compared: %lld %lld\n", (long long)f66(odd), (long long)f66(even));
    printf("one masked called: %lld %lld\n", (long long)f67(odd), (long long)f67(even));
    return 0;
}
