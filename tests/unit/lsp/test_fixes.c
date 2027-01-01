/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_fixes.c - The list of fixes gives back what it took, and knows the mistake that is meant
 */
#include "lsp_test.h"
#include "app/lsp/xlsp_source_fixes.h"
#pragma push_macro("xr_realloc")
#pragma push_macro("xr_strdup")
#pragma push_macro("xr_free")
#undef xr_realloc
#undef xr_strdup
#undef xr_free
#define xr_realloc(p, n) lsp_json_realloc(p, n)
#define xr_strdup(s) lsp_json_strdup(s)
#define xr_free(p) lsp_json_free(p)
#include "app/lsp/xlsp_source_fixes.c"
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_strdup")
#pragma pop_macro("xr_realloc")

#define AT(line, character) {{line, character}, {line, character}}
enum { MISTAKES = 10 };

/* Two files. The mistakes of a line stand in no order. */
static bool fill(XlspSourceFixes *fixes) {
    static const struct { char *uri, *title; XrLspRange range; } rows[MISTAKES] = {
        {"file:///a.xr", "second", AT(1, 20)}, {"file:///a.xr", "first", AT(1, 4)}, {"file:///b.xr", "other", AT(1, 8)},
        {"file:///a.xr", "third", AT(1, 30)}, {"file:///a.xr", "twin", AT(1, 30)}, {"file:///a.xr", "below", AT(3, 2)},
        {"file:///b.xr", "1", AT(5, 0)}, {"file:///b.xr", "2", AT(6, 0)}, {"file:///b.xr", "3", AT(7, 0)},
        {"file:///b.xr", "4", AT(8, 0)},
    };
    for (size_t i = 0; i < MISTAKES; ++i) {
        const XlspSourceFix fix = {.uri = rows[i].uri, .message = "wrong", .range = rows[i].range, .title = rows[i].title,
            .target = "file:///c.xr", .text = "var", .place = {{2, 0}, {2, 5}}, .open = i == 0, .version = 7};
        const size_t count = fixes->count;
        if (!xlsp_source_fixes_add(fixes, &fix)) {
            CHECK(fixes->count == count);
            return false;
        }
    }
    return true;
}
static void titles(const XlspSourceFixes *fixes, XrLspRange range, const char *expected) {
    XrJsonValue *list = NULL;
    char text[128] = "";
    CHECK(xlsp_source_fixes_json(fixes, "file:///a.xr", range, &list) == XR_XIR_OK && list);
    for (int i = 0; i < xjson_array_len(list); ++i) {
        const char *title = xjson_get_string(xjson_array_get(list, i), "title");
        CHECK(title && strlen(text) + strlen(title) + 2 < sizeof(text));
        if (i) strcat(text, " ");
        strcat(text, title);
    }
    xjson_free(list);
    if (strcmp(text, expected)) fprintf(stderr, "expected '%s', got '%s'\n", expected, text);
    CHECK(!strcmp(text, expected));
}
static void meant(void) {
    XlspSourceFixes fixes = {0};
    CHECK(fill(&fixes));
    titles(&fixes, (XrLspRange)AT(1, 4), "first");
    titles(&fixes, (XrLspRange)AT(1, 19), "first");       // The last one before the cursor
    titles(&fixes, (XrLspRange)AT(1, 99), "third twin");  // Both begin there
    titles(&fixes, (XrLspRange)AT(1, 0), "first");        // None is before it, so the next one
    titles(&fixes, (XrLspRange)AT(2, 0), "");
    titles(&fixes, (XrLspRange){{1, 5}, {1, 25}}, "second");
    titles(&fixes, (XrLspRange){{0, 0}, {9, 0}}, "second first third twin below");
    xlsp_source_fixes_free(&fixes);
    titles(&fixes, (XrLspRange){{0, 0}, {9, 0}}, "");
    test_all_released();
}
/* One run that ends at the refused allocation; true when none was refused. */
static bool complete(size_t refused) {
    XlspSourceFixes fixes = {0};
    XrJsonValue *list = NULL;
    lsp_json_calls = 0;
    lsp_json_fail = refused;
    const bool built = fill(&fixes) &&
        xlsp_source_fixes_json(&fixes, "file:///a.xr", (XrLspRange){{0, 0}, {9, 0}}, &list) == XR_XIR_OK;
    lsp_json_fail = SIZE_MAX;
    CHECK(built == (list != NULL) && built == (lsp_json_calls <= refused));
    xjson_free(list);
    xlsp_source_fixes_free(&fixes);
    test_all_released();
    return built;
}
int main(void) {
    XrCompileResources *resources = test_ledger();
    xr_compile_resources_release(resources);
    meant();
    size_t refused = 0;
    while (!complete(refused)) ++refused;
    CHECK(refused > 100);
    printf("%zu refused allocations left nothing behind\n", refused);
    return 0;
}
