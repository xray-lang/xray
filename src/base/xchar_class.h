/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xchar_class.h - Classes of the bytes that words and numbers are made of
 *
 * Every byte of 0x80 and above continues a name: it belongs to a character
 * beyond ASCII, and the lexer decides which of those a name may hold.
 */
#ifndef XCHAR_CLASS_H
#define XCHAR_CLASS_H

#include "xdefs.h"

#define XR_CHAR_DIGIT 0x01 /* 0-9 */
#define XR_CHAR_ALPHA 0x02 /* a-z, A-Z */
#define XR_CHAR_HEX 0x04   /* 0-9, a-f, A-F */
#define XR_CHAR_IDENT 0x08 /* a-z, A-Z, 0-9, _ and bytes beyond ASCII */

XR_DATA const uint8_t xr_char_class[256];

#define XR_IS_DIGIT(c) (xr_char_class[(unsigned char) (c)] & XR_CHAR_DIGIT)
#define XR_IS_ALPHA(c) (xr_char_class[(unsigned char) (c)] & XR_CHAR_ALPHA)
#define XR_IS_HEX(c) (xr_char_class[(unsigned char) (c)] & XR_CHAR_HEX)
#define XR_IS_IDENT(c) (xr_char_class[(unsigned char) (c)] & XR_CHAR_IDENT)

#endif  // XCHAR_CLASS_H
