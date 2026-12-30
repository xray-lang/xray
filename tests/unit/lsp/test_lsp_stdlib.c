/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lsp_stdlib.c - Unit tests for generated LSP stdlib metadata
 */

#include <stdio.h>
#include <string.h>
#include "../../../src/app/lsp/xlsp_stdlib.h"

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) static void test_##name(void)
#define RUN_TEST(name)                                                                             \
    do {                                                                                           \
        printf("  Testing %s... ", #name);                                                         \
        test_##name();                                                                             \
        printf("PASS\n");                                                                          \
        tests_passed++;                                                                            \
    } while (0)

#define ASSERT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL at line %d: %s\n", __LINE__, #cond);                                      \
            tests_failed++;                                                                        \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define ASSERT_STR_EQ(a, b) ASSERT(strcmp((a), (b)) == 0)

TEST(generated_modules_use_real_stdlib_names) {
    int count = 0;
    const XlspModuleInfo *modules = xlsp_stdlib_get_modules(&count);
    ASSERT(modules != NULL);
    ASSERT(count >= 20);
    ASSERT(xlsp_stdlib_find_module("io") != NULL);
    ASSERT(xlsp_stdlib_find_module("url") != NULL);
    ASSERT(xlsp_stdlib_find_module("fs") == NULL);
}

TEST(generated_constants_preserve_kind_and_signature) {
    const XlspModuleInfo *os = xlsp_stdlib_find_module("os");
    ASSERT(os != NULL);
    const XlspSymbolInfo *eol = xlsp_stdlib_find_symbol(os, "eol");
    ASSERT(eol != NULL);
    ASSERT(eol->kind == XLSP_SYM_CONSTANT);
    ASSERT_STR_EQ(eol->signature, "string");
}

TEST(generated_encoding_types_track_pure_module_exports) {
    const XlspModuleInfo *encoding = xlsp_stdlib_find_module("encoding");
    ASSERT(encoding != NULL);

    const XlspSymbolInfo *order = xlsp_stdlib_find_symbol(encoding, "ByteOrder");
    ASSERT(order != NULL);
    ASSERT(order->kind == XLSP_SYM_CLASS);
    ASSERT_STR_EQ(order->signature, "type ByteOrder");

    ASSERT(xlsp_stdlib_find_symbol(encoding, "LE") == NULL);
    ASSERT(xlsp_stdlib_find_symbol(encoding, "BE") == NULL);
}

TEST(generated_throwing_pure_exports_preserve_signatures) {
    const XlspModuleInfo *encoding = xlsp_stdlib_find_module("encoding");
    ASSERT(encoding != NULL);
    const XlspSymbolInfo *decode = xlsp_stdlib_find_symbol(encoding, "hexDecode");
    ASSERT(decode != NULL);
    ASSERT(decode->kind == XLSP_SYM_FUNCTION);
    ASSERT_STR_EQ(decode->signature, "fn(hex: string) throws(HexError): Array<u8>");
    ASSERT(xlsp_stdlib_find_symbol(encoding, "_hexVal") == NULL);

    decode = xlsp_stdlib_find_symbol(encoding, "utf16Decode");
    ASSERT(decode != NULL);
    ASSERT_STR_EQ(decode->signature,
                  "fn(data: Slice<u8>, order?: ByteOrder, bom?: Utf16Bom) throws(Utf16Error): string");

    const XlspModuleInfo *base64 = xlsp_stdlib_find_module("base64");
    ASSERT(base64 != NULL);
    decode = xlsp_stdlib_find_symbol(base64, "decode");
    ASSERT(decode != NULL);
    ASSERT_STR_EQ(decode->signature,
                  "fn(text: string, options?: Base64Options) throws(Base64Error): Array<u8>");
    const XlspSymbolInfo *preset = xlsp_stdlib_find_symbol(base64, "URL_SAFE_NO_PAD");
    ASSERT(preset != NULL);
    ASSERT(preset->kind == XLSP_SYM_CONSTANT);
    ASSERT_STR_EQ(preset->signature, "Base64Options");
}

TEST(generated_parallel_exports_preserve_effects) {
    const XlspModuleInfo *parallel = xlsp_stdlib_find_module("parallel");
    ASSERT(parallel != NULL);
    const XlspSymbolInfo *map = xlsp_stdlib_find_symbol(parallel, "map");
    ASSERT(map != NULL);
    ASSERT_STR_EQ(map->signature,
                  "fn(range: Range<i64>, body: nosuspend sendable fn(i64) -> T, options?: Options) "
                  "throws(ParallelError): Array<T>");
    const XlspSymbolInfo *map_into = xlsp_stdlib_find_symbol(parallel, "mapInto");
    ASSERT(map_into != NULL);
    ASSERT_STR_EQ(map_into->signature,
                  "fn(range: Range<i64>, output: ref Array<T>, body: nosuspend sendable fn(i64) -> T, "
                  "options?: Options) throws(ParallelError): ()");
    const XlspSymbolInfo *reduce = xlsp_stdlib_find_symbol(parallel, "reduce");
    ASSERT(reduce != NULL);
    ASSERT_STR_EQ(reduce->signature,
                  "fn(range: Range<i64>, initial: move A, body: nosuspend sendable fn(i64) -> A, "
                  "combine: nosuspend sendable fn(A, A) -> A, "
                  "options?: Options) throws(ParallelError): A");
}

TEST(generated_exports_carry_their_comments) {
    const XlspModuleInfo *url = xlsp_stdlib_find_module("url");
    ASSERT(url != NULL);

    const XlspSymbolInfo *decode = xlsp_stdlib_find_symbol(url, "decode");
    ASSERT(decode != NULL);
    ASSERT(decode->kind == XLSP_SYM_FUNCTION);
    ASSERT_STR_EQ(decode->signature, "fn(text: string) throws(UrlError): string");
    ASSERT_STR_EQ(decode->documentation, "Read the escapes of a text.");

    const XlspSymbolInfo *type = xlsp_stdlib_find_symbol(url, "Url");
    ASSERT(type != NULL);
    ASSERT(type->kind == XLSP_SYM_CLASS);
    ASSERT_STR_EQ(type->documentation, "A URL, or a reference that is relative to one.");
}

TEST(generated_handle_types_surface_as_classes) {
    const XlspModuleInfo *path = xlsp_stdlib_find_module("path");
    ASSERT(path != NULL);
    const XlspSymbolInfo *type = xlsp_stdlib_find_symbol(path, "Path");
    ASSERT(type != NULL);
    ASSERT(type->kind == XLSP_SYM_CLASS);
    ASSERT_STR_EQ(type->signature, "type Path");
}

int main(void) {
    printf("test_lsp_stdlib:\n");
    RUN_TEST(generated_modules_use_real_stdlib_names);
    RUN_TEST(generated_constants_preserve_kind_and_signature);
    RUN_TEST(generated_encoding_types_track_pure_module_exports);
    RUN_TEST(generated_throwing_pure_exports_preserve_signatures);
    RUN_TEST(generated_parallel_exports_preserve_effects);
    RUN_TEST(generated_exports_carry_their_comments);
    RUN_TEST(generated_handle_types_surface_as_classes);

    printf("\n%d tests passed, %d tests failed\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
