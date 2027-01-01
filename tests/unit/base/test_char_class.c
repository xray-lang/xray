/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_char_class.c - Every byte against the characters that the classes name
 */
#include "../test_framework.h"
#include "base/xchar_class.h"
#include <string.h>

static bool one_of(unsigned byte, const char *characters) {
    return byte && byte < 0x80 && strchr(characters, (int) byte) != NULL;
}

TEST(every_byte_has_its_classes) {
    static const char digits[] = "0123456789";
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (unsigned byte = 0; byte < 256; ++byte) {
        const bool digit = one_of(byte, digits), letter = one_of(byte, letters);
        ASSERT_EQ_INT(XR_IS_DIGIT(byte) != 0, digit);
        ASSERT_EQ_INT(XR_IS_ALPHA(byte) != 0, letter);
        ASSERT_EQ_INT(XR_IS_HEX(byte) != 0, digit || one_of(byte, "abcdefABCDEF"));
        ASSERT_EQ_INT(XR_IS_IDENT(byte) != 0, digit || letter || byte == '_' || byte >= 0x80);
    }
}

TEST_MAIN_BEGIN()
RUN_TEST(every_byte_has_its_classes);
TEST_MAIN_END()
