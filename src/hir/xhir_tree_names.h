/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_names.h - Names that a program tree cannot resolve
 *
 * KEY CONCEPT:
 *   Each of them has a row with its place. Others say what stands for it: the
 *   one name that a misspelled name means, and all that an unfinished name can
 *   become.
 */
#ifndef XHIR_TREE_NAMES_H
#define XHIR_TREE_NAMES_H

#include <stdbool.h>
#include <stdint.h>

/* One-based ordinals into the tables of one tree. Zero means absent. */
typedef uint32_t XrHirId;       /* node */
typedef uint32_t XrHirDefId;    /* definition */
typedef uint32_t XrHirSyntaxId; /* written type */
typedef uint32_t XrHirTextId;   /* interned bytes */
typedef uint32_t XrHirTypeId;   /* one more than a type of the pool; zero is not known */

typedef struct XrHirUnresolved {
    XrHirId node;         /* poisoned node, or zero for a written type */
    XrHirSyntaxId syntax;
    uint32_t reason;      /* XrHirPoison */
    uint32_t module;
    XrHirTextId name;
    uint32_t line, column;
} XrHirUnresolved;

/* The one known name that an unknown name is spelled almost like. */
typedef struct XrHirSpelling {
    XrHirTextId name, meant;
    uint32_t module, line, column; /* of `name` */
} XrHirSpelling;

/* ---- What can stand for a name ----
 * Somebody who writes the text has not finished this name. The rows are what it
 * can become at its place, one for each name, and the nearest meaning of it. */
typedef enum XrHirOfferPlace {
    XR_HIR_OFFER_LOCAL,
    XR_HIR_OFFER_MODULE,
    XR_HIR_OFFER_LANGUAGE,
    XR_HIR_OFFER_MEMBER, /* of a value, type, module or namespace, or a field to fill */
} XrHirOfferPlace;

typedef struct XrHirOffer {
    XrHirTextId name;      /* the definition can have another one */
    XrHirDefId definition; /* of an aspect, the enum that has it; zero for a built-in member */
    uint32_t native_type, native; /* the built-in member, by its declared ids; zero without a declaration */
    uint8_t place;         /* XrHirOfferPlace */
    bool aspect;           /* what every value of an enum has */
} XrHirOffer;

#endif // XHIR_TREE_NAMES_H
