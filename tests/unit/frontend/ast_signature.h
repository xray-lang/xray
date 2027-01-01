/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * ast_signature.h - What one AST node says besides its children
 *
 * KEY CONCEPT:
 *   Two nodes are structurally identical when their signatures match and their
 *   children match pairwise. Source positions and comments do not count:
 *   formatting changes the first, and the tree has none of the second.
 */
#ifndef AST_SIGNATURE_H
#define AST_SIGNATURE_H
#include "frontend/parser/xast_nodes.h"

/* False if the node type is unknown or BUF is too small. On success BUF is
 * NUL-terminated. */
bool ast_node_signature(const AstNode *node, char *buf, size_t buf_size);
#endif // AST_SIGNATURE_H
