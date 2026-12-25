/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_prelude_identity.h - Coordinates shared by independent prelude readers
 *
 * KEY CONCEPT:
 *   A coordinate selects declarations; their complete contracts establish facts.
 */
#ifndef XXIR_PRELUDE_IDENTITY_H
#define XXIR_PRELUDE_IDENTITY_H
#include <stdbool.h>
#include <string.h>

#define XIR_PRELUDE_LOGICAL "prelude/builtin_symbols.def"
#define XIR_PRELUDE_CANONICAL "stdlib-module-v1:module=7:prelude:path=27:prelude/builtin_symbols.def"

/* The file with the types of regular expressions. */
#define XIR_REGEX_LOGICAL "prelude/regex.xr"

/* Whether every program knows the name for a type of that file. */
static inline bool xir_regex_declares(const char *space, const char *name) {
    return space ? !strcmp(space, "Regex") && !strcmp(name, "Match") : !strcmp(name, "Regex") || !strcmp(name, "RegexError");
}
#endif // XXIR_PRELUDE_IDENTITY_H
