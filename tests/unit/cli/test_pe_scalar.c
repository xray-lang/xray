/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_pe_scalar.c - Admission of the object and the DLL of a Windows scalar bridge
 *
 * The object and the image are written here byte by byte, so the test runs on every host. Each
 * refusal changes one field of an accepted input. Every read stays inside the given size: the
 * inputs lie in allocations of exactly that size, which an address sanitizer guards.
 */
#include "../test_framework.h"
#include "app/cli/xcli_pe_scalar.h"

#include <stdlib.h>
#include <string.h>

enum {
    OBJECT_TEXT = 100, OBJECT_DIRECTIVES = 108, OBJECT_SYMBOLS = 112, OBJECT_STRINGS = 166,
    OBJECT_SIZE = OBJECT_STRINGS + 4 + 13,
    COFF = 68, OPTIONAL_HEADER = 88, CODE_ROW = 328, DATA_ROW = 368, CODE = 512, DATA = 1024,
    DEBUG_ROWS = DATA + 128, IMAGE_SIZE = 1536,
};

static const char bridge[] = "xrp_call_one";
static const uint8_t code[8] = {0x48, 0x8d, 0x04, 0x09, 0xc3, 0xcc, 0xcc, 0xcc};

typedef struct Change {
    const char *what;
    size_t at;
    uint32_t value;
    int width;
} Change;

static void put(uint8_t *bytes, size_t at, uint32_t value, int width) {
    for (int i = 0; i < width; ++i) bytes[at + (size_t)i] = (uint8_t)(value >> (8 * i));
}

static void put_section(uint8_t *row, const char *name, uint32_t size, uint32_t rva, uint32_t raw_size,
    uint32_t raw, uint32_t flags) {
    memcpy(row, name, strlen(name));
    put(row, 8, size, 4);
    put(row, 12, rva, 4);
    put(row, 16, raw_size, 4);
    put(row, 20, raw, 4);
    put(row, 36, flags, 4);
}

/* Two sections, and the symbols of one section and one external function. */
static void write_object(uint8_t bytes[OBJECT_SIZE]) {
    memset(bytes, 0, OBJECT_SIZE);
    put(bytes, 0, 0x8664, 2);
    put(bytes, 2, 2, 2);
    put(bytes, 8, OBJECT_SYMBOLS, 4);
    put(bytes, 12, 3, 4);
    put_section(bytes + 20, ".text$mn", 0, 0, sizeof(code), OBJECT_TEXT, 0x60500020);
    put_section(bytes + 60, ".drectve", 0, 0, 4, OBJECT_DIRECTIVES, 0x00100a00);
    memcpy(bytes + OBJECT_TEXT, code, sizeof(code));
    memcpy(bytes + OBJECT_DIRECTIVES, "  \t ", 4);
    uint8_t *symbol = bytes + OBJECT_SYMBOLS;
    memcpy(symbol, ".text$mn", 8);
    put(symbol, 12, 1, 2);
    symbol[16] = 3;
    symbol[17] = 1;
    symbol += 36;
    put(symbol, 4, 4, 4);
    put(symbol, 12, 1, 2);
    put(symbol, 14, 0x20, 2);
    symbol[16] = 2;
    put(bytes, OBJECT_STRINGS, 4 + sizeof(bridge), 4);
    memcpy(bytes + OBJECT_STRINGS + 4, bridge, sizeof(bridge));
}

