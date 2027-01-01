/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_names.h - The names of a project and every place where they stand
 *
 * KEY CONCEPT:
 *   Each program of the corpus has its own declarations. A name is one thing
 *   that the texts declare, whichever program reads them. The method of an
 *   interface and the methods that carry it out are one name as well: whoever
 *   changes one has to change all.
 */
#ifndef XLSP_SOURCE_NAMES_H
#define XLSP_SOURCE_NAMES_H
#include "xlsp_source_bindings.h"

/* A declaration in the facts of one program. */
typedef struct XlspSourceNamed {
    size_t program;
    uint32_t declaration; // None when zero
} XlspSourceNamed;
typedef struct XlspSourceNames XlspSourceNames;

/* The bindings must outlive the names. */
XR_FUNC XrXirStatus xlsp_source_names_build(XrCompileResources *, const XlspSourceBindings *, XrCompileRequestControl *,
    XlspSourceNames **);
XR_FUNC void xlsp_source_names_free(XlspSourceNames *);
/* Names are numbers below the count; not every number is a name. */
XR_FUNC size_t xlsp_source_names_count(const XlspSourceNames *);
/* The name of a declaration, and SIZE_MAX for none. */
XR_FUNC size_t xlsp_source_names_of(const XlspSourceNames *, XlspSourceNamed);
/* A method of a type outside of the documents that the name carries out. Who
 * changes the name leaves that type without its method. */
XR_FUNC XlspSourceNamed xlsp_source_names_outside(const XlspSourceNames *, size_t name);

/* The document with the declaration; SIZE_MAX outside of the project. */
XR_FUNC size_t xlsp_source_names_document(const XlspSourceNames *, XlspSourceNamed);

/* `{code}` in a pattern names a field and declares a variable, and `{ twice }`
 * in an import an export and the name for it here: the local one of the two, by
 * its syntax, or zero for a word that stands for one thing. */
XR_FUNC uint32_t xlsp_source_shared_word(const XrXirSourceSyntaxView *, XrXirSourceRange, bool *pattern);
/* What is declared or named at the place in the document. A word that stands
 * for two things gives the one from elsewhere, if that is known.
 * UNRESOLVED without a name that has a meaning. */
XR_FUNC XrXirStatus xlsp_source_names_at(const XlspSourceNames *, size_t document, XrLspPosition, XlspSourceNamed *);
/* The declaration behind an import; the same one for everything else. */
XR_FUNC XlspSourceNamed xlsp_source_names_target(const XlspSourceNames *, XlspSourceNamed);

typedef struct XlspSourcePlace {
    XlspSourceNamed means;
    XrXirSourceRange range; // In a module of that program
    XrXirSourceAccess access;
    bool declares;
} XlspSourcePlace;
typedef XrXirStatus (*XlspSourcePlaceFn)(void *owner, const XlspSourcePlace *);
/* Every place, program by program, so that a file which several programs have
 * comes several times. An import is a name of its own; BEHIND_IMPORTS also
 * gives the places that reach the name through one, and what they run. */
XR_FUNC XrXirStatus xlsp_source_names_places(const XlspSourceNames *, size_t name, bool behind_imports, XlspSourcePlaceFn,
    void *owner);
typedef XrXirStatus (*XlspSourceReferenceFn)(void *owner, const XlspSourcePlace *, size_t name);
/* The references to all names, as the former gives them behind imports. A place
 * of two names comes twice. */
XR_FUNC XrXirStatus xlsp_source_names_references(const XlspSourceNames *, XlspSourceReferenceFn, void *owner);
#endif // XLSP_SOURCE_NAMES_H
