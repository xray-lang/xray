/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_comparison.h - The comparisons that a type declares or derives
 *
 * KEY CONCEPT:
 *   A definition of the tree carries these values in small fields. The rules
 *   that a declaration can break are read from them in one place.
 */
#ifndef XHIR_COMPARISON_H
#define XHIR_COMPARISON_H
#include "xhir_tree.h"

/* Which comparisons a type declares, independently of member order. */
enum {
    XR_HIR_HAS_EQUAL = 1u << 0,
    XR_HIR_HAS_LESS = 1u << 1,
    XR_HIR_DERIVES_EQUAL = 1u << 2,
    XR_HIR_DERIVES_LESS = 1u << 3,
    XR_HIR_DERIVES_HASH = 1u << 4
};

typedef enum XrHirOperatorIssue {
    XR_HIR_OPERATOR_OK,
    XR_HIR_OPERATOR_DUPLICATE,
    XR_HIR_OPERATOR_NEEDS_EQUAL,
    XR_HIR_OPERATOR_WRONG_OPERANDS,
    XR_HIR_OPERATOR_WRONG_RESULT
} XrHirOperatorIssue;

/* Successive requirements are stronger. A field can have an order even
 * when its type supplies no source operator <. */
typedef enum XrHirComparisonNeed {
    XR_HIR_COMPARE_NONE, XR_HIR_COMPARE_EQUAL, XR_HIR_COMPARE_ORDER, XR_HIR_COMPARE_LESS
} XrHirComparisonNeed;

static inline uint8_t xr_hir_comparison_need(const XrHirDefinition *parameter, bool order) {
    return order && parameter->order_need > parameter->equal_need ? parameter->order_need : parameter->equal_need;
}

static inline const char *xr_hir_comparison_owner_refusal(const XrHirDefinition *owner, bool has_base) {
    uint8_t comparisons = owner->comparisons;
    if (comparisons && owner->flags & XR_HIR_DEF_OPEN)
        return "E0212: to define operators, remove 'open'. To allow subclasses, remove the operators";
    if (has_base && (comparisons & (XR_HIR_DERIVES_EQUAL | XR_HIR_DERIVES_LESS)))
        return "E0212: a class with a base class must write its comparisons instead of deriving them";
    if ((comparisons & XR_HIR_DERIVES_LESS) && !(comparisons & XR_HIR_DERIVES_EQUAL))
        return "E0212: use '@derive(Eq, Ord)' to generate both comparisons or write 'operator <' and 'operator =='";
    if ((comparisons & XR_HIR_DERIVES_EQUAL) && (comparisons & XR_HIR_HAS_EQUAL))
        return "E0212: this type already derives 'operator =='. Remove Eq or the written comparison";
    if ((comparisons & XR_HIR_DERIVES_LESS) && (comparisons & XR_HIR_HAS_LESS))
        return "E0212: this type already derives 'operator <'. Remove Ord or the written comparison";
    return NULL;
}

static inline const char *xr_hir_comparison_parent_refusal(const XrHirDefinition *parent) {
    if (parent->comparisons & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL))
        return "E0350: the parent class defines 'operator ==' and cannot have subclasses";
    if (parent->comparisons & (XR_HIR_HAS_LESS | XR_HIR_DERIVES_LESS))
        return "E0350: the parent class defines 'operator <' and cannot have subclasses";
    return NULL;
}

static inline const char *xr_hir_operator_refusal(const XrHirDefinition *method) {
    switch (method->operator_issue) {
    case XR_HIR_OPERATOR_DUPLICATE:
        return "E0212: this type already declares this comparison";
    case XR_HIR_OPERATOR_NEEDS_EQUAL:
        return "E0212: 'operator <' requires 'operator =='. Declare it or add '@derive(Eq)'";
    case XR_HIR_OPERATOR_WRONG_OPERANDS:
        return "E0212: both operands must have the exact type that declares the comparison";
    case XR_HIR_OPERATOR_WRONG_RESULT:
        return "E0212: a comparison must return bool";
    default: return NULL;
    }
}

#endif  // XHIR_COMPARISON_H
