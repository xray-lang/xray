/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_value_format_core.h - Runtime-neutral value formatting rules.
 */

#ifndef XR_VALUE_FORMAT_CORE_H
#define XR_VALUE_FORMAT_CORE_H

#include "xerror_codes.h"
#include "xr_error_messages.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* These allocation-free helpers are also embedded in generated translation
 * units, where only the helpers required by that program are used. */
#if defined(__GNUC__) || defined(__clang__)
#define XR_VALUE_FORMAT_FUNCTION static inline __attribute__((unused))
#else
#define XR_VALUE_FORMAT_FUNCTION static inline
#endif

#define XR_VALUE_FORMAT_MAX_DEPTH 3
#define XR_VALUE_FORMAT_MAX_ELEMENTS 32

/* Checked, code-owned error metadata: little-endian u32 words and names
 * written as a u32 length followed by that many bytes.
 *   header  version, reference form, record kind
 *   enum    type, size, tag width, variant count, type argument count,
 *           module name, enum name, type arguments (type, array element),
 *           then per variant: name, field count, and per field a type
 *           reference, the payload offset, the field name and what the
 *           field's own type describes,
 *           then the enum-wide Checked Sendable proof (0 or 1)
 *   union   type, size, tag width, member count, then per member a type
 *           reference and payload offset, then each member's enum record
 *           with a header of its own
 *   value   what a type describes when a field, an element or a member has
 *           it. Its layout and the field names of a struct or class are in
 *           the value image, so only the other names are here:
 *             scalar, String   nothing
 *             Array, Set       its element's value
 *             Map              its key's value, then its value's
 *             nullable         what it is without null, at the same depth
 *             tuple            each field's value
 *             struct, class    name, field count, each field's value
 *             enum             record kind, name, variant count, then per
 *                              variant: name, field count, and per field a
 *                              name and its value
 *             union            record kind, member count, each member's value
 *           An error's own fields are at depth 1. A report shows no value
 *           below XR_VALUE_FORMAT_MAX_DEPTH, so one there describes nothing.
 * The header type and type arguments are LIR keys in every form; they name
 * the error and nothing resolves them. A field or member type reference is
 * an LIR key (type, array element) in the LIR form and one value image type
 * id in the image form. The LIR form has no sizes and no offsets, which are
 * facts of the value layout. LIR writes the LIR form, each backend rewrites it to
 * its own image form while it prepares its value image, and runtime readers
 * accept only the image form. */
#define XR_ERROR_METADATA_VERSION UINT32_C(5)
#define XR_ERROR_METADATA_LIR_KEYS UINT32_C(1)
#define XR_ERROR_METADATA_IMAGE_IDS UINT32_C(2)
#define XR_ERROR_METADATA_ENUM UINT32_C(1)
#define XR_ERROR_METADATA_UNION UINT32_C(2)
#define XR_ERROR_METADATA_HEADER_BYTES 12u
XR_VALUE_FORMAT_FUNCTION uint32_t xr_error_metadata_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_depth_exceeded(int depth) {
    return depth > XR_VALUE_FORMAT_MAX_DEPTH;
}

XR_VALUE_FORMAT_FUNCTION int64_t xr_value_format_limit_count(int64_t count) {
    if (count <= 0)
        return 0;
    return count > XR_VALUE_FORMAT_MAX_ELEMENTS ? XR_VALUE_FORMAT_MAX_ELEMENTS : count;
}