/* The code, one export of it, and the two debug records that a reproducible link leaves. */
static void write_image(uint8_t bytes[IMAGE_SIZE]) {
    memset(bytes, 0, IMAGE_SIZE);
    memcpy(bytes, "MZ", 2);
    put(bytes, 60, 64, 4);
    memcpy(bytes + 64, "PE\0", 4);
    put(bytes, COFF, 0x8664, 2);
    put(bytes, COFF + 2, 2, 2);
    put(bytes, COFF + 16, 240, 2);
    put(bytes, COFF + 18, 0x2022, 2);
    put(bytes, OPTIONAL_HEADER, 0x20b, 2);
    put(bytes, OPTIONAL_HEADER + 32, 4096, 4);
    put(bytes, OPTIONAL_HEADER + 36, 512, 4);
    put(bytes, OPTIONAL_HEADER + 60, 512, 4);
    put(bytes, OPTIONAL_HEADER + 108, 16, 4);
    put(bytes, OPTIONAL_HEADER + 112, 8192, 4);
    put(bytes, OPTIONAL_HEADER + 116, 80, 4);
    put(bytes, OPTIONAL_HEADER + 160, 8192 + 128, 4);
    put(bytes, OPTIONAL_HEADER + 164, 56, 4);
    put_section(bytes + CODE_ROW, ".text", sizeof(code), 4096, 512, CODE, 0x60000020);
    put_section(bytes + DATA_ROW, ".rdata", 196, 8192, 512, DATA, 0x40000040);
    memcpy(bytes + CODE, code, sizeof(code));
    put(bytes, DATA + 20, 1, 4);
    put(bytes, DATA + 24, 1, 4);
    put(bytes, DATA + 28, 8192 + 40, 4);
    put(bytes, DATA + 32, 8192 + 44, 4);
    put(bytes, DATA + 36, 8192 + 48, 4);
    put(bytes, DATA + 40, 4096, 4);
    put(bytes, DATA + 44, 8192 + 50, 4);
    memcpy(bytes + DATA + 50, bridge, sizeof(bridge));
    for (uint32_t i = 0; i < 2; ++i) {
        uint8_t *row = bytes + DEBUG_ROWS + i * 28;
        put(row, 12, i ? 16 : 13, 4);
        put(row, 16, i ? 8 : 4, 4);
        put(row, 20, 8192 + 184 + i * 4, 4);
        put(row, 24, DATA + 184 + i * 4, 4);
    }
    put(bytes, DATA + 188, 4, 4);
}

/* Ask with an exact allocation. A refusal leaves the caller's range alone. */
static bool admits(bool image, const uint8_t *bytes, size_t size, XrCliPeTextRange *text) {
    uint8_t *exact = malloc(size ? size : 1);
    if (!exact) abort();
    memcpy(exact, bytes, size);
    *text = (XrCliPeTextRange){7, 9};
    bool accepted = image
        ? xr_cli_pe_scalar_image(exact, size, bridge, sizeof(bridge) - 1, code, sizeof(code), text)
        : xr_cli_pe_scalar_coff(exact, size, bridge, sizeof(bridge) - 1, text);
    free(exact);
    if (!accepted && (text->offset != 7 || text->length != 9)) abort();
    return accepted;
}

static int wrongly_admitted(bool image, const uint8_t *valid, size_t size, const Change *changes, size_t count) {
    int wrong = 0;
    uint8_t bytes[IMAGE_SIZE];
    XrCliPeTextRange text;
    for (size_t i = 0; i < count; ++i) {
        memcpy(bytes, valid, size);
        put(bytes, changes[i].at, changes[i].value, changes[i].width);
        if (!admits(image, bytes, size, &text)) continue;
        fprintf(stderr, "accepted although changed: %s\n", changes[i].what);
        ++wrong;
    }
    return wrong;
}

/* A shorter input is refused, and any single byte may change without a read or a range outside. */
static int unsafe_inputs(bool image, const uint8_t *valid, size_t size) {
    int wrong = 0;
    uint8_t bytes[IMAGE_SIZE];
    XrCliPeTextRange text;
    for (size_t length = 0; length < size; ++length) wrong += admits(image, valid, length, &text);
    memcpy(bytes, valid, size);
    for (size_t i = 0; i < size; ++i) {
        const uint8_t values[] = {0, 1, 0x7f, 0x80, 0xff, (uint8_t)(valid[i] + 1), (uint8_t)(valid[i] - 1)};
        for (size_t v = 0; v < sizeof(values); ++v) {
            bytes[i] = values[v];
            wrong += admits(image, bytes, size, &text) &&
                (!text.length || text.length > size || text.offset > size - text.length);
        }
        bytes[i] = valid[i];
    }
    return wrong;
}

TEST(object_of_one_leaf_function) {
    uint8_t bytes[OBJECT_SIZE];
    write_object(bytes);
    XrCliPeTextRange text;
    ASSERT_TRUE(admits(false, bytes, sizeof(bytes), &text));
    ASSERT_EQ_INT(text.offset, OBJECT_TEXT);
    ASSERT_EQ_INT(text.length, sizeof(code));
}

