/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_numeric_core.c - Unit tests for runtime-neutral numeric method helpers
 */

#include "../test_framework.h"
#include "shared/xr_bits_core.h"
#include "shared/xr_int_arith_core.h"
#include "shared/xr_numeric_conversion_core.h"
#include "shared/xr_numeric_core.h"
#include "shared/xr_sync_core.h"
#include "os/os_thread.h"
#include <stdint.h>
#include <string.h>

static void assert_format_i64(int64_t value, const char *expected) {
    char buf[32];
    int len = xr_numeric_core_format_i64(buf, sizeof(buf), value);
    ASSERT_EQ_INT(len, (int64_t) strlen(expected));
    ASSERT(strcmp(buf, expected) == 0);
}

static void assert_format_hex(int64_t value, const char *expected) {
    char buf[32];
    int len = xr_numeric_core_format_i64_hex(buf, sizeof(buf), value);
    ASSERT_EQ_INT(len, (int64_t) strlen(expected));
    ASSERT(strcmp(buf, expected) == 0);
}

TEST(numeric_core_format_i64_handles_boundaries) {
    assert_format_i64(0, "0");
    assert_format_i64(42, "42");
    assert_format_i64(-42, "-42");
    assert_format_i64(INT64_MAX, "9223372036854775807");
    assert_format_i64(INT64_MIN, "-9223372036854775808");
}

TEST(numeric_core_format_i64_rejects_short_buffer) {
    char buf[4] = {0};
    ASSERT_EQ_INT(xr_numeric_core_format_i64(buf, sizeof(buf), 12345), -1);
}

TEST(numeric_core_hex_matches_signed_magnitude_rule) {
    assert_format_hex(0, "0x0");
    assert_format_hex(15, "0xF");
    assert_format_hex(255, "0xFF");
    assert_format_hex(-15, "-0xF");
    assert_format_hex(INT64_MIN, "-0x8000000000000000");
}

TEST(numeric_core_abs_wraps_int64_min) {
    ASSERT_EQ_INT(xr_numeric_core_i64_abs_wrap(0), 0);
    ASSERT_EQ_INT(xr_numeric_core_i64_abs_wrap(-42), 42);
    ASSERT_EQ_INT(xr_numeric_core_i64_abs_wrap(INT64_MIN), INT64_MIN);
}

TEST(numeric_core_integer_arithmetic_wraps) {
    ASSERT_EQ_INT(xr_numeric_core_i64_add_wrap(INT64_MAX, 1), INT64_MIN);
    ASSERT_EQ_INT(xr_numeric_core_i64_sub_wrap(INT64_MIN, 1), INT64_MAX);
    ASSERT_EQ_INT(xr_numeric_core_i64_mul_wrap(INT64_MAX, 2), -2);
    ASSERT_EQ_INT(xr_numeric_core_i64_neg_wrap(INT64_MIN), INT64_MIN);
}

TEST(numeric_neg_owner_freezes_scalar_bits) {
    XrNumericNegResult scalar = xr_numeric_neg_eval(XR_NUMERIC_NEG_I64, INT64_MIN, 0.0);
    ASSERT_EQ_INT(scalar.i64, INT64_MIN);
    scalar = xr_numeric_neg_eval(XR_NUMERIC_NEG_I64, INT64_MAX, 0.0);
    ASSERT_EQ_INT(scalar.i64, -INT64_MAX);

    uint64_t input_bits = UINT64_C(0x0000000000000000);
    double input = 0.0;
    memcpy(&input, &input_bits, sizeof(input));
    scalar = xr_numeric_neg_eval(XR_NUMERIC_NEG_F64, 0, input);
    uint64_t result_bits = 0;
    memcpy(&result_bits, &scalar.f64, sizeof(result_bits));
    ASSERT_EQ_UINT(result_bits, UINT64_C(0x8000000000000000));

    input_bits = UINT64_C(0xfff8123456789abc);
    memcpy(&input, &input_bits, sizeof(input));
    scalar = xr_numeric_neg_eval(XR_NUMERIC_NEG_F64, 0, input);
    memcpy(&result_bits, &scalar.f64, sizeof(result_bits));
    ASSERT_EQ_UINT(result_bits, UINT64_C(0x7ff8123456789abc));
}

