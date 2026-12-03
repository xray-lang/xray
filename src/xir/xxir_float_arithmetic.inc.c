/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_float_arithmetic.inc.c - Integer-only correctly rounded arithmetic
 *
 * KEY CONCEPT:
 *   Keep discarded information below guard bits until one final rounding.
 */
static XrIeeeParts float_product(XrIeeeParts a, XrIeeeParts b) {
    uint64_t low_a = (uint32_t) a.significand, high_a = a.significand >> 32;
    uint64_t low_b = (uint32_t) b.significand, high_b = b.significand >> 32;
    uint64_t low = low_a * low_b;
    uint64_t middle = high_a * low_b + (low >> 32);
    uint64_t carry = middle >> 32;
    middle = (uint32_t) middle + low_a * high_b;
    uint64_t high = high_a * high_b + carry + (middle >> 32);
    low = (middle << 32) | (uint32_t) low;
    a.exponent += b.exponent;
    a.negative = a.negative != b.negative;
    if (high) {
        unsigned shift = 1;
        for (uint64_t rest = high; rest; rest >>= 1) ++shift;
        /* A 106-bit product retains 63 bits: at least ten guard bits for f64. */
        a.significand = (high << (64 - shift)) | (low >> shift) |
            ((low & ((UINT64_C(1) << shift) - 1)) != 0);
        a.exponent += (int) shift;
    } else a.significand = low;
    return a;
}
static XrIeeeParts float_quotient(const XrIeeeFormat *format, XrIeeeParts a, XrIeeeParts b) {
    uint64_t quotient = a.significand / b.significand;
    uint64_t remainder = a.significand % b.significand;
    unsigned scale = format->fraction + 4;
    for (unsigned i = 0; i < scale; ++i) {
        remainder <<= 1;
        quotient <<= 1;
        if (remainder >= b.significand) { remainder -= b.significand; quotient |= 1; }
    }
    a.significand = quotient | (remainder != 0);
    a.exponent -= b.exponent + (int) scale;
    a.negative = a.negative != b.negative;
    return a;
}
XR_FUNC XrXirNumericStatus xr_xir_float_arithmetic(uint32_t bits, XrXirFloatOperation operation,
    uint64_t left, uint64_t right, uint64_t *output) {
    if (!output) return XR_XIR_NUMERIC_BAD_ARGUMENT;
    *output = 0;
    XrIeeeFormat format; XrIeeeParts a, b;
    if (operation < XR_XIR_FLOAT_ADD || operation > XR_XIR_FLOAT_DIVIDE ||
        !xr_ieee_format(bits, &format) || !xr_ieee_decode(bits, left, &a) || !xr_ieee_decode(bits, right, &b))
        return XR_XIR_NUMERIC_BAD_ARGUMENT;
    if (operation == XR_XIR_FLOAT_ADD || operation == XR_XIR_FLOAT_SUBTRACT) {
        *output = xr_ieee_add_parts(&format,a,b,operation == XR_XIR_FLOAT_SUBTRACT);
        return XR_XIR_NUMERIC_OK;
    }
    bool negative = a.negative != b.negative;
    uint64_t sign = negative ? format.sign : 0;
    if (a.nan || b.nan) *output = format.nan;
    else if (operation == XR_XIR_FLOAT_MULTIPLY && (a.infinite || b.infinite)) {
        *output = (!a.infinite && !a.significand) || (!b.infinite && !b.significand) ?
            format.nan : sign | format.infinity;
    } else if (operation == XR_XIR_FLOAT_DIVIDE && (a.infinite || b.infinite || !b.significand)) {
        if ((a.infinite && b.infinite) || (!a.infinite && !a.significand && !b.infinite && !b.significand))
            *output = format.nan;
        else *output = b.infinite ? sign : sign | format.infinity;
    } else {
        xr_ieee_normalize(&format, &a); xr_ieee_normalize(&format, &b);
        XrIeeeParts result = operation == XR_XIR_FLOAT_MULTIPLY ? float_product(a, b) : float_quotient(&format, a, b);
        *output = xr_ieee_pack(&format, result);
    }
    return XR_XIR_NUMERIC_OK;
}
XR_FUNC XrXirRunStatus xr_xir_float_binary(XrXirType type, XrXirFloatOperation operation,
    int64_t left, int64_t right, int64_t *output) {
    if (!output) return XR_XIR_RUN_BAD_ARGUMENT;
    *output = 0;
    if (!xr_xir_float_payload_valid(type, left) || !xr_xir_float_payload_valid(type, right))
        return XR_XIR_RUN_BAD_ARGUMENT;
    uint64_t bits = 0;
    XrXirNumericStatus status = xr_xir_float_arithmetic(xr_xir_float_bits(type), operation,
        (uint64_t) left, (uint64_t) right, &bits);
    if (status != XR_XIR_NUMERIC_OK) return XR_XIR_RUN_BAD_ARGUMENT;
    memcpy(output, &bits, sizeof(bits));
    return XR_XIR_RUN_OK;
}