TEST(object_with_anything_else_is_refused) {
    uint8_t bytes[OBJECT_SIZE];
    write_object(bytes);
    enum { FUNCTION = OBJECT_SYMBOLS + 36 };
    const Change changes[] = {
        {"another machine", 0, 0x14c, 2},
        {"an optional header", 16, 240, 2},
        {"no section", 2, 0, 2},
        {"no symbol", 12, 0, 4},
        {"a relocation of the code", 20 + 32, 1, 2},
        {"writable code", 20 + 36, 0xe0500020, 4},
        {"a linker directive", OBJECT_DIRECTIVES, '/', 1},
        {"a section with an unknown name", 60, 'x', 1},
        {"another executable section", 60 + 36, 0x60500020, 4},
        {"a function of another name", OBJECT_STRINGS + 4, 'y', 1},
        {"a longer name", OBJECT_STRINGS + 4 + 12, 'y', 1},
        {"an undefined function", FUNCTION + 12, 0, 2},
        {"a function inside the section", FUNCTION + 8, 1, 4},
        {"external data", FUNCTION + 14, 0, 2},
        {"a weak function", FUNCTION + 16, 105, 1},
        {"a private function", FUNCTION + 16, 3, 1},
        {"two external symbols", OBJECT_SYMBOLS + 16, 2, 1},
        {"auxiliary symbols past the table", FUNCTION + 17, 1, 1},
    };
    ASSERT_EQ_INT(wrongly_admitted(false, bytes, sizeof(bytes), changes, sizeof(changes) / sizeof(*changes)), 0);
}

TEST(image_of_one_leaf_function) {
    uint8_t bytes[IMAGE_SIZE];
    write_image(bytes);
    XrCliPeTextRange text;
    ASSERT_TRUE(admits(true, bytes, sizeof(bytes), &text));
    ASSERT_EQ_INT(text.offset, CODE);
    ASSERT_EQ_INT(text.length, sizeof(code));
}

TEST(image_with_anything_else_is_refused) {
    uint8_t bytes[IMAGE_SIZE];
    write_image(bytes);
    enum { DIRECTORIES = OPTIONAL_HEADER + 112 };
    const Change changes[] = {
        {"another machine", COFF, 0x14c, 2},
        {"a third section", COFF + 2, 3, 2},
        {"no DLL", COFF + 18, 0x0022, 2},
        {"an entry point", OPTIONAL_HEADER + 16, 4096, 4},
        {"an import table", DIRECTORIES + 8, 8192, 4},
        {"unwind information", DIRECTORIES + 24, 8192, 4},
        {"base relocations", DIRECTORIES + 40, 8192, 4},
        {"thread-local storage", DIRECTORIES + 72, 8192, 4},
        {"writable code", CODE_ROW + 36, 0xe0000020, 4},
        {"writable data", DATA_ROW + 36, 0xc0000040, 4},
        {"more code than the object has", CODE_ROW + 8, sizeof(code) + 1, 4},
        {"other code", CODE, 0xcc, 1},
        {"two exported functions", DATA + 20, 2, 4},
        {"two exported names", DATA + 24, 2, 4},
        {"an export that forwards", DATA + 40, 8192 + 50, 4},
        {"an export of another name", DATA + 50, 'y', 1},
        {"an unknown debug record", DEBUG_ROWS + 12, 2, 4},
        {"debug data outside its section", DEBUG_ROWS + 20, 4096, 4},
    };
    ASSERT_EQ_INT(wrongly_admitted(true, bytes, sizeof(bytes), changes, sizeof(changes) / sizeof(*changes)), 0);
}

TEST(damaged_inputs_are_read_within_their_size) {
    uint8_t object[OBJECT_SIZE], image[IMAGE_SIZE];
    write_object(object);
    write_image(image);
    ASSERT_EQ_INT(unsafe_inputs(false, object, sizeof(object)), 0);
    ASSERT_EQ_INT(unsafe_inputs(true, image, sizeof(image)), 0);
}

TEST_MAIN_BEGIN()
RUN_TEST(object_of_one_leaf_function);
RUN_TEST(object_with_anything_else_is_refused);
RUN_TEST(image_of_one_leaf_function);
RUN_TEST(image_with_anything_else_is_refused);
RUN_TEST(damaged_inputs_are_read_within_their_size);
TEST_MAIN_END()