TEST(int_div_mod_owner_freezes_signed_unsigned_and_zero_edges) {
    /* Signed edges: division stays total once the divisor is nonzero. */
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_NONZERO,
                                       INT64_MIN, -1),
                  INT64_MIN);
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_MOD, XR_INT_DIV_MOD_PROOF_NONZERO,
                                       INT64_MIN, -1),
                  0);
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_NONZERO, 7, -3),
                  -2);
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_MOD, XR_INT_DIV_MOD_PROOF_NONZERO, 7, -3), 1);

    /* A positive-divisor proof selects the same value as the general rule. */
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_POSITIVE, -7, 3),
                  xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_NONZERO, -7, 3));
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_MOD, XR_INT_DIV_MOD_PROOF_POSITIVE, -7, 3),
                  xr_int_div_mod_apply(XR_INT_DIV_MOD_MOD, XR_INT_DIV_MOD_PROOF_NONZERO, -7, 3));

    /* Unsigned kinds read the same i64 slot as u64. */
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV_U, XR_INT_DIV_MOD_PROOF_NONZERO, -1, 2),
                  (int64_t) (UINT64_MAX / 2u));
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_MOD_U, XR_INT_DIV_MOD_PROOF_NONZERO, -1, 10),
                  (int64_t) (UINT64_MAX % 10u));
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV_U, XR_INT_DIV_MOD_PROOF_NONZERO,
                                       INT64_MIN, -1),
                  0);

    /* The zero divisor is reported, never raised, and only when unproven. */
    XrIntDivModResult zero = xr_int_div_mod_eval(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_NONE, 5, 0);
    ASSERT_TRUE(zero.divisor_is_zero);
    ASSERT_EQ_INT(zero.value, 0);

    XrIntDivModResult ok = xr_int_div_mod_eval(XR_INT_DIV_MOD_MOD, XR_INT_DIV_MOD_PROOF_NONE, -7, 3);
    ASSERT_FALSE(ok.divisor_is_zero);
    ASSERT_EQ_INT(ok.value, -1);
    ASSERT_EQ_INT(xr_int_div_mod_apply(XR_INT_DIV_MOD_DIV, XR_INT_DIV_MOD_PROOF_POSITIVE, -7, 3),
                  -2);
}

TEST(integer_divmod_preserves_exact_width_and_signedness) {
    static const struct {
        uint8_t width;
        bool is_signed;
        uint64_t left, right, quotient, remainder;
    } cases[] = {
        {8u, true, UINT64_C(0x80), UINT64_MAX, UINT64_C(0xffffffffffffff80), 0u},
        {16u, true, UINT64_C(0x8000), UINT64_MAX, UINT64_C(0xffffffffffff8000), 0u},
        {32u, true, UINT64_C(0x80000000), UINT64_MAX, UINT64_C(0xffffffff80000000), 0u},
        {64u, true, UINT64_C(0x8000000000000000), UINT64_MAX,
         UINT64_C(0x8000000000000000), 0u},
        {8u, false, 255u, 3u, 85u, 0u},
        {16u, false, 65535u, 3u, 21845u, 0u},
        {32u, false, UINT64_C(4294967295), 3u, UINT64_C(1431655765), 0u},
        {64u, false, UINT64_MAX, 3u, UINT64_C(6148914691236517205), 0u},
        {64u, false, UINT64_MAX, 1u, UINT64_MAX, 0u},
        {64u, false, UINT64_C(9223372036854775809), 3u, UINT64_C(3074457345618258603), 0u},
        {64u, false, UINT64_MAX, 10u, UINT64_C(1844674407370955161), 5u},
        {64u, false, UINT64_C(9223372036854775808), UINT64_MAX,
         0u, UINT64_C(9223372036854775808)},
        {8u, true, UINT64_C(0xf9), 3u, UINT64_C(0xfffffffffffffffe), UINT64_MAX},
        {16u, true, 7u, UINT64_C(0xfffd), UINT64_C(0xfffffffffffffffe), 1u},
        {32u, true, UINT64_C(0xfffffff9), UINT64_C(0xfffffffd), 2u, UINT64_MAX},
        {64u, true, UINT64_C(0xfffffffffffffff9), 3u,
         UINT64_C(0xfffffffffffffffe), UINT64_MAX},
    };
    for (unsigned index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        for (unsigned remainder = 0u; remainder < 2u; ++remainder) {
            XrIntegerDivModResult result = xr_integer_divmod_eval(
                cases[index].left, cases[index].right, cases[index].width,
                cases[index].is_signed, remainder != 0u);
            ASSERT_FALSE(result.divisor_is_zero);
            ASSERT_EQ_UINT(result.bits, remainder ? cases[index].remainder : cases[index].quotient);
            XrIntegerDivModResult zero = xr_integer_divmod_eval(
                cases[index].left, 0u, cases[index].width, cases[index].is_signed, remainder != 0u);
            ASSERT_TRUE(zero.divisor_is_zero);
            ASSERT_EQ_UINT(zero.bits, 0u);
        }
    }
    /* The full-width carrier may contain discarded high bits. */
    ASSERT_TRUE(xr_integer_divmod_eval(255u, 256u, 8u, false, false).divisor_is_zero);
    ASSERT_TRUE(xr_integer_divmod_eval(255u, 256u, 8u, true, true).divisor_is_zero);
    ASSERT_EQ_UINT(xr_integer_divmod_nonzero_bits(UINT64_C(0xf9), 3u, 8u, true, false, true),
                   UINT64_C(0xfffffffffffffffe));
}

