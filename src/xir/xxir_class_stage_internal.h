/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_stage_internal.h - Constructor-owned field result contracts
 *
 * KEY CONCEPT:
 *   A field tuple must match its real constructor and complete owning class.
 */
#ifndef XXIR_CLASS_STAGE_INTERNAL_H
#define XXIR_CLASS_STAGE_INTERNAL_H
#include "xxir_class_method_internal.h"
XR_FUNC XrXirStatus xir_compile_class_stage_signature(const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t helper,XrCompileRequestControl *control);
/* These checks borrow one complete Module. They grant no host entry or
 * standalone Program permission and do not replace ordinary body verification. */
XR_FUNC XrXirStatus xir_compile_class_stage_verify(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,XrCompileRequestControl *control);
/* The ordinary body check records the instructions transferring hidden
 * fields. A standalone check of the call has no body obligations to mark. */
typedef struct XirClassStageCheck {
    XrCompileRequestControl *control;
    uint8_t *transfers;
} XirClassStageCheck;
XR_FUNC XrXirStatus xir_compile_class_stage_call(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XirClassStageCheck check);
enum { XIR_FIELD_NAME_REQUIRED = 1 };
XR_FUNC XrXirStatus xir_compile_class_field_transfers(const XrXirCompileContext *context,
    const XrXirModule *module,const XirClassMethodIndex *index,uint32_t function,
    uint8_t *transfers,XrCompileRequestControl *control);
#endif // XXIR_CLASS_STAGE_INTERNAL_H