XR_VALUE_FORMAT_FUNCTION int64_t xr_value_format_remaining_count(int64_t total, int64_t shown) {
    return total > shown ? total - shown : 0;
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_more_suffix(char *buf, size_t cap, int64_t total, int64_t shown) {
    int64_t remaining = xr_value_format_remaining_count(total, shown);
    if (remaining <= 0) {
        if (buf && cap > 0)
            buf[0] = '\0';
        return 0;
    }
    return snprintf(buf, cap, ", ...(%" PRId64 " more)", remaining);
}


/* Formatting borrows values through backend layout adapters. It never owns a
 * value or builds a second execution representation. */
typedef struct XrValueFormatNode {
    const void *value;
    uint32_t type;
} XrValueFormatNode;

typedef enum XrValueFormatKind {
    XR_VALUE_FORMAT_SIGNED = 1,
    XR_VALUE_FORMAT_UNSIGNED,
    XR_VALUE_FORMAT_BOOL,
    XR_VALUE_FORMAT_BYTES,
    XR_VALUE_FORMAT_ENUM,
    XR_VALUE_FORMAT_LITERAL,
    XR_VALUE_FORMAT_ARRAY,
    XR_VALUE_FORMAT_TUPLE,
    XR_VALUE_FORMAT_MAP,
    XR_VALUE_FORMAT_SET,
} XrValueFormatKind;

typedef struct XrValueFormatView {
    XrValueFormatKind kind;
    int64_t signed_value;
    uint64_t unsigned_value;
    const char *name;
    const char *member;
    size_t name_size, member_size;
    const unsigned char *bytes;
    size_t size;
    uint32_t children;
    char quote;
    unsigned char scalar_bytes[32];
} XrValueFormatView;

typedef struct XrValueFormatReader {
    const void *context;
    int (*read)(const void *, XrValueFormatNode, XrValueFormatView *);
    int (*child)(const void *, XrValueFormatNode, uint32_t, XrValueFormatNode *);
} XrValueFormatReader;

typedef struct XrValueFormatSink {
    void *context;
    int (*write)(void *, const void *, size_t);
} XrValueFormatSink;

XR_VALUE_FORMAT_FUNCTION int xr_value_format_write(XrValueFormatSink sink, const void *bytes, size_t size) {
    return sink.write && (bytes || size == 0u) && sink.write(sink.context, bytes, size);
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_text(XrValueFormatSink sink, const char *text) {
    return text && xr_value_format_write(sink, text, strlen(text));
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_file_write(void *context, const void *bytes, size_t size) {
    return context && (size == 0u || fwrite(bytes, 1u, size, (FILE *)context) == size);
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_label(XrValueFormatSink sink, const char *label, int color) {
    return (!color || xr_value_format_text(sink, "\033[1;31m")) &&
        xr_value_format_text(sink, label) &&
        (!color || xr_value_format_text(sink, "\033[0m"));
}

XR_VALUE_FORMAT_FUNCTION const char *xr_value_format_panic_message(uint32_t code) {
    return code == 420u ? "division by zero" :
                        code == 421u ? "modulo by zero" :
                        code == 422u ? "numeric conversion is out of range" :
                        code == XR_ERR_CORO_DEADLOCK ? "no select arm can become ready" :
                        code == XR_ERR_MOD_UNINITIALIZED ? "module value read before its initializer ran" :
                        code == XR_ERR_STRING_SLICE_RANGE ? XR_ERROR_CORE_STRING_SLICE_RANGE_MSG :
                        code == XR_ERR_ITERATOR_EXHAUSTED ? XR_ERROR_CORE_ITERATOR_EXHAUSTED_NEXT_MSG :
                        code == XR_ERR_MATCH_FAILURE ? "non-exhaustive match" : "uncaught panic";
}

/* Borrow the message while its panic owner is alive; preserve every byte. */
XR_VALUE_FORMAT_FUNCTION int xr_value_format_panic(XrValueFormatSink sink, uint32_t code,
                                                   XrPanicBounds bounds, int64_t index, uint64_t length,
                                                   int has_message, const uint8_t *message,
                                                    size_t message_size, int color) {
    char prefix[128];
    int size = snprintf(prefix, sizeof(prefix), " E%04u: ", code);
    if (size < 0 || (size_t)size >= sizeof(prefix) ||
        !xr_value_format_label(sink, "[Uncaught Panic]", color) ||
        !xr_value_format_write(sink, prefix, (size_t)size))
        return 0;
    if (has_message)
        return xr_value_format_write(sink, message, message_size) && xr_value_format_text(sink, "\n");
    if (code == 430u && bounds != XR_PANIC_BOUNDS_NONE) {
        size = snprintf(prefix, sizeof(prefix), "%s index out of range: %" PRId64
                         " (length %" PRIu64 ")\n", bounds == XR_PANIC_BOUNDS_RANGE ? "range" : "array", index, length);
        return size >= 0 && (size_t)size < sizeof(prefix) &&
               xr_value_format_write(sink, prefix, (size_t)size);
    }
    const char *cause = xr_value_format_panic_message(code);
    return xr_value_format_text(sink, cause) && xr_value_format_text(sink, "\n");
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_value(XrValueFormatReader reader, XrValueFormatNode node,
                                        XrValueFormatSink sink, int depth) {
    XrValueFormatView view = {0};
    char number[32];
    int length = 0;
    if (!reader.read || !reader.read(reader.context, node, &view))
        return 0;
    switch (view.kind) {
        case XR_VALUE_FORMAT_SIGNED:
            length = snprintf(number, sizeof(number), "%" PRId64, view.signed_value);
            break;
        case XR_VALUE_FORMAT_UNSIGNED:
            length = snprintf(number, sizeof(number), "%" PRIu64, view.unsigned_value);
            break;
        case XR_VALUE_FORMAT_BOOL:
            return xr_value_format_text(sink, view.unsigned_value ? "true" : "false");
        case XR_VALUE_FORMAT_BYTES: {
            int quoted = depth > 0 && view.quote != '\0';
            return (!quoted || xr_value_format_write(sink, &view.quote, 1u)) &&
                   xr_value_format_write(sink, view.bytes, view.size) &&
                   (!quoted || xr_value_format_write(sink, &view.quote, 1u));
        }
        case XR_VALUE_FORMAT_LITERAL:
            return xr_value_format_write(sink, view.name, view.name_size);
        case XR_VALUE_FORMAT_ARRAY:case XR_VALUE_FORMAT_TUPLE:case XR_VALUE_FORMAT_MAP:case XR_VALUE_FORMAT_SET: {
            if (xr_value_format_depth_exceeded(depth))
                return xr_value_format_text(sink, "...");
            bool pairs=view.kind==XR_VALUE_FORMAT_MAP;
            const char *open=view.kind==XR_VALUE_FORMAT_TUPLE?"(":view.kind==XR_VALUE_FORMAT_MAP?"{":view.kind==XR_VALUE_FORMAT_SET?"Set([":"[";
            const char *close=view.kind==XR_VALUE_FORMAT_TUPLE?")":pairs?"}":view.kind==XR_VALUE_FORMAT_SET?"])":"]";
            if (view.unsigned_value > INT64_MAX || !xr_value_format_text(sink, open))
                return 0;
            int64_t shown = xr_value_format_limit_count((int64_t)view.unsigned_value);
            if (shown && !reader.child)
                return 0;
            for (uint32_t index = 0; index < (uint32_t)shown; ++index) {
                XrValueFormatNode child = {0};
                if ((index && !xr_value_format_text(sink, ", ")) ||
                    !reader.child(reader.context, node,pairs?index*2:index, &child) ||
                    !xr_value_format_value(reader, child, sink, depth + 1))
                    return 0;
                if (pairs &&
                    (!xr_value_format_text(sink,": ") || !reader.child(reader.context,node,index*2+1,&child) ||
                     !xr_value_format_value(reader,child,sink,depth+1))) return 0;
            }
            if (view.unsigned_value > (uint64_t)shown) {
                length = xr_value_format_more_suffix(number, sizeof(number), (int64_t)view.unsigned_value, shown);
                if (length <= 0 || (size_t)length >= sizeof(number) ||
                    !xr_value_format_write(sink, number, (size_t)length))
                    return 0;
            }
            if (view.kind==XR_VALUE_FORMAT_TUPLE && view.unsigned_value==1 && !xr_value_format_text(sink,",")) return 0;
            return xr_value_format_text(sink, close);
        }
        case XR_VALUE_FORMAT_ENUM:
            if (xr_value_format_depth_exceeded(depth))
                return xr_value_format_text(sink, "...");
            if (!xr_value_format_write(sink, view.name, view.name_size) ||
                !xr_value_format_text(sink, ".") ||
                !xr_value_format_write(sink, view.member, view.member_size))
                return 0;
            if (!view.children)
                return 1;
            if (!reader.child || !xr_value_format_text(sink, "("))
                return 0;
            for (uint32_t index = 0u; index < view.children; ++index) {
                XrValueFormatNode child = {0};
                if ((index && !xr_value_format_text(sink, ", ")) ||
                    !reader.child(reader.context, node, index, &child) ||
                    !xr_value_format_value(reader, child, sink, depth + 1))
                    return 0;
            }
            return xr_value_format_text(sink, ")");
        default:
            return 0;
    }
    return length > 0 && (size_t)length < sizeof(number) &&
           xr_value_format_write(sink, number, (size_t)length);
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_try_assert(XrValueFormatReader reader, XrValueFormatNode node,
    XrValueFormatSink sink) {
    return xr_value_format_label(sink,"[Uncaught Panic]",0) &&
        xr_value_format_text(sink," E0446: try! failed: ") && xr_value_format_value(reader,node,sink,0) &&
        xr_value_format_text(sink,"\n");
}

XR_VALUE_FORMAT_FUNCTION int xr_value_format_uncaught(XrValueFormatReader reader, XrValueFormatNode node,
                                            XrValueFormatSink sink, int color) {
    return xr_value_format_label(sink, "[Uncaught Error]", color) &&
           xr_value_format_text(sink, " ") &&
           xr_value_format_value(reader, node, sink, 0) && xr_value_format_text(sink, "\n");
}

#endif /* XR_VALUE_FORMAT_CORE_H */