TEST(numeric_core_shift_counts_are_mod64) {
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_LEFT, 12345, 64), 12345);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_LEFT, 12345, 65), 24690);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_RIGHT_SIGNED, 12345, 70), 192);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_LEFT, 1, -1), INT64_MIN);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_RIGHT_SIGNED, -8, 1), -4);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_RIGHT_SIGNED, INT64_MIN, 63), -1);
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_RIGHT_UNSIGNED, INT64_MIN, 1),
                  INT64_C(4611686018427387904));
    ASSERT_EQ_INT(xr_shift_i64(XR_SHIFT_LEFT, 1, 63),
                  INT64_MIN);
}

TEST(bitwise_binary_owner_freezes_scalar_edges) {
    ASSERT_EQ_INT(xr_bitwise_binary_i64(XR_BITWISE_BINARY_AND, -1, 0x55), 0x55);
    ASSERT_EQ_INT(xr_bitwise_binary_i64(XR_BITWISE_BINARY_OR, INT64_MIN, 1), INT64_MIN + 1);
    ASSERT_EQ_INT(xr_bitwise_binary_i64(XR_BITWISE_BINARY_XOR, -1, INT64_MIN), INT64_MAX);
    ASSERT_EQ_INT(xr_bitwise_binary_i64(XR_BITWISE_BINARY_XOR, 1, 1),
                  0);
}

TEST(numeric_conversion_integer_matrix_is_bit_defined) {
    ASSERT_EQ_INT(xr_numeric_int_convert_i64(-1, XR_NATIVE_I8, XR_NATIVE_U8, 64), 255);
    ASSERT_EQ_INT(xr_numeric_int_convert_i64(255, XR_NATIVE_U8, XR_NATIVE_I8, 64), -1);
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_int_convert_i64(
                       xr_numeric_i64_from_bits(UINT64_MAX), XR_NATIVE_U64, XR_NATIVE_U32, 64)),
                   UINT32_MAX);
    ASSERT_EQ_INT(xr_numeric_int_convert_i64(INT64_C(0x100000001), XR_NATIVE_U64,
                                             XR_NATIVE_USIZE, 32),
                  1);
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_int_convert_i64(
                       -1, XR_NATIVE_ISIZE, XR_NATIVE_USIZE, 64)),
                   UINT64_MAX);

    /* Target-sized conversions use the requested ABI width, never host sizeof(void *). */
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_int_convert_i64(
                       xr_numeric_i64_from_bits(UINT64_C(0xffffffff80000000)), XR_NATIVE_U64,
                       XR_NATIVE_ISIZE, 32)),
                   UINT64_C(0xffffffff80000000));
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_int_convert_i64(
                       xr_numeric_i64_from_bits(UINT64_C(0x100000000)), XR_NATIVE_U64,
                       XR_NATIVE_USIZE, 32)),
                   0);
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_int_convert_i64(
                       xr_numeric_i64_from_bits(UINT64_C(0x100000000)), XR_NATIVE_U64,
                       XR_NATIVE_USIZE, 64)),
                   UINT64_C(0x100000000));
}

TEST(numeric_conversion_integer_to_float_is_round_to_even) {
    ASSERT(xr_numeric_int_to_float(INT64_C(16777217), XR_NATIVE_U64, XR_NATIVE_F32, 64) ==
           16777216.0);
    ASSERT(xr_numeric_int_to_float(INT64_C(16777219), XR_NATIVE_U64, XR_NATIVE_F32, 64) ==
           16777220.0);
    ASSERT(xr_numeric_int_to_float(xr_numeric_i64_from_bits(UINT64_MAX), XR_NATIVE_U64,
                                   XR_NATIVE_F64, 64) ==
           18446744073709551616.0);
    ASSERT(xr_numeric_int_to_float(INT64_MIN, XR_NATIVE_I64, XR_NATIVE_F64, 64) ==
           -9223372036854775808.0);
}

TEST(numeric_conversion_f64_to_f32_has_frozen_edges) {
    double min_subnormal = xr_numeric_double_from_bits(UINT64_C(874) << 52);
    double half_min_subnormal = xr_numeric_double_from_bits(UINT64_C(873) << 52);
    ASSERT(xr_numeric_f64_to_f32(min_subnormal) == min_subnormal);
    ASSERT_EQ_UINT(xr_numeric_double_to_bits(xr_numeric_f64_to_f32(half_min_subnormal)), 0);
    ASSERT_EQ_UINT(xr_numeric_double_to_bits(xr_numeric_f64_to_f32(
                       xr_numeric_double_from_bits(UINT64_C(0x7ff123456789abcd)))),
                   xr_numeric_double_to_bits(
                       (double) xr_numeric_float_from_bits(XR_NUMERIC_CANONICAL_F32_NAN)));
    ASSERT_EQ_UINT(xr_numeric_double_to_bits(xr_numeric_f64_to_f32(
                       xr_numeric_double_from_bits(UINT64_C(0x7ff0000000000000)))),
                   UINT64_C(0x7ff0000000000000));
}

