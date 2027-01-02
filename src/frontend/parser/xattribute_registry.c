/*
 * xray - Lightweight typed scripting with native concurrency
 * Public attribute registry shared by language tooling.
 */

#include "xattribute_registry.h"
#include "../../base/xspelling.h"
#include <string.h>

static const XrPublicAttributeInfo g_public_attributes[] = {
#define XR_PUBLIC_ATTRIBUTE(id, spelling, targets, arguments, category, phase, production, impact, \
                            stability)                                                             \
    {ATTR_##id, spelling, targets, arguments, category, phase, production, impact, stability},
#include "xattribute_registry.def"
#undef XR_PUBLIC_ATTRIBUTE
};

size_t xr_public_attribute_count(void) {
    return sizeof(g_public_attributes) / sizeof(g_public_attributes[0]);
}

XR_FUNC const XrPublicAttributeInfo *xr_public_attribute_by_kind(AttributeKind kind) {

    /* Parameterized @test forms share the base registry entry. */
    if (kind == ATTR_TEST_SKIP || kind == ATTR_TEST_TIMEOUT || kind == ATTR_TEST_PANICS)
        kind = ATTR_TEST;
    for (size_t i = 0; i < xr_public_attribute_count(); i++) {

        if (g_public_attributes[i].kind == kind)
            return &g_public_attributes[i];
    }
    return NULL;
}

XR_FUNC const XrPublicAttributeInfo *xr_public_attribute_by_name(const char *name, size_t length) {

    if (!name)
        return NULL;
    for (size_t i = 0; i < xr_public_attribute_count(); i++) {

        const char *spelling = g_public_attributes[i].spelling;
        size_t matched = 0;
        for (;;) {

            char byte = spelling[matched];
            if (matched == length) {
                if (!byte) return &g_public_attributes[i];
                break;
            }
            if (!byte) break;

            if (byte != name[matched]) break;
            ++matched;
        }
    }
    return NULL;
}

XR_FUNC const XrPublicAttributeInfo *xr_public_attribute_meant(const char *name, size_t length) {
    XrSpelling spelling = {0};
    for (size_t i = 0; i < xr_public_attribute_count(); i++) {
        const char *known = g_public_attributes[i].spelling;
        xr_spelling_try(&spelling, name, length, known, strlen(known), (uint32_t) i + 1);
    }
    const uint32_t meant = xr_spelling_meant(&spelling);
    return meant ? &g_public_attributes[meant - 1] : NULL;
}
