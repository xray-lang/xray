/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * tref_text.h - The text of a written type in a fixed buffer
 *
 * KEY CONCEPT:
 *   The formatter's own writer makes the text; only the sink is local.
 */
#ifndef TREF_TEXT_H
#define TREF_TEXT_H
#include "frontend/parser/xtype_ref.h"

typedef struct TrefText {
    char *bytes;
    size_t length, capacity;
} TrefText;

static void tref_text_add(void *user, const char *bytes, size_t length) {
    TrefText *text = user;
    for (size_t i = 0; i < length && text->length + 1 < text->capacity; ++i) text->bytes[text->length++] = bytes[i];
}

/* BUFFER always ends in NUL. Returns how many bytes it holds before that. */
static size_t tref_text(XrCompileState *state, const XrTypeRef *type, char *buffer, size_t capacity) {
    TrefText text = {buffer, 0, capacity};
    xr_compile_tref_write(state, type, &(XrTypeRefSink) {.user = &text, .text = tref_text_add});
    buffer[text.length] = '\0';
    return text.length;
}
#endif // TREF_TEXT_H