TEST(numeric_width_owner_freezes_lowbits_sign_extension_rounding_nan_and_overflow) {
    ASSERT_EQ_INT(xr_numeric_narrow_i8(INT64_C(0x1ff)),
                  -1);
    ASSERT_EQ_INT(xr_numeric_narrow_u8(INT64_C(0x1ff)),
                  255);
    ASSERT_EQ_INT(xr_numeric_narrow_i16(INT64_C(0x18000)),
                  INT16_MIN);
    ASSERT_EQ_INT(xr_numeric_narrow_u16(INT64_C(0x18000)),
                  UINT16_C(0x8000));
    ASSERT_EQ_INT(xr_numeric_narrow_i32(INT64_C(0x180000000)),
                  INT32_MIN);
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_narrow_u32(INT64_C(0x180000000))),
                   UINT32_C(0x80000000));

    ASSERT_EQ_INT(xr_numeric_widen_i8(INT64_C(0xff)),
                  -1);
    ASSERT_EQ_INT(xr_numeric_widen_u8(INT64_C(0xff)),
                  255);
    ASSERT_EQ_INT(xr_numeric_widen_i16(INT64_C(0xffff)),
                  -1);
    ASSERT_EQ_INT(xr_numeric_widen_u16(INT64_C(0xffff)),
                  65535);
    ASSERT_EQ_INT(xr_numeric_widen_i32(INT64_C(0xffffffff)),
                  -1);
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(xr_numeric_widen_u32(-INT64_C(1))),
                   UINT32_MAX);

    double rounded = xr_numeric_narrow_f32(16777217.0);
    ASSERT(rounded == 16777216.0);
    double nan = xr_numeric_narrow_f32(xr_numeric_double_from_bits(UINT64_C(0x7ff123456789abcd)));
    ASSERT_EQ_UINT(xr_numeric_double_to_bits(nan),
                   xr_numeric_double_to_bits(
                       (double) xr_numeric_float_from_bits(XR_NUMERIC_CANONICAL_F32_NAN)));
    double overflow = xr_numeric_narrow_f32(xr_numeric_power_of_two(128));
    ASSERT_EQ_UINT(xr_numeric_double_to_bits(overflow), UINT64_C(0x7ff0000000000000));
    ASSERT(xr_numeric_widen_f32(16777217.0) == 16777216.0);
}

TEST(numeric_conversion_float_to_integer_checks_before_cast) {
    int64_t out = 123;
    ASSERT_TRUE(xr_numeric_float_to_int(255.99, XR_NATIVE_U8, 64, &out));
    ASSERT_EQ_INT(out, 255);
    ASSERT_TRUE(xr_numeric_float_to_int(-0.99, XR_NATIVE_U8, 64, &out));
    ASSERT_EQ_INT(out, 0);
    ASSERT_FALSE(xr_numeric_float_to_int(256.0, XR_NATIVE_U8, 64, &out));
    ASSERT_TRUE(xr_numeric_float_to_int(-128.99, XR_NATIVE_I8, 64, &out));
    ASSERT_EQ_INT(out, -128);
    ASSERT_FALSE(xr_numeric_float_to_int(-129.0, XR_NATIVE_I8, 64, &out));
    ASSERT_FALSE(xr_numeric_float_to_int(
        xr_numeric_double_from_bits(UINT64_C(0x7ff8000000000000)), XR_NATIVE_I64, 64, &out));
    ASSERT_FALSE(xr_numeric_float_to_int(
        xr_numeric_double_from_bits(UINT64_C(0x7ff0000000000000)), XR_NATIVE_I64, 64, &out));
    ASSERT_TRUE(xr_numeric_float_to_int(18446744073709549568.0, XR_NATIVE_U64, 64, &out));
    ASSERT_EQ_UINT(xr_numeric_i64_to_bits(out), UINT64_C(0xfffffffffffff800));
    ASSERT_FALSE(xr_numeric_float_to_int(18446744073709551616.0, XR_NATIVE_U64, 64, &out));
}

