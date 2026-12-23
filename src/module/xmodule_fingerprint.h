/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmodule_fingerprint.h - One domain-separated source identity algorithm
 */
#ifndef XMODULE_FINGERPRINT_H
#define XMODULE_FINGERPRINT_H
#include "../base/xdefs.h"
#include "../base/xstable_id.h"

/* Source identity is domain- and length-framed; a plain content hash is not
 * interchangeable. This pure query maps NULL to the empty-source identity. */
XR_FUNC void xr_module_source_fingerprint(const char *source, XrFingerprint *output);
/* The digest of a text the compiler wrote and of the names it stands on, given
 * one by one: start from the text, then add each name to what came before. */
XR_FUNC void xr_module_written_fingerprint(const XrFingerprint *before, const char *name, XrFingerprint *output);
#endif /* XMODULE_FINGERPRINT_H */
