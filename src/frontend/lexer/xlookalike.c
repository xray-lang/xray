/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlookalike.c - Characters that are taken for those of the language
 */
#include "xlookalike.h"
#include "../../base/xutf8.h"

#include <stdio.h>

/* A range without letters. Its characters have no certain replacement unless
 * `lookalikes` names one. */
typedef struct CodeRange {
    uint32_t first, last;
} CodeRange;
static const CodeRange lookalike_ranges[] = {
    {0x0080, 0x00A0}, {0x00AD, 0x00AD}, {0x00D7, 0x00D7}, {0x00F7, 0x00F7},
    {0x2000, 0x206F}, /* spaces, dashes, quotation marks, marks of writing direction */
    {0x2190, 0x22FF}, /* arrows, signs of mathematics */
    {0x3000, 0x3004}, {0x3008, 0x3020}, /* the marks of Chinese and Japanese, without the letters 々〆〇 */
    {0xFE10, 0xFE19}, {0xFE30, 0xFE6F}, /* their vertical and small forms */
    {0xFEFF, 0xFEFF}, {0xFF01, 0xFF64}, /* full-width ASCII */
    {0xFFE0, 0xFFEE}, {0xFFF9, 0xFFFD},
};

typedef struct LookalikeRow {
    uint32_t code;
    const char *replacement;
} LookalikeRow;
static const LookalikeRow lookalikes[] = {
    {0x00D7, "*"},  {0x00F7, "/"},  {0x2010, "-"},  {0x2011, "-"},  {0x2012, "-"},  {0x2013, "-"},
    {0x2018, "'"},  {0x2019, "'"},  {0x201A, ","},  {0x201C, "\""}, {0x201D, "\""}, {0x2026, "..."},
    {0x2192, "->"}, {0x21D2, "=>"}, {0x2212, "-"},  {0x2215, "/"},  {0x2217, "*"},  {0x2223, "|"},
    {0x2236, ":"},  {0x223C, "~"},  {0x2260, "!="}, {0x2264, "<="}, {0x2265, ">="}, {0x3001, ","},
    {0x3002, "."},  {0x3008, "<"},  {0x3009, ">"},  {0x300A, "<"},  {0x300B, ">"},  {0x3010, "["},
    {0x3011, "]"},  {0x301D, "\""}, {0x301E, "\""}, {0xFF61, "."},  {0xFF64, ","},
};
/* Full-width ASCII, in order, as far as the language has the character. */
static const char *full_width(uint32_t code) {
    static const char texts[][2] = {
        "!", "\"", "", "", "%", "&", "'", "(", ")", "*", "+", ",", "-", ".", "/", "0", "1", "2", "3", "4", "5", "6", "7",
        "8", "9", ":", ";", "<", "=", ">", "?", "@", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N",
        "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z", "[", "", "]", "^", "_", "", "a", "b", "c", "d", "e",
        "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z", "{", "|",
        "}", "~"};
    _Static_assert(sizeof(texts) / sizeof(*texts) == 0xFF5F - 0xFF01, "one text for each character");
    return code >= 0xFF01 && code < 0xFF5F && texts[code - 0xFF01][0] ? texts[code - 0xFF01] : NULL;
}
static bool is_space(uint32_t code) {
    return code == 0x00A0 || (code >= 0x2000 && code <= 0x200A) || code == 0x202F || code == 0x205F || code == 0x3000;
}
static bool is_shapeless(uint32_t code) {
    return (code >= 0x0080 && code <= 0x009F) || code == 0x00AD || (code >= 0x200B && code <= 0x200F) ||
        (code >= 0x2028 && code <= 0x202E) || (code >= 0x2060 && code <= 0x206F) || code == 0xFEFF ||
        (code >= 0xFFF9 && code <= 0xFFFB);
}

bool xr_lookalike_at(const char *text, const char *end, XrLookalike *output) {
    /* The first bytes of all ranges: nearly every letter stops here. */
    if (text == end || !((unsigned char) *text == 0xC2 || (unsigned char) *text == 0xC3 || (unsigned char) *text == 0xE2 ||
            (unsigned char) *text == 0xE3 || (unsigned char) *text == 0xEF)) return false;
    uint32_t code = 0;
    const int length = xr_utf8_decode(text, (size_t) (end - text), &code);
    bool found = false;
    for (size_t i = 0; length > 0 && !found && i < sizeof(lookalike_ranges) / sizeof(*lookalike_ranges); ++i)
        found = code >= lookalike_ranges[i].first && code <= lookalike_ranges[i].last;
    if (!found) return false;
    const bool space = is_space(code), seen = !space && !is_shapeless(code);
    *output = (XrLookalike){code, length, seen, seen ? full_width(code) : space ? " " : ""};
    for (size_t i = 0; !output->replacement && i < sizeof(lookalikes) / sizeof(*lookalikes); ++i)
        if (lookalikes[i].code == code) output->replacement = lookalikes[i].replacement;
    return true;
}

void xr_lookalike_message(const XrLookalike *found, const char *text, char output[XR_LOOKALIKE_TEXT]) {
    const char *meant = found->replacement;
    const unsigned code = (unsigned) found->code;
    if (!found->seen && *meant)
        snprintf(output, XR_LOOKALIKE_TEXT, "a space of another kind (U+%04X) stands here; write an ordinary space", code);
    else if (!found->seen)
        snprintf(output, XR_LOOKALIKE_TEXT, "a character that nobody can see (U+%04X) stands here; take it out", code);
    else if (meant)
        snprintf(output, XR_LOOKALIKE_TEXT, "`%.*s` (U+%04X) can stand only in a string or a comment; write `%s`",
                 found->length, text, code, meant);
    else
        snprintf(output, XR_LOOKALIKE_TEXT, "`%.*s` (U+%04X) can stand only in a string or a comment", found->length, text, code);
}