TEST(bits_core_exact_width_queries) {
    ASSERT_EQ_INT(xr_bits_exact_popcount(-1, XR_NATIVE_I8), 8);
    ASSERT_EQ_INT(xr_bits_exact_popcount(-1, XR_NATIVE_I16), 16);
    ASSERT_EQ_INT(xr_bits_exact_popcount(-1, XR_NATIVE_I32), 32);
    ASSERT_EQ_INT(xr_bits_exact_popcount(-1, XR_NATIVE_I64), 64);
    ASSERT_EQ_INT(xr_bits_exact_leading_zeros(0, XR_NATIVE_U8), 8);
    ASSERT_EQ_INT(xr_bits_exact_leading_zeros(1, XR_NATIVE_U16), 15);
    ASSERT_EQ_INT(xr_bits_exact_trailing_zeros(0, XR_NATIVE_U32), 32);
    ASSERT_EQ_INT(xr_bits_exact_trailing_zeros(0x100, XR_NATIVE_U64), 8);
}

TEST(bits_not_owner_freezes_signed_64_bit_edges) {
    ASSERT_EQ_INT(xr_bits_not_i64(INT64_C(0)), -INT64_C(1));
    ASSERT_EQ_INT(xr_bits_not_i64(INT64_C(1)), -INT64_C(2));
    ASSERT_EQ_INT(xr_bits_not_i64(-INT64_C(1)), INT64_C(0));
    ASSERT_EQ_INT(xr_bits_not_i64(INT64_MAX), INT64_MIN);
    ASSERT_EQ_INT(xr_bits_not_i64(INT64_MIN), INT64_MAX);
    ASSERT_EQ_INT(xr_bits_not_i64(INT64_MIN),
                  INT64_MAX);
}

TEST(bits_core_exact_width_preserves_type_pattern) {
    ASSERT_EQ_INT(xr_bits_exact_byteswap(0x12, XR_NATIVE_U8), 0x12);
    ASSERT_EQ_INT(xr_bits_exact_byteswap(0x1234, XR_NATIVE_U16), 0x3412);
    ASSERT_EQ_INT(xr_bits_exact_byteswap(0x80ff, XR_NATIVE_I16), -128);
    ASSERT_EQ_INT(xr_bits_exact_rotate_left(0x81, 1, XR_NATIVE_U8), 3);
    ASSERT_EQ_INT(xr_bits_exact_rotate_right(1, 1, XR_NATIVE_U8), 128);
    ASSERT_EQ_INT(xr_bits_exact_rotate_left(-128, -1, XR_NATIVE_I8), 64);
    ASSERT_EQ_INT(xr_bits_exact_kernel_rotl(0x81, 1, XR_NATIVE_U8),
                  3);
    ASSERT_EQ_INT(xr_bits_exact_kernel_mul_high(0xff, 2, XR_NATIVE_U8),
                  1);
}

TEST(bits_core_rotate_count_is_euclidean_mod_width) {
    static const uint8_t widths[] = {XR_NATIVE_I8,  XR_NATIVE_U16,   XR_NATIVE_I32,
                                     XR_NATIVE_U64, XR_NATIVE_ISIZE, XR_NATIVE_USIZE};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
        uint8_t native_type = widths[i];
        int64_t value = xr_bits_exact_restore(UINT64_C(0x81), native_type);
        uint8_t width = xr_bits_exact_width(native_type);
        ASSERT_EQ_INT(xr_bits_exact_rotate_left(value, -1, native_type),
                      xr_bits_exact_rotate_right(value, 1, native_type));
        ASSERT_EQ_INT(xr_bits_exact_rotate_left(value, width + 3, native_type),
                      xr_bits_exact_rotate_left(value, 3, native_type));
        ASSERT_EQ_INT(xr_bits_exact_rotate_right(xr_bits_exact_rotate_left(value, -65, native_type),
                                                 -65, native_type),
                      value);
    }
}

TEST(bits_core_aot_rotate_macros_match_exact_semantics) {
    ASSERT_EQ_INT(XR_BITS_ROTL8(UINT8_C(0x81), 1), UINT8_C(0x03));
    ASSERT_EQ_INT(XR_BITS_ROTR8(UINT8_C(0x01), 1), UINT8_C(0x80));
    ASSERT_EQ_INT(XR_BITS_ROTL16(UINT16_C(0x8001), -1), UINT16_C(0xc000));
    ASSERT_EQ_INT(XR_BITS_ROTR16(UINT16_C(0x0003), 17), UINT16_C(0x8001));
    ASSERT_EQ_INT(XR_BITS_ROTL32(UINT32_C(0x80000001), 33), UINT32_C(0x00000003));
    ASSERT_EQ_INT(XR_BITS_ROTR32(UINT32_C(0x00000003), -1), UINT32_C(0x00000006));
    ASSERT_EQ_INT(XR_BITS_ROTL64(UINT64_C(0x8000000000000001), 65), UINT64_C(3));
    ASSERT_EQ_INT(XR_BITS_ROTR64(UINT64_C(3), 1), UINT64_C(0x8000000000000001));
}

