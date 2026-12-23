/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_checked.h - Digests of the checked code of a program
 */
#ifndef HIRDUMP_CHECKED_H
#define HIRDUMP_CHECKED_H
#include "xir/xxir_checked.h"

/* Prints one line for the program: the digest and the size of its packet, then
 * its path. With `functions` a line for each function follows in module order,
 * with its name. */
XrXirStatus dump_checked(const XrXirArtifact *checked, const char *path, bool functions);
#endif // HIRDUMP_CHECKED_H
