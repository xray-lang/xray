/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Verify the closed materialized ordered record Map receiving body. */

/* The materialized Map worker publishes into its own empty binding. Its SET
 * receives the named row and one key from the input's ordered key snapshot. */
static XrXirStatus json_object_map_reader_return(const XrXirTypes *types, const XrXirFunction *body,
    uint32_t result, XrXirType target, XrXirType map, XrXirType schema, XrCompileRequestControl *control) {
    const XrXirInstruction *read = json_object_reader_present(body, result, body->result);
    if (target != map && read) {
        uint32_t inner = (uint32_t)(read - body->instructions);
        if (body->parameters[0] == XR_XIR_JSON_VALUE)
            read = json_object_reader_present(body, inner, target);
        else if (read->op == XR_XIR_NULLABLE_SOME && read->type == target)
            read = json_class_reader_value(body, read->args[0], inner);
        else return XR_XIR_BAD_TYPE;
    }
    if (!read || read->op != XR_XIR_PLACE_READ || read->type != map) return XR_XIR_BAD_TYPE;
    uint32_t read_point = (uint32_t)(read - body->instructions);
    uint32_t binding = read->args[0];
    const XrXirInstruction *cell = json_class_reader_value(body, binding, read_point);
    if (!cell || !xr_xir_op_makes_cell(cell->op) || xr_xir_cell_element(types, cell->type) != map)
        return XR_XIR_BAD_TYPE;
    const XrXirInstruction *seed = json_class_reader_value(body, cell->args[0], binding - body->parameter_count);
    if (!seed || seed->op != XR_XIR_MAP_NEW || seed->type != map || seed->args[1]) return XR_XIR_BAD_TYPE;

    uint32_t sets = 0, progress = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *set = &body->instructions[i];
        if (set->op != XR_XIR_MAP_SET) continue;
        if (++sets != 1 || i >= read_point || set->args[1] != 3 || !body->operands ||
            set->args[0] > body->operand_count || body->operand_count - set->args[0] < 3) return XR_XIR_BAD_TYPE;
        const uint32_t *inputs = body->operands + set->args[0];
        const XrXirInstruction *place = json_class_reader_value(body, inputs[0], i);
        const XrXirInstruction *key = json_class_reader_value(body, inputs[1], i);
        const XrXirInstruction *row = json_class_reader_value(body, inputs[2], i);
        if (!place || place->op != XR_XIR_CELL_PLACE || place->type != map || place->args[0] != binding ||
            !key || key->op != XR_XIR_ARRAY_GET || key->type != XR_XIR_STRING ||
            !row || row->op != XR_XIR_STRUCT_NEW || row->type != schema) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *keys = json_class_reader_value(body, key->args[0], inputs[1] - body->parameter_count);
        if (!keys || keys->op != XR_XIR_HASH_KEYS || xir_json_array_element(types, keys->type) != XR_XIR_STRING)
            return XR_XIR_BAD_TYPE;
        if (body->parameters[0] == XR_XIR_JSON_VALUE) {
            const XrXirInstruction *object = json_class_reader_value(body, keys->args[0], key->args[0] - body->parameter_count);
            if (!object || object->op != XR_XIR_ENUM_GET || object->args[0] ||
                object->immediate != XR_XIR_JSON_OBJECT_ARM || !xr_xir_json_object_type(types, object->type))
                return XR_XIR_BAD_TYPE;
        } else if (keys->args[0]) return XR_XIR_BAD_TYPE;
    }
    return sets == 1 ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