TEST(atomic_load_core_freezes_ordering_without_aliases) {
    XrAtomicLoadPlan relaxed = xr_atomic_load_plan_core(0);
    XrAtomicLoadPlan acquire = xr_atomic_load_plan_core(3);
    XrAtomicLoadPlan invalid = xr_atomic_load_plan_core(99);

    ASSERT(xr_atomic_load_plan_is_exact_core(relaxed));
    ASSERT(xr_atomic_load_plan_is_exact_core(acquire));
    ASSERT_EQ_INT(relaxed.order, XR_ATOMIC_LOAD_ORDER_RELAXED);
    ASSERT_EQ_INT(acquire.order, XR_ATOMIC_LOAD_ORDER_ACQUIRE);
    ASSERT_EQ_INT(xr_atomic_load_plan_core(4).order, XR_ATOMIC_LOAD_ORDER_SEQ_CST);
    ASSERT_FALSE(xr_atomic_load_plan_is_exact_core(invalid));
    ASSERT_EQ_INT(invalid.canonical_ordering, 4);
}

TEST(atomic_store_core_freezes_ordering_without_aliases) {
    XrAtomicStorePlan relaxed = xr_atomic_store_plan_core(1);
    XrAtomicStorePlan release = xr_atomic_store_plan_core(3);
    XrAtomicStorePlan invalid = xr_atomic_store_plan_core(99);

    ASSERT(xr_atomic_store_plan_is_exact_core(relaxed));
    ASSERT(xr_atomic_store_plan_is_exact_core(release));
    ASSERT_EQ_INT(relaxed.order, XR_ATOMIC_STORE_ORDER_RELAXED);
    ASSERT_EQ_INT(release.order, XR_ATOMIC_STORE_ORDER_RELEASE);
    ASSERT_EQ_INT(xr_atomic_store_plan_core(4).order, XR_ATOMIC_STORE_ORDER_SEQ_CST);
    ASSERT_FALSE(xr_atomic_store_plan_is_exact_core(invalid));
    ASSERT_EQ_INT(invalid.canonical_ordering, 4);
}

typedef struct AtomicF64Worker {
    _Atomic(int64_t) *storage;
    double previous[256];
} AtomicF64Worker;

static void *atomic_f64_worker(void *opaque) {
    AtomicF64Worker *worker = opaque;
    for (size_t index = 0u; index < 256u; ++index)
        worker->previous[index] = xr_atomic_f64_fetch_update_core(worker->storage, 1.0, 0, 3);
    return NULL;
}

TEST(atomic_f64_updates_are_linearizable_under_contention) {
    _Atomic(int64_t) storage;
    atomic_init(&storage, 0);
    xr_thread_t threads[4];
    AtomicF64Worker workers[4] = {0};
    size_t started = 0u;
    for (; started < 4u; ++started) {
        workers[started].storage = &storage;
        if (!xr_thread_create(&threads[started], atomic_f64_worker, &workers[started]))
            break;
    }
    int join_result = 0;
    for (size_t index = 0u; index < started; ++index)
        join_result |= xr_thread_join(threads[index], NULL);
    ASSERT_EQ_UINT(started, 4u);
    ASSERT_EQ_INT(join_result, 0);
    uint8_t seen[1024] = {0};
    for (size_t thread = 0u; thread < 4u; ++thread) {
        for (size_t index = 0u; index < 256u; ++index) {
            double previous = workers[thread].previous[index];
            ASSERT(previous >= 0.0 && previous < 1024.0);
            uint32_t ordinal = (uint32_t) previous;
            ASSERT(previous == (double) ordinal);
            ASSERT_EQ_INT(seen[ordinal], 0);
            seen[ordinal] = 1u;
        }
    }
    int64_t bits = atomic_load(&storage);
    double result;
    memcpy(&result, &bits, sizeof(result));
    ASSERT(result == 1024.0);
}

