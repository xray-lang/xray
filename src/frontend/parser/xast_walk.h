/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_walk.h - Generic AST traversal
 *
 * KEY CONCEPT:
 *   One description of which children a node has, for every consumer that
 *   walks nodes without knowing their payload layout.
 *
 *   It is FAIL-CLOSED: an AST node type that has not been taught to this file
 *   reports failure rather than reporting "no children". A caller that treats
 *   failure as an error therefore cannot be silently under-informed by a newly
 *   added node type.
 */

#ifndef XAST_WALK_H
#define XAST_WALK_H

#include <stdbool.h>
#include <stddef.h>

#include "xast_nodes.h"
#include "../../base/xdefs.h"

// Visitor invoked once per child slot, in source order. `child` may be NULL:
// absent optional children (an `if` without `else`, a `return` with no value)
// are reported as NULL slots so that structure comparison can tell "absent"
// apart from "different". Return false to stop the walk early.
typedef bool (*XrAstChildFn)(AstNode *child, void *user_data);

// Visit every direct AST child of `node`. Returns false if `node`'s type is not
// covered by this file (fail-closed) or if the visitor stopped the walk.
XR_FUNC bool xr_ast_for_each_child(const AstNode *node, XrAstChildFn fn, void *user_data);

#endif  // XAST_WALK_H
