/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xsemver.h - Validation of version text
 *
 * KEY CONCEPT:
 *   A version is MAJOR.MINOR.PATCH[-PRERELEASE][+BUILD]. A leading v and a
 *   missing MINOR or PATCH are allowed.
 */

#ifndef XSEMVER_H
#define XSEMVER_H

#include <stdbool.h>
#include "../base/xio_policy.h"

XR_FUNC XrOsIoStatus xr_semver_is_valid_owned(const XrOsIoPolicy *policy, const char *text, bool *output);

#endif  // XSEMVER_H