TEST(atomic_f64_update_preserves_old_value_and_ieee_bits) {
    for (int64_t ordering = 0; ordering <= 4; ++ordering) {
        _Atomic(int64_t) storage;
        double initial = 1.5;
        int64_t bits;
        memcpy(&bits, &initial, sizeof(bits));
        atomic_init(&storage, bits);
        ASSERT(xr_atomic_f64_fetch_update_core(&storage, 2.25, 0, ordering) == 1.5);
        ASSERT(xr_atomic_f64_fetch_update_core(&storage, 2.25, 1, ordering) == 3.75);
        ASSERT_EQ_INT(atomic_load(&storage), bits);

        atomic_store(&storage, INT64_MIN);
        double previous = xr_atomic_f64_fetch_update_core(&storage, 0.0, 1, ordering);
        memcpy(&bits, &previous, sizeof(bits));
        ASSERT_EQ_INT(bits, INT64_MIN);
        ASSERT_EQ_INT(atomic_load(&storage), INT64_MIN);
        previous = xr_atomic_f64_fetch_update_core(&storage, 0.0, 0, ordering);
        memcpy(&bits, &previous, sizeof(bits));
        ASSERT_EQ_INT(bits, INT64_MIN);
        ASSERT_EQ_INT(atomic_load(&storage), 0);

        const int64_t nan_bits = INT64_C(0x7ff8000000000042);
        atomic_store(&storage, nan_bits);
        previous = xr_atomic_f64_fetch_update_core(&storage, 1.0, 0, ordering);
        memcpy(&bits, &previous, sizeof(bits));
        ASSERT_EQ_INT(bits, nan_bits);
        bits = atomic_load(&storage);
        ASSERT_EQ_INT(bits & INT64_C(0x7ff0000000000000), INT64_C(0x7ff0000000000000));
        ASSERT((bits & INT64_C(0x000fffffffffffff)) != 0);
    }
}

typedef struct AtomicStorageWorker {
    XrAtomicStorageCore *storage;
    uint32_t *published;
    uint32_t index;
    uint32_t observed_sum;
    uint32_t failures;
    XrAtomicStorageRelease released;
} AtomicStorageWorker;

static void *atomic_storage_worker(void *opaque) {
    AtomicStorageWorker *worker = opaque;
    for (uint32_t iteration = 0u; iteration < 256u; ++iteration) {
        if (!xr_atomic_storage_retain_core(worker->storage)) {
            ++worker->failures;
            break;
        }
        xr_atomic_i64_fetch_add_core(&worker->storage->value, 1, 0);
        if (xr_atomic_storage_release_core(worker->storage) != XR_ATOMIC_STORAGE_RELEASE_RETAINED)
            ++worker->failures;
    }
    worker->published[worker->index] = worker->index + 1u;
    worker->released = xr_atomic_storage_release_core(worker->storage);
    if (worker->released == XR_ATOMIC_STORAGE_RELEASE_LAST) {
        for (uint32_t index = 0u; index < 4u; ++index)
            worker->observed_sum += worker->published[index];
    }
    return NULL;
}

TEST(atomic_storage_last_release_observes_all_owners) {
    XrAtomicStorageCore storage;
    xr_atomic_storage_init_core(&storage, 0);
    for (uint32_t index = 1u; index < 4u; ++index)
        ASSERT(xr_atomic_storage_retain_core(&storage));
    uint32_t published[4] = {0};
    xr_thread_t threads[4];
    AtomicStorageWorker workers[4] = {0};
    size_t started = 0u;
    for (; started < 4u; ++started) {
        workers[started].storage = &storage;
        workers[started].published = published;
        workers[started].index = (uint32_t) started;
        if (!xr_thread_create(&threads[started], atomic_storage_worker, &workers[started]))
            break;
    }
    int joined = 0;
    for (size_t index = 0u; index < started; ++index)
        joined |= xr_thread_join(threads[index], NULL);
    for (size_t index = started; index < 4u; ++index)
        (void) xr_atomic_storage_release_core(&storage);
    ASSERT_EQ_UINT(started, 4u);
    ASSERT_EQ_INT(joined, 0);
    uint32_t last = 0u;
    for (size_t index = 0u; index < 4u; ++index) {
        ASSERT_EQ_UINT(workers[index].failures, 0u);
        if (workers[index].released == XR_ATOMIC_STORAGE_RELEASE_LAST) {
            ++last;
            ASSERT_EQ_UINT(workers[index].observed_sum, 10u);
        } else {
            ASSERT_EQ_INT(workers[index].released, XR_ATOMIC_STORAGE_RELEASE_RETAINED);
        }
    }
    ASSERT_EQ_UINT(last, 1u);
    ASSERT_EQ_UINT(atomic_load(&storage.owners), 0u);
    ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage.value, 4), 1024);
}

TEST(atomic_storage_copy_keeps_identity_and_count_bounds) {
    XrAtomicStorageCore storage;
    xr_atomic_storage_init_core(&storage, 40);
    XrAtomicStorageCore *alias = &storage;
    ASSERT(xr_atomic_storage_retain_core(alias));
    ASSERT_EQ_INT(xr_atomic_i64_fetch_add_core(&alias->value, 2, 4), 40);
    ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage.value, 4), 42);
    ASSERT_EQ_INT(xr_atomic_storage_release_core(&storage), XR_ATOMIC_STORAGE_RELEASE_RETAINED);
    ASSERT_EQ_INT(xr_atomic_i64_load_core(&alias->value, 4), 42);
    ASSERT_EQ_INT(xr_atomic_storage_release_core(alias), XR_ATOMIC_STORAGE_RELEASE_LAST);
    /* Stack storage remains allocated here solely to probe forbidden resurrection. */
    ASSERT_FALSE(xr_atomic_storage_retain_core(&storage));
    ASSERT_EQ_INT(xr_atomic_storage_release_core(&storage), XR_ATOMIC_STORAGE_RELEASE_INVALID);
    atomic_store(&storage.owners, UINT32_MAX);
    ASSERT_FALSE(xr_atomic_storage_retain_core(&storage));
    ASSERT_EQ_INT(atomic_load(&storage.owners), UINT32_MAX);
}

