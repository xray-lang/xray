/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_ieee_add.h - Integer-only binary32/binary64 addition and nearest-even packing
 */
#ifndef XR_IEEE_ADD_H
#define XR_IEEE_ADD_H
#include "xr_ieee_core.h"
static inline uint64_t xr_ieee_round_right(uint64_t value, unsigned shift) {
    if (!shift) return value;
    if (shift > 64) return 0;
    if (shift == 64) return value > (UINT64_C(1) << 63);
    uint64_t whole = value >> shift;
    uint64_t tail = value & ((UINT64_C(1) << shift) - 1);
    uint64_t half = UINT64_C(1) << (shift - 1);
    return whole + (tail > half || (tail == half && (whole & 1)));
}
static inline uint64_t xr_ieee_pack(const XrIeeeFormat *format, XrIeeeParts parts) {
    uint64_t sign = parts.negative ? format->sign : 0;
    if (parts.nan) return format->nan;
    if (parts.infinite) return sign | format->infinity;
    if (!parts.significand) return sign;
    int high = 0;
    for (uint64_t rest = parts.significand >> 1; rest; rest >>= 1) ++high;
    int exponent = parts.exponent + high;
    uint64_t rounded;
    if (exponent < 1 - format->bias) {
        int shift = 1 - format->bias - (int) format->fraction - parts.exponent;
        rounded = shift > 0 ? xr_ieee_round_right(parts.significand, (unsigned) shift) :
            parts.significand << (unsigned) -shift;
        return sign | rounded;
    }
    int shift = high - (int) format->fraction;
    rounded = shift > 0 ? xr_ieee_round_right(parts.significand, (unsigned) shift) :
        parts.significand << (unsigned) -shift;
    if (rounded == (UINT64_C(1) << (format->fraction + 1))) { rounded >>= 1; ++exponent; }
    if (exponent > format->bias) return sign | format->infinity;
    uint64_t fraction = rounded & ((UINT64_C(1) << format->fraction) - 1);
    return sign | ((uint64_t) (exponent + format->bias) << format->fraction) | fraction;
}
static inline uint64_t xr_ieee_shift_jam(uint64_t value, unsigned shift) {
    if (!shift) return value;
    if (shift >= 64) return value != 0;
    return (value >> shift) | ((value & ((UINT64_C(1) << shift) - 1)) != 0);
}
static inline void xr_ieee_normalize(const XrIeeeFormat *format, XrIeeeParts *parts) {
    if (!parts->significand) return;
    while (!(parts->significand & (UINT64_C(1) << format->fraction))) {
        parts->significand <<= 1;
        --parts->exponent;
    }
}
static inline XrIeeeParts xr_ieee_sum(XrIeeeParts a, XrIeeeParts b) {
    if (!a.significand && !b.significand) {
        a.negative = a.negative && b.negative;
        return a;
    }
    if (!a.significand) return b;
    if (!b.significand) return a;
    if (a.exponent < b.exponent || (a.exponent == b.exponent && a.significand < b.significand)) {
        XrIeeeParts swap = a; a = b; b = swap;
    }
    uint64_t first = a.significand << 4;
    uint64_t second = xr_ieee_shift_jam(b.significand << 4, (unsigned) (a.exponent - b.exponent));
    a.significand = a.negative == b.negative ? first + second : first - second;
    a.exponent -= 4;
    if (!a.significand) a.negative = false;
    return a;
}
static inline uint64_t xr_ieee_add_parts(const XrIeeeFormat *format, XrIeeeParts a, XrIeeeParts b, bool subtract) {
    if (subtract) b.negative = !b.negative;
    if (a.nan || b.nan || (a.infinite && b.infinite && a.negative != b.negative)) return format->nan;
    if (a.infinite || b.infinite)
        return format->infinity | ((a.infinite ? a.negative : b.negative) ? format->sign : 0);
    xr_ieee_normalize(format, &a);
    xr_ieee_normalize(format, &b);
    return xr_ieee_pack(format, xr_ieee_sum(a,b));
}
#endif // XR_IEEE_ADD_H
