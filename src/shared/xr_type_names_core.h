/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_type_names_core.h - Spellings of the built-in types
 */

#ifndef XR_TYPE_NAMES_CORE_H
#define XR_TYPE_NAMES_CORE_H

#define TYPE_NAME_I8 "i8"
#define TYPE_NAME_U8 "u8"
#define TYPE_NAME_I16 "i16"
#define TYPE_NAME_U16 "u16"
#define TYPE_NAME_I32 "i32"
#define TYPE_NAME_U32 "u32"
#define TYPE_NAME_I64 "i64"
#define TYPE_NAME_U64 "u64"
#define TYPE_NAME_F32 "f32"
#define TYPE_NAME_F64 "f64"
#define TYPE_NAME_STRING "string"
#define TYPE_NAME_BOOL "bool"
#define TYPE_NAME_RUNE "rune"
#define TYPE_NAME_NULL "null"
#define TYPE_NAME_UNIT "()"
#define TYPE_NAME_ARRAY "Array"
#define TYPE_NAME_MAP "Map"
#define TYPE_NAME_SET "Set"
#define TYPE_NAME_FUNCTION "function"
#define TYPE_NAME_ITERATOR "iterator"
#define TYPE_NAME_TASK "Task"
#define TYPE_NAME_ATOMIC "Atomic"
#define TYPE_NAME_THREAD "Thread"

/* The name of the constructor member. */
#define XR_INIT_MEMBER_NAME "init"

#endif /* XR_TYPE_NAMES_CORE_H */