TEST(atomic_scalar_operations_preserve_old_values_and_wrap) {
    for (int64_t ordering = 0; ordering <= 4; ++ordering) {
        _Atomic(int64_t) storage;
        atomic_init(&storage, 40);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), 40);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_add_core(&storage, 2, ordering), 40);
        ASSERT_EQ_INT(xr_atomic_i64_exchange_core(&storage, 7, ordering), 42);
        int64_t expected = 7;
        ASSERT(xr_atomic_i64_compare_exchange_core(&storage, &expected, 9, ordering));
        ASSERT_EQ_INT(expected, 7);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), 9);
        ASSERT_FALSE(xr_atomic_i64_compare_exchange_core(&storage, &expected, 11, ordering));
        ASSERT_EQ_INT(expected, 9);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), 9);
        xr_atomic_i64_store_core(&storage, INT64_MAX, ordering);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_add_core(&storage, 1, ordering), INT64_MAX);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), INT64_MIN);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_sub_core(&storage, 1, ordering), INT64_MIN);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), INT64_MAX);
        xr_atomic_i64_store_core(&storage, 0, ordering);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_sub_core(&storage, INT64_MIN, ordering), 0);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), INT64_MIN);
        xr_atomic_i64_store_core(&storage, 0, ordering);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_xor_core(&storage, 1, ordering), 0);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), 1);
        ASSERT_EQ_INT(xr_atomic_i64_fetch_xor_core(&storage, 1, ordering), 1);
        ASSERT_EQ_INT(xr_atomic_i64_load_core(&storage, ordering), 0);
    }
}

TEST(numeric_core_to_fixed_decimals_clamps) {
    ASSERT_EQ_INT(xr_numeric_core_to_fixed_decimals(-10), 0);
    ASSERT_EQ_INT(xr_numeric_core_to_fixed_decimals(3), 3);
    ASSERT_EQ_INT(xr_numeric_core_to_fixed_decimals(99), XR_TOFIXED_MAX_DECIMALS);
}

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("Numeric Core - Scalar Methods");
RUN_TEST(numeric_core_format_i64_handles_boundaries);
RUN_TEST(numeric_core_format_i64_rejects_short_buffer);
RUN_TEST(numeric_core_hex_matches_signed_magnitude_rule);
RUN_TEST(numeric_core_abs_wraps_int64_min);
RUN_TEST(numeric_core_integer_arithmetic_wraps);
RUN_TEST(numeric_neg_owner_freezes_scalar_bits);
RUN_TEST(int_div_mod_owner_freezes_signed_unsigned_and_zero_edges);
RUN_TEST(integer_divmod_preserves_exact_width_and_signedness);
RUN_TEST(numeric_core_shift_counts_are_mod64);
RUN_TEST(bitwise_binary_owner_freezes_scalar_edges);
RUN_TEST(numeric_width_owner_freezes_lowbits_sign_extension_rounding_nan_and_overflow);
RUN_TEST(numeric_conversion_integer_matrix_is_bit_defined);
RUN_TEST(numeric_conversion_integer_to_float_is_round_to_even);
RUN_TEST(numeric_conversion_f64_to_f32_has_frozen_edges);
RUN_TEST(numeric_conversion_float_to_integer_checks_before_cast);
RUN_TEST(bits_core_exact_width_queries);
RUN_TEST(bits_not_owner_freezes_signed_64_bit_edges);
RUN_TEST(bits_core_exact_width_preserves_type_pattern);
RUN_TEST(bits_core_rotate_count_is_euclidean_mod_width);
RUN_TEST(bits_core_aot_rotate_macros_match_exact_semantics);
RUN_TEST(atomic_load_core_freezes_ordering_without_aliases);
RUN_TEST(atomic_store_core_freezes_ordering_without_aliases);
RUN_TEST(atomic_f64_update_preserves_old_value_and_ieee_bits);
RUN_TEST(atomic_f64_updates_are_linearizable_under_contention);
RUN_TEST(atomic_scalar_operations_preserve_old_values_and_wrap);
RUN_TEST(atomic_storage_copy_keeps_identity_and_count_bounds);
RUN_TEST(atomic_storage_last_release_observes_all_owners);
RUN_TEST(numeric_core_to_fixed_decimals_clamps);

TEST_MAIN_END()
