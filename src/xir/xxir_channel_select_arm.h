/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_channel_select_arm.h - The operand of each arm of a channel selection
 */
#ifndef XXIR_CHANNEL_SELECT_ARM_H
#define XXIR_CHANNEL_SELECT_ARM_H
#include "../types/xty_pool.h"

/* A bare Receiver<T> receives, (Sender<T>, T) sends, and either end alone in a
 * tuple waits until its channel closed. The shape survives serialization
 * without source ASTs. */
typedef enum XirChannelSelectOperandKind {
    XIR_SELECT_OPERAND_RECEIVE,
    XIR_SELECT_OPERAND_SEND,
    XIR_SELECT_OPERAND_CLOSED
} XirChannelSelectOperandKind;

static inline XrXirType xir_channel_select_operand_type(const XrXirTypes *types,
    XrXirType type, XirChannelSelectOperandKind *kind) {
    if (xr_xir_type_is_receiver(types, type)) {
        *kind = XIR_SELECT_OPERAND_RECEIVE;
        return type;
    }
    const XrXirTypeNode *tuple = xr_xir_type_node(types, type);
    if (!tuple || tuple->kind != XR_XIR_TYPE_TUPLE || !tuple->parameters ||
        (tuple->parameter_count != 1 && tuple->parameter_count != 2)) return XR_XIR_UNIT;
    const XrXirCallableParameter *fields = tuple->parameters;
    if (fields[0].mode != XR_PARAM_READ || fields[0].escaping) return XR_XIR_UNIT;
    XrXirType endpoint = fields[0].type;
    if (tuple->parameter_count == 1 && xr_xir_type_is_channel(types, endpoint)) {
        *kind = XIR_SELECT_OPERAND_CLOSED;
        return endpoint;
    }
    if (tuple->parameter_count == 2 && xr_xir_type_is_sender(types, endpoint) &&
        fields[1].mode == XR_PARAM_READ && !fields[1].escaping &&
        fields[1].type == xr_xir_channel_element(types, endpoint)) {
        *kind = XIR_SELECT_OPERAND_SEND;
        return endpoint;
    }
    return XR_XIR_UNIT;
}
#endif // XXIR_CHANNEL_SELECT_ARM_H
