/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_checked_codec.inc.c - One bounded canonical Checked field traversal
 *
 * KEY CONCEPT:
 *   Only callers with a completed same-operation proof encode owned data.
 *   This private traversal publishes bytes after complete encoding and hashing.
 */
#ifndef XXIR_CHECKED_CODEC_INC_C
#define XXIR_CHECKED_CODEC_INC_C
#include "xxir_checked.h"
#include "xxir_compile_memory.h"
#include "xxir_nominal.h"
#include "xxir_interface.h"
#include "xxir_implementation.h"
#include "xxir_internal.h"
#include "xxir_lower_control.h"
#include "xxir_receive_control.h"
#include "../base/xsha256.h"

typedef struct CheckedCursor {
    const uint8_t *input;
    uint8_t *output;
    size_t position, capacity;
    XrXirCompileLimits structural;
    XrXirCompileContext remaining;
    XrXirStatus status;
    bool reading;
    XrCompileRequestControl *control;
    size_t next_poll;
    XrXirTarget target;
} CheckedCursor;

static bool checked_room(CheckedCursor *c, size_t size) {
    if (c->status != XR_XIR_OK) return false;
    if (c->control && (c->position>=c->next_poll || size>c->next_poll-c->position)) {
        c->status=xir_compile_resource_status(xr_compile_request_control_poll(c->control));
        if (c->status!=XR_XIR_OK) return false;
        c->next_poll=c->position>SIZE_MAX-4096?SIZE_MAX:c->position+4096;
    }
    if (size > c->capacity - c->position) {
        c->status = c->reading ? XR_XIR_BAD_STRUCTURE : XR_XIR_BUDGET;
        return false;
    }
    return true;
}
static uint64_t checked_integer(CheckedCursor *c, uint64_t value, unsigned width) {
    if (!checked_room(c, width)) return c->reading?0:value;
    if (!c->reading && !c->output) {
        if (!(c->status == XR_XIR_OK)) return 0;
        c->position += width;
        return value;
    }
    if (!(c->status == XR_XIR_OK)) return 0;
    if (c->reading) value = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (c->reading) value |= (uint64_t) c->input[c->position + i] << (8 * i);
        else if (c->output) c->output[c->position + i] = (uint8_t) (value >> (8 * i));
    }
    c->position += width;
    return value;
}
static uint32_t checked_u32(CheckedCursor *c, uint32_t value) {
    return (uint32_t) checked_integer(c, value, 4);
}
static uint32_t checked_count(CheckedCursor *c, uint32_t value, uint32_t *remaining,
    size_t wire_minimum) {
    if (c->status == XR_XIR_OK && c->reading && c->position > c->capacity) {
        c->status = XR_XIR_BAD_STRUCTURE; return 0;
    }
    uint32_t count = checked_u32(c, value);
    /* A finite count cannot describe records absent from the packet. Prove
     * their physical lower bound before considering structural resource caps. */
    if (c->status == XR_XIR_OK && c->reading &&
        (!wire_minimum || count > (c->capacity - c->position) / wire_minimum))
        c->status = XR_XIR_BAD_STRUCTURE;
    if (c->status == XR_XIR_OK && count > *remaining) c->status = XR_XIR_BUDGET;
    if (c->status != XR_XIR_OK) return c->reading?0:value;
    *remaining -= count;
    return count;
}
static void *checked_array_storage(CheckedCursor *c, const void *source, uint32_t count,
    size_t size, size_t wire_minimum, bool zero) {
    XrXirStatus allocation_status = XR_XIR_OK;
    /* A writer only borrows its input, including after cancellation. */
    if (!c->reading) return (void *) source;
    if (c->status != XR_XIR_OK || !count) return NULL;
    if (count > (c->capacity - c->position) / wire_minimum) {
        c->status = XR_XIR_BAD_STRUCTURE; return NULL;
    }
    if (count > SIZE_MAX / size) {
        c->status = XR_XIR_BUDGET; return NULL;
    }
    void *memory = zero ? xir_type_copy_zero(&c->remaining,count,size,&allocation_status,c->control) :
        xir_compile_alloc(&c->remaining, (size_t)count * size, &allocation_status);
    if (!memory) { c->status = allocation_status; return NULL; }
    return memory;
}
static void *checked_array(CheckedCursor *c, const void *source, uint32_t count,
    size_t size, size_t wire_minimum) {
    return checked_array_storage(c, source, count, size, wire_minimum, true);
}
static const char *checked_blob(CheckedCursor *c, const char *bytes, uint32_t *length) {
    *length = checked_u32(c, *length);
    if (!checked_room(c, *length)) return c->reading?NULL:bytes;
    if (!c->reading && !c->output) {
        if (!(c->status == XR_XIR_OK)) return NULL;
        c->position += *length;
        return bytes;
    }
    if (!(c->status == XR_XIR_OK)) return NULL;
    if (c->reading) {
        char *copy = checked_array(c, NULL, *length, 1, 1);
        if (*length && !copy) return NULL;
        if (*length) c->status=xir_receive_copy(c->control,copy,c->input+c->position,*length);
        if (c->status!=XR_XIR_OK) {xr_compile_resources_free(copy);return NULL;}
        bytes = copy;
    } else if (c->output && *length) {
        if (*length<=4096) memcpy(c->output+c->position,bytes,*length);
        else c->status=xir_compile_resource_status(xir_lower_copy_span(c->control,
            c->output+c->position,bytes,*length));
        if (c->status!=XR_XIR_OK) return bytes;
    }
    c->position += *length;
    return bytes;
}
static void checked_function(CheckedCursor *c, XrXirFunction *f) {
    f->name = checked_blob(c, f->name, &f->name_length);
    f->parameter_count = checked_count(c, f->parameter_count, &c->structural.parameters, 4);
    XrXirType *parameters = checked_array(c, f->parameters, f->parameter_count, sizeof(*parameters), 4);
    f->parameters = parameters;
    for (uint32_t i = 0; i < f->parameter_count && c->status == XR_XIR_OK; ++i) {
        uint32_t type = checked_u32(c, (uint32_t) parameters[i]);
        if (c->reading) parameters[i] = (XrXirType) type;
    }
    f->consume_parameter_count=checked_u32(c,f->consume_parameter_count);
    if(f->consume_parameter_count>f->parameter_count)c->status=XR_XIR_BAD_STRUCTURE;
    uint32_t *consumes=checked_array(c,f->consume_parameters,f->consume_parameter_count,sizeof(*consumes),4);
    f->consume_parameters=consumes;
    for(uint32_t p=0;p<f->consume_parameter_count && c->status==XR_XIR_OK;++p) {
        uint32_t ordinal=checked_u32(c,consumes[p]);
        if(c->reading)consumes[p]=ordinal;
        if(ordinal>=f->parameter_count || (p&&consumes[p-1]>=ordinal))c->status=XR_XIR_BAD_STRUCTURE;
    }
    f->escaping_parameter_count=checked_u32(c,f->escaping_parameter_count);
    if(f->escaping_parameter_count>f->parameter_count)c->status=XR_XIR_BAD_STRUCTURE;
    uint32_t *escapings=checked_array(c,f->escaping_parameters,f->escaping_parameter_count,sizeof(*escapings),4);
    f->escaping_parameters=escapings;
    for(uint32_t p=0;p<f->escaping_parameter_count && c->status==XR_XIR_OK;++p) {
        uint32_t ordinal=checked_u32(c,escapings[p]);
        if(c->reading)escapings[p]=ordinal;
        if(ordinal>=f->parameter_count || (p&&escapings[p-1]>=ordinal))c->status=XR_XIR_BAD_STRUCTURE;
    }
    f->result = (XrXirType) checked_u32(c, (uint32_t) f->result);
    f->error_type = (XrXirType) checked_u32(c, (uint32_t) f->error_type);
    f->block_count = checked_count(c, f->block_count, &c->structural.blocks, 12);
    XrXirBlock *blocks = checked_array(c, f->blocks, f->block_count, sizeof(*blocks), 12);
    f->blocks = blocks;
    for (uint32_t i = 0; i < f->block_count && c->status == XR_XIR_OK; ++i) {
        XrXirBlock b = blocks[i];
        b.first = checked_u32(c, b.first); b.count = checked_u32(c, b.count);
        b.frontier = checked_u32(c, b.frontier);
        if (c->reading) blocks[i] = b;
    }
    f->instruction_count = checked_count(c, f->instruction_count, &c->structural.instructions, 40);
    /* Instruction slots own no pointers and failed slabs are freed without reading them. */
    XrXirInstruction *instructions = checked_array_storage(c, f->instructions,
        f->instruction_count, sizeof(*instructions), 40, false);
    f->instructions = instructions;
    if (f->instruction_count && c->status == XR_XIR_OK) {
        XrXirInstruction in;
        if (c->reading) {
            if (!(c->status == XR_XIR_OK)) return;
            in = (XrXirInstruction){0};
        } else in = instructions[0];
        /* Every wire field replaces the reused, initialized decode scratch. */
        for (uint32_t i = 0; i < f->instruction_count && c->status == XR_XIR_OK; ++i) {
            if (!c->reading && i) in = instructions[i];
            in.op = (XrXirOp) checked_u32(c, (uint32_t) in.op);
            in.type = (XrXirType) checked_u32(c, (uint32_t) in.type);
            for (unsigned j = 0; j < 2; ++j) in.args[j] = checked_u32(c, in.args[j]);
            for (unsigned j = 0; j < 2; ++j) in.targets[j] = checked_u32(c, in.targets[j]);
            uint64_t bits = checked_integer(c, (uint64_t) in.immediate, 8);
            in.immediate = bits <= INT64_MAX ? (int64_t) bits : -1 - (int64_t) (UINT64_MAX - bits);
            for (unsigned j = 0; j < 2; ++j) in.type_arguments[j] = checked_u32(c, in.type_arguments[j]);
            if (c->reading) {
                /* Contract 130 briefly interchanged these two ordinals. Their
                 * result types are disjoint. Full operand and type verification
                 * still applies to the decoded instruction. */
                if (in.op == XR_XIR_BOOL_TRY_PARSE && in.type == XR_XIR_BOOL)
                    in.op = XR_XIR_DATA_UNION_IS;
                else if (in.op == XR_XIR_DATA_UNION_IS && (uint32_t)in.type >= XR_XIR_CONSTRUCTED_TYPE_BASE)
                    in.op = XR_XIR_BOOL_TRY_PARSE;
                instructions[i] = in;
            }
        }
    }
    f->operand_count = checked_u32(c, f->operand_count);
    uint32_t *operands = checked_array(c, f->operands, f->operand_count, sizeof(*operands), 4);
    f->operands = operands;
    for (uint32_t i = 0; i < f->operand_count && c->status == XR_XIR_OK; ++i) {
        uint32_t value = checked_u32(c, operands[i]);
        if (c->reading) operands[i] = value;
    }
}
static void checked_application(CheckedCursor *c, XrXirInterfaceApplication *app) {
    app->declaration = checked_u32(c, app->declaration);
    uint32_t count = checked_u32(c, app->argument_count);
    XrXirType *arguments = checked_array(c, app->arguments, count, sizeof(*arguments), 4);
    app->arguments = arguments; app->argument_count = arguments ? count : 0;
    for (uint32_t a = 0; a < app->argument_count && c->status == XR_XIR_OK; ++a) {
        XrXirType type = (XrXirType)checked_u32(c, (uint32_t)arguments[a]);
        if (c->reading) arguments[a] = type;
    }
}
static void checked_implementations(CheckedCursor *c, XrXirDeclarations *d) {
    uint32_t count = checked_u32(c, d->implementations ? d->implementations->count : 0);
    if (!count || c->status != XR_XIR_OK) return;
    XrXirImplementationTable *table = checked_array(c, d->implementations, 1, sizeof(*table), 16);
    if (c->reading) d->implementations = table;
    if (!table) return;
    XrXirImplementation *records = checked_array(c, table->records, count, sizeof(*records), 16);
    if (c->reading) { table->records = records; table->count = records ? count : 0; }
    for (uint32_t i = 0; records && i < count && c->status == XR_XIR_OK; ++i) {
        XrXirImplementation record = records[i];
        record.nominal_declaration = checked_u32(c, record.nominal_declaration);
        checked_application(c, &record.interface);
        uint32_t bindings_count = checked_u32(c, record.binding_count);
        XrXirImplementationBinding *bindings = checked_array(c, record.bindings,
            bindings_count, sizeof(*bindings), 16);
        record.bindings = bindings; record.binding_count = bindings ? bindings_count : 0;
        for (uint32_t b = 0; b < record.binding_count && c->status == XR_XIR_OK; ++b) {
            XrXirImplementationBinding binding = bindings[b];
            checked_application(c, &binding.requirement);
            binding.member = checked_u32(c, binding.member);
            binding.function = checked_u32(c, binding.function);
            if (c->reading) bindings[b] = binding;
        }
        if (c->reading) records[i] = record;
    }
}
static void checked_declarations(CheckedCursor *c, XrXirDeclarations *d, uint32_t functions) {
    d->module_count = checked_u32(c, d->module_count);
    d->slot_count = checked_u32(c, d->slot_count);
    d->literal_count = checked_u32(c, d->literal_count);
    d->root_module = checked_u32(c, d->root_module);
    d->entry_function = checked_u32(c, d->entry_function);
    XrXirSourceModule *modules = checked_array(c, d->modules, d->module_count, sizeof(*modules), 20);
    d->modules = modules;
    for (uint32_t i = 0; i < d->module_count && c->status == XR_XIR_OK; ++i) {
        XrXirSourceModule m = modules[i];
        m.name = checked_blob(c, m.name, &m.name_length);
        m.dependency_count = checked_u32(c, m.dependency_count);
        uint32_t *dependencies = checked_array(c, m.dependencies, m.dependency_count, sizeof(*dependencies), 4);
        m.dependencies = dependencies;
        for (uint32_t j = 0; j < m.dependency_count && c->status == XR_XIR_OK; ++j) {
            uint32_t id = checked_u32(c, dependencies[j]);
            if (c->reading) dependencies[j] = id;
        }
        m.initializer = checked_u32(c, m.initializer);
        m.lexical_scope = checked_u32(c, m.lexical_scope);
        m.storage = checked_u32(c,m.storage);
        if (c->reading) modules[i] = m;
    }
    XrXirFunctionIdentity *identities = checked_array(c, d->functions, functions, sizeof(*identities), 52);
    d->functions = identities;
    for (uint32_t i = 0; i < functions && c->status == XR_XIR_OK; ++i) {
        XrXirFunctionIdentity id = identities[i];
        id.module = checked_u32(c, id.module); id.exported = checked_u32(c, id.exported);
        id.nominal_owner = checked_u32(c, id.nominal_owner);
        id.member_access = checked_u32(c, id.member_access);
        id.cleanup_owner = checked_u32(c, id.cleanup_owner);
        id.promises = checked_u32(c, id.promises);
        id.method_kind = checked_u32(c, id.method_kind);
        id.test_role = checked_u32(c, id.test_role);
        id.test_timeout_milliseconds = checked_u32(c, id.test_timeout_milliseconds);
        id.native_callable = checked_u32(c, id.native_callable);
        id.capture_owner = checked_u32(c, id.capture_owner);
        id.capture_count = checked_u32(c, id.capture_count);
        id.test_panic_code = checked_u32(c, id.test_panic_code);
        if (c->reading && id.test_panic_code && !xr_xir_target_supports_test_process(&c->target))
            c->status = XR_XIR_UNSUPPORTED;
        if (c->reading) identities[i] = id;
    }
    XrXirSlot *slots = checked_array(c, d->slots, d->slot_count, sizeof(*slots), 12);
    d->slots = slots;
    for (uint32_t i = 0; i < d->slot_count && c->status == XR_XIR_OK; ++i) {
        XrXirSlot slot = slots[i];
        slot.module = checked_u32(c, slot.module);
        slot.type = (XrXirType) checked_u32(c, (uint32_t) slot.type);
        slot.mutable = checked_u32(c, slot.mutable);
        if (c->reading) slots[i] = slot;
    }
    XrXirLiteral *literals = checked_array(c, d->literals, d->literal_count, sizeof(*literals), 4);
    d->literals = literals;
    for (uint32_t i = 0; i < d->literal_count && c->status == XR_XIR_OK; ++i) {
        XrXirLiteral literal = literals[i];
        literal.bytes = checked_blob(c, literal.bytes, &literal.length);
        if (c->reading) literals[i] = literal;
    }
    checked_implementations(c, d);
    uint32_t map_count=checked_count(c,d->map_literal_count,&c->structural.instructions,12);
    XrXirMapLiteral *maps=checked_array(c,d->map_literals,map_count,sizeof(*maps),12);
    if(c->reading){d->map_literals=maps;d->map_literal_count=maps?map_count:0;}
    for(uint32_t n=0;maps && n<map_count && c->status==XR_XIR_OK;++n) {
        XrXirMapLiteral literal=maps[n];
        literal.file.bytes=checked_blob(c,literal.file.bytes,&literal.file.length);
        if(c->reading)maps[n]=literal;
        literal.module=checked_u32(c,literal.module);
        uint32_t count=checked_count(c,literal.count,&c->structural.parameters,12);
        XrXirMapLiteralOrigin *items=checked_array(c,literal.items,count,sizeof(*items),12);
        literal.items=items;literal.count=items?count:0;
        if(c->reading)maps[n]=literal;
        for(uint32_t p=0;p<literal.count && c->status==XR_XIR_OK;++p) {
            XrXirMapLiteralOrigin origin=items[p];
            origin.kind=checked_u32(c,origin.kind);origin.line=checked_u32(c,origin.line);origin.column=checked_u32(c,origin.column);
            if(c->reading)items[p]=origin;
        }
    }
    uint32_t names_count=checked_count(c,d->parameter_name_count,&c->structural.instructions,20);
    XrXirParameterNames *rows=checked_array(c,d->parameter_names,names_count,sizeof(*rows),20);
    if(c->reading){d->parameter_names=rows;d->parameter_name_count=rows?names_count:0;}
    for(uint32_t n=0;rows && n<names_count && c->status==XR_XIR_OK;++n) {
        XrXirParameterNames row=rows[n];
        row.kind=checked_u32(c,row.kind);row.owner=checked_u32(c,row.owner);
        row.member=checked_u32(c,row.member);row.parameter_offset=checked_u32(c,row.parameter_offset);
        uint32_t count=checked_count(c,row.count,&c->structural.parameters,4);
        XrXirLiteral *names=checked_array(c,row.names,count,sizeof(*names),4);
        row.names=names;row.count=names?count:0;
        if(c->reading)rows[n]=row;
        for(uint32_t p=0;p<row.count && c->status==XR_XIR_OK;++p) {
            XrXirLiteral name=names[p];
            name.bytes=checked_blob(c,name.bytes,&name.length);
            if(c->reading)names[p]=name;
        }
    }
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES && c->status==XR_XIR_OK;++f) {
        XrXirTypeBindings *table=&d->type_bindings[f];
        uint32_t count=checked_count(c,table->count,&c->structural.instructions,32);
        XrXirTypeBinding *links=checked_array(c,table->rows,count,sizeof(*links),32);
        if (c->reading) *table=(XrXirTypeBindings){links,links?count:0};
        for (uint32_t i=0;links && i<count && c->status==XR_XIR_OK;++i) {
            XrXirTypeBinding row=links[i];
            row.module=checked_u32(c,row.module);
            row.from=checked_u32(c,row.from);
            row.owner=checked_u32(c,row.owner);
            row.declaration=checked_u32(c,row.declaration);
            row.role=checked_u32(c,row.role);
            row.name=checked_u32(c,row.name);
            row.selector=checked_u32(c,row.selector);
            row.upstream=checked_u32(c,row.upstream);
            if (c->reading) links[i]=row;
        }
    }
    uint32_t witness_count=checked_count(c,d->hashable_witness_count,&c->structural.instructions,12);
    XrXirHashableWitness *witnesses=checked_array(c,d->hashable_witnesses,witness_count,sizeof(*witnesses),12);
    if(c->reading){d->hashable_witnesses=witnesses;d->hashable_witness_count=witnesses?witness_count:0;}
    for(uint32_t n=0;witnesses && n<witness_count && c->status==XR_XIR_OK;++n) {
        XrXirHashableWitness row=witnesses[n];
        row.nominal_type=(XrXirType)checked_u32(c,(uint32_t)row.nominal_type);
        row.equals_function=checked_u32(c,row.equals_function);
        row.hash_function=checked_u32(c,row.hash_function);
        if(c->reading)witnesses[n]=row;
    }
}
static XrXirInterfaceApplication *checked_applications(CheckedCursor *c,
    const XrXirInterfaceApplication *source, uint32_t *count) {
    uint32_t size = checked_u32(c, *count);
    XrXirInterfaceApplication *applications = checked_array(c, source, size, sizeof(*applications), 8);
    *count = applications ? size : 0;
    for (uint32_t i = 0; i < *count && c->status == XR_XIR_OK; ++i) {
        XrXirInterfaceApplication app = applications[i];
        checked_application(c, &app);
        if (c->reading) applications[i] = app;
    }
    return applications;
}
static XrXirConstraint *checked_constraints(CheckedCursor *c,
    const XrXirConstraint *source, uint32_t count) {
    XrXirConstraint *constraints = checked_array(c, source, count, sizeof(*constraints), 8);
    for (uint32_t p = 0; constraints && p < count && c->status == XR_XIR_OK; ++p) {
        XrXirConstraint constraint = constraints[p];
        constraint.markers = checked_u32(c, constraint.markers);
        constraint.interfaces = checked_applications(c, constraint.interfaces, &constraint.interface_count);
        if (c->reading) constraints[p] = constraint;
    }
    return constraints;
}
static void checked_generics(CheckedCursor *c, XrXirModule *m) {
    uint32_t present = checked_u32(c, m->generics ? 1u : 0u);
    if (c->status == XR_XIR_OK && present > 1) c->status = XR_XIR_BAD_STRUCTURE;
    if (!present || c->status != XR_XIR_OK) return;
    XrXirGeneric *generics = checked_array(c, m->generics, m->function_count, sizeof(*generics), 8);
    m->generics = generics;
    for (uint32_t f = 0; f < m->function_count && c->status == XR_XIR_OK; ++f) {
        XrXirGeneric g = generics[f];
        g.parameter_count = checked_count(c, g.parameter_count, &c->structural.parameters, 8);
        uint32_t kinds_present = checked_u32(c, g.parameter_kinds ? 1u : 0u);
        if (kinds_present > 1 || (kinds_present && !g.parameter_count)) {
            c->status = XR_XIR_BAD_STRUCTURE; break;
        }
        uint32_t *kinds = kinds_present ? checked_array(c, g.parameter_kinds,
            g.parameter_count, sizeof(*kinds), 4) : NULL;
        bool result_variable = false;
        for (uint32_t p = 0; kinds && p < g.parameter_count && c->status == XR_XIR_OK; ++p) {
            uint32_t kind = checked_u32(c, kinds[p]);
            if (kind > XR_XIR_BINDER_RESULT_VARIABLE) c->status = XR_XIR_BAD_STRUCTURE;
            result_variable |= kind == XR_XIR_BINDER_RESULT_VARIABLE;
            if (c->reading) kinds[p] = kind;
        }
        if (c->status == XR_XIR_OK && kinds_present && !result_variable) c->status = XR_XIR_BAD_STRUCTURE;
        g.parameter_kinds = kinds;
        g.constraints = checked_constraints(c, g.constraints, g.parameter_count);
        g.argument_count = checked_u32(c, g.argument_count);
        XrXirType *arguments = checked_array(c, g.arguments, g.argument_count, sizeof(*arguments), 4);
        g.arguments = arguments;
        for (uint32_t a = 0; a < g.argument_count && c->status == XR_XIR_OK; ++a) {
            XrXirType type = (XrXirType) checked_u32(c, (uint32_t) arguments[a]);
            if (c->reading) arguments[a] = type;
        }
        if (c->reading) generics[f] = g;
    }
}
static XrXirLiteral checked_nominal_name(CheckedCursor *c, XrXirLiteral name) {
    name.length = checked_u32(c, name.length);
    if (!checked_room(c, name.length)) return c->reading?(XrXirLiteral){0}:name;
    if (c->reading) {
        if (name.length == UINT32_MAX) { c->status = XR_XIR_BUDGET; return (XrXirLiteral) {0}; }
        char *bytes = checked_array(c, NULL, name.length + 1, 1, 1);
        if (!bytes) return (XrXirLiteral) {0};
        c->status=xir_receive_copy(c->control,bytes,c->input+c->position,name.length);
        if (c->status!=XR_XIR_OK) {xr_compile_resources_free(bytes);return (XrXirLiteral){0};}
        name.bytes = bytes;
    } else if (c->output && name.length) {
        if (name.length<=4096) memcpy(c->output+c->position,name.bytes,name.length);
        else c->status=xir_compile_resource_status(xir_lower_copy_span(c->control,
            c->output+c->position,name.bytes,name.length));
        if (c->status!=XR_XIR_OK) return name;
    }
    c->position += name.length;
    return name;
}
static void checked_nominals(CheckedCursor *c, XrXirTypes *types, uint32_t count) {
    if (!count || c->status != XR_XIR_OK) return;
    XrXirNominalTable *table = checked_array(c, types->nominals, 1, sizeof(*table), 20);
    if (c->reading) types->nominals = table;
    if (!table) return;
    XrXirNominalDeclaration *declarations = checked_array(c, table->declarations, count, sizeof(*declarations), 20);
    if (c->reading) { table->declarations = declarations; table->count = declarations ? count : 0; }
    if (!declarations) return;
    for (uint32_t i = 0; i < count && c->status == XR_XIR_OK; ++i) {
        XrXirNominalDeclaration d = declarations[i];
        d.module = checked_nominal_name(c, d.module);
        d.name = checked_nominal_name(c, d.name);
        d.exported = checked_u32(c, d.exported);
        d.kind = checked_u32(c, d.kind);
        d.flags = checked_u32(c, d.flags);
        d.parent = checked_u32(c,d.parent);
        d.native.native_id = checked_u32(c, d.native.native_id);
        for (unsigned n = 0; n < sizeof(d.native.source_fingerprint); ++n)
            d.native.source_fingerprint[n] = (uint8_t)checked_integer(c, d.native.source_fingerprint[n], 1);
        uint32_t parameters = checked_count(c, d.parameter_count, &c->structural.parameters, 8);
        XrXirConstraint *constraints = checked_constraints(c, d.constraints, parameters);
        d.constraints = constraints; d.parameter_count = constraints ? parameters : 0;
        uint32_t fields = checked_u32(c, d.field_count);
        XrXirNominalField *members = checked_array(c, d.fields, fields, sizeof(*members), 16);
        d.fields = members; d.field_count = members ? fields : 0;
        for (uint32_t j = 0; j < d.field_count && c->status == XR_XIR_OK; ++j) {
            XrXirNominalField field = members[j];
            field.name = checked_nominal_name(c, field.name);
            field.type = (XrXirType) checked_u32(c, (uint32_t) field.type);
            field.flags = checked_u32(c, field.flags);
            if (c->reading) members[j] = field;
        }
        uint32_t variants = checked_u32(c, d.variant_count);
        XrXirNominalVariant *cases = checked_array(c, d.variants, variants, sizeof(*cases), 12);
        d.variants = cases; d.variant_count = cases ? variants : 0;
        for (uint32_t j = 0; j < d.variant_count && c->status == XR_XIR_OK; ++j) {
            XrXirNominalVariant variant = cases[j];
            variant.name = checked_nominal_name(c, variant.name);
            variant.field_begin = checked_u32(c, variant.field_begin);
            variant.field_count = checked_u32(c, variant.field_count);
            if (c->reading) cases[j] = variant;
        }
        if (c->reading) declarations[i] = d;
    }
}
static void checked_interface_parents(CheckedCursor *c, XrXirInterfaceDeclaration *d) {
    d->parents = checked_applications(c, d->parents, &d->parent_count);
}
static void checked_interfaces(CheckedCursor *c, XrXirTypes *types, uint32_t count) {
    if (!count || c->status != XR_XIR_OK) return;
    XrXirInterfaceTable *table = checked_array(c, types->interfaces, 1, sizeof(*table), 24);
    if (c->reading) types->interfaces = table;
    if (!table) return;
    XrXirInterfaceDeclaration *declarations = checked_array(c, table->declarations, count, sizeof(*declarations), 24);
    if (c->reading) { table->declarations = declarations; table->count = declarations ? count : 0; }
    if (!declarations) return;
    for (uint32_t i = 0; i < count && c->status == XR_XIR_OK; ++i) {
        XrXirInterfaceDeclaration d = declarations[i];
        d.module = checked_nominal_name(c, d.module);
        d.name = checked_nominal_name(c, d.name);
        d.exported = checked_u32(c, d.exported);
        uint32_t parameters = checked_count(c, d.parameter_count, &c->structural.parameters, 8);
        XrXirConstraint *constraints = checked_constraints(c, d.constraints, parameters);
        d.constraints = constraints; d.parameter_count = constraints ? parameters : 0;
        checked_interface_parents(c, &d);
        uint32_t count_methods = checked_u32(c, d.method_count);
        XrXirInterfaceMethod *methods = checked_array(c, d.methods, count_methods, sizeof(*methods), 16);
        d.methods = methods; d.method_count = methods ? count_methods : 0;
        for (uint32_t j = 0; j < d.method_count && c->status == XR_XIR_OK; ++j) {
            XrXirInterfaceMethod method = methods[j];
            method.name = checked_nominal_name(c, method.name);
            method.signature = (XrXirType) checked_u32(c, (uint32_t) method.signature);
            method.receiver = checked_u32(c, method.receiver);
            uint32_t own = checked_count(c,method.own_parameter_count,&c->structural.parameters, 8);
            XrXirConstraint *own_constraints = checked_constraints(c,method.constraints,own);
            method.constraints = own_constraints;
            method.own_parameter_count = own_constraints ? own : 0;
            if (c->reading) methods[j] = method;
        }
        if (c->reading) declarations[i] = d;
    }
}
static void checked_types(CheckedCursor *c, XrXirModule *m) {
    uint32_t count = checked_u32(c, m->types ? m->types->count : 0);
    uint32_t nominals = checked_u32(c, m->types && m->types->nominals ? m->types->nominals->count : 0);
    uint32_t interfaces = checked_u32(c, m->types && m->types->interfaces ? m->types->interfaces->count : 0);
    if (c->status != XR_XIR_OK || (!count && !nominals && !interfaces)) return;
    if (count > XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE) { c->status = XR_XIR_BUDGET; return; }
    XrXirTypes *types = checked_array(c, m->types, 1, sizeof(*types), 12);
    if (!types) return;
    m->types = types;
    XrXirTypeNode *signatures = checked_array(c, types->nodes, count, sizeof(*signatures), 12);
    if (c->reading) { types->nodes = signatures; types->count = signatures ? count : 0; }
    if (count && !signatures) return;
    for (uint32_t i = 0; i < count && c->status == XR_XIR_OK; ++i) {
        XrXirTypeNode s = signatures[i];
        s.kind = checked_u32(c, s.kind);
        s.parameter_span = checked_u32(c, s.parameter_span);
        if (s.kind == XR_XIR_TYPE_CALLABLE) {
            s.parameter_count = checked_count(c, s.parameter_count, &c->structural.parameters, 12);
            XrXirCallableParameter *parameters = checked_array(c, s.parameters, s.parameter_count, sizeof(*parameters), 12);
            s.parameters = parameters;
            for (uint32_t p = 0; p < s.parameter_count && c->status == XR_XIR_OK; ++p) {
                XrXirCallableParameter parameter = parameters[p];
                parameter.type = (XrXirType) checked_u32(c, (uint32_t) parameter.type);
                parameter.mode = checked_u32(c, parameter.mode);
                parameter.escaping = checked_u32(c, parameter.escaping);
                if (c->reading) parameters[p] = parameter;
            }
            s.result = (XrXirType) checked_u32(c, (uint32_t) s.result);
            s.element = (XrXirType) checked_u32(c, (uint32_t) s.element);
            s.flags = checked_u32(c, s.flags);
        } else if (s.kind==XR_XIR_TYPE_FIXED_ARRAY) {
            s.element=(XrXirType)checked_u32(c,(uint32_t)s.element);
            s.parameter_count=checked_u32(c,s.parameter_count);
            if(!xr_xir_fixed_array_element_admitted(s.element) ||
                !s.parameter_count || s.parameter_count>65535)
                c->status=XR_XIR_BAD_TYPE;
        } else if ((s.kind == XR_XIR_TYPE_TUPLE || s.kind == XR_XIR_TYPE_UNION || s.kind==XR_XIR_TYPE_DATA_UNION)) {
            s.parameter_count = checked_count(c, s.parameter_count, &c->structural.parameters, 4);
            XrXirCallableParameter *fields = checked_array(c, s.parameters, s.parameter_count, sizeof(*fields), 4);
            s.parameters = fields;
            for (uint32_t p = 0; p < s.parameter_count && c->status == XR_XIR_OK; ++p) {
                XrXirType field = (XrXirType)checked_u32(c,(uint32_t)fields[p].type);
                if (c->reading) fields[p] = (XrXirCallableParameter){field,0,0};
            }
        } else if (s.kind == XR_XIR_TYPE_MAP || s.kind == XR_XIR_TYPE_TASK || s.kind == XR_XIR_TYPE_ITERATOR) {
            s.element = (XrXirType)checked_u32(c, (uint32_t)s.element);
            s.result = (XrXirType)checked_u32(c, (uint32_t)s.result);
            if (s.kind == XR_XIR_TYPE_TASK) s.flags = checked_u32(c, s.flags);
        } else if (s.kind == XR_XIR_TYPE_ARRAY || s.kind == XR_XIR_TYPE_SET || s.kind == XR_XIR_TYPE_CELL ||
                   s.kind == XR_XIR_TYPE_NULLABLE || s.kind == XR_XIR_TYPE_ATOMIC || s.kind == XR_XIR_TYPE_TASK ||
                   s.kind == XR_XIR_TYPE_SLICE || (s.kind == XR_XIR_TYPE_MUT_SLICE || s.kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(s.kind) || s.kind == XR_XIR_TYPE_PTR || s.kind == XR_XIR_TYPE_MUT_PTR)) {
            s.element = (XrXirType) checked_u32(c, (uint32_t) s.element);
        } else if (s.kind == XR_XIR_TYPE_NOMINAL) {
            s.nominal.declaration = checked_u32(c, s.nominal.declaration);
            s.nominal.argument_count = checked_count(c, s.nominal.argument_count, &c->structural.parameters, 4);
            XrXirType *arguments = checked_array(c, s.nominal.arguments, s.nominal.argument_count, sizeof(*arguments), 4);
            s.nominal.arguments = arguments;
            for (uint32_t a = 0; a < s.nominal.argument_count && c->status == XR_XIR_OK; ++a) {
                XrXirType argument = (XrXirType) checked_u32(c, (uint32_t) arguments[a]);
                if (c->reading) arguments[a] = argument;
            }
            s.nominal.field_count = checked_count(c, s.nominal.field_count, &c->structural.parameters, 4);
            XrXirType *fields = checked_array(c, s.nominal.fields, s.nominal.field_count, sizeof(*fields), 4);
            s.nominal.fields = fields;
            for (uint32_t f = 0; f < s.nominal.field_count && c->status == XR_XIR_OK; ++f) {
                XrXirType field = (XrXirType) checked_u32(c, (uint32_t) fields[f]);
                if (c->reading) fields[f] = field;
            }
        } else if (c->status == XR_XIR_OK) {
            c->status = XR_XIR_BAD_TYPE;
        }
        if (c->reading) signatures[i] = s;
    }
    checked_nominals(c, types, nominals);
    checked_interfaces(c, types, interfaces);
}
static void checked_defaults(CheckedCursor *c, XrXirModule *module) {
    const XrXirDefaultTable *original = module->defaults;
    uint32_t count = checked_u32(c, original ? original->count : 0);
    if (c->status != XR_XIR_OK || !count) return;
    XrXirDefaultTable *table = checked_array(c, original, 1, sizeof(*table), 16);
    if (c->reading) module->defaults = table;
    if (!table) return;
    XrXirDefaultBinding *records = checked_array(c, table->records, count, sizeof(*records), 16);
    if (c->reading) { table->records = records; table->count = records ? count : 0; }
    if (!records) return;
    for (uint32_t i = 0; i < count && c->status == XR_XIR_OK; ++i) {
        XrXirDefaultBinding record = records[i];
        record.owner_kind = checked_u32(c, record.owner_kind);
        record.owner = checked_u32(c, record.owner);
        record.ordinal = checked_u32(c, record.ordinal);
        record.function = checked_u32(c, record.function);
        if (c->reading) records[i] = record;
    }
}
#include "xxir_checked_comptime.inc.c"
static void checked_slot_facts(CheckedCursor *c,const XrXirModule *module,XrXirConstruction *owner) {
    uint32_t count=checked_u32(c,c->reading?0:owner->slots.count);
    uint32_t expected=module->declarations?module->declarations->slot_count:0;
    if (c->status!=XR_XIR_OK) return;
    if (count!=expected) { c->status=XR_XIR_BAD_STRUCTURE;return; }
    XrXirSlotFact *rows=checked_array(c,(void *)owner->slots.rows,count,sizeof(*rows),12);
    if (c->reading) { owner->slots.rows=rows;owner->slots.count=rows?count:0; }
    for (uint32_t s=0;s<count && c->status==XR_XIR_OK;++s) {
        XrXirSlotFact row=rows[s];
        row.slot=checked_u32(c,row.slot);
        row.name=checked_blob(c,row.name,&row.name_length);
        if (c->reading) rows[s]=row;
        row.exported=checked_u32(c,row.exported);
        row.constant_key.kind=(XrXirConstantKeyKind)checked_u32(c,row.constant_key.kind);
        row.constant_key.bits=checked_integer(c,row.constant_key.bits,8);
        row.constant_key.string.bytes=checked_blob(c,row.constant_key.string.bytes,&row.constant_key.string.length);
        if (c->reading) rows[s]=row;
        if (c->status==XR_XIR_OK && (row.slot!=s || row.exported>1 || !row.name_length))
            c->status=XR_XIR_BAD_STRUCTURE;
    }
}
/* The exact dense denominators are wire facts, even when every helper is zero. */
static void checked_construction(CheckedCursor *c, XrXirModule *module,
    XrXirConstruction **construction) {
    if (c->status != XR_XIR_OK) return;
    if (!c->reading && !*construction) { c->status = XR_XIR_BAD_STRUCTURE; return; }
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    uint32_t expected = table && table->declarations ? table->count : 0;
    uint32_t count = checked_u32(c, c->reading ? 0 : (*construction)->count);
    if (c->status != XR_XIR_OK) return;
    if (count != expected) { c->status = XR_XIR_BAD_STRUCTURE; return; }
    if (c->reading) {
        XrXirStatus status = XR_XIR_OK;
        XrXirConstruction *owner = xir_type_copy_zero(&c->remaining,1,sizeof(*owner),&status,c->control);
        if (!owner) { c->status = status; return; }
        owner->context = c->remaining;
        *construction = owner;
        owner->rows = checked_array(c, NULL, count, sizeof(*owner->rows), 8);
        owner->count = owner->rows ? count : 0;
        owner->kinds = checked_array(c, NULL, count, sizeof(*owner->kinds), 8);
    }
    XrXirConstruction *owner = *construction;
    for (uint32_t n = 0; n < count && c->status == XR_XIR_OK; ++n) {
        XrXirConstructionRow row = owner->rows[n];
        if (c->reading) owner->kinds[n] = table->declarations[n].kind;
        row.default_initializer = checked_u32(c, row.default_initializer);
        uint32_t fields = checked_u32(c, row.field_count);
        if (c->status != XR_XIR_OK) return;
        if (fields != table->declarations[n].field_count) { c->status = XR_XIR_BAD_STRUCTURE; return; }
        uint32_t *values = checked_array(c, row.field_initializers, fields, sizeof(*values), 4);
        if (c->reading) {
            row.field_initializers = values; row.field_count = values ? fields : 0;
            owner->rows[n] = row;
        }
        for (uint32_t f = 0; f < fields && c->status == XR_XIR_OK; ++f) {
            uint32_t value = checked_u32(c, values[f]);
            if (c->reading) values[f] = value;
        }
    }
    uint32_t edges=checked_u32(c,c->reading?0:owner->materialization_count);
    if (c->status!=XR_XIR_OK) return;
    XrXirMaterializationBinding *bindings=checked_array(c,owner->materializations,edges,sizeof(*bindings),16);
    if (c->reading) { owner->materializations=bindings;owner->materialization_count=bindings?edges:0; }
    for (uint32_t i=0;i<edges && c->status==XR_XIR_OK;++i) {
        XrXirMaterializationBinding row=bindings[i];
        row.caller=checked_u32(c,row.caller);row.instruction=checked_u32(c,row.instruction);
        row.function=checked_u32(c,row.function);row.nominal=checked_u32(c,row.nominal);
        if (c->reading) bindings[i]=row;
    }
    if (c->status==XR_XIR_OK) checked_comptime(c,owner);
    if (c->status==XR_XIR_OK) checked_slot_facts(c,module,owner);
    if (c->status!=XR_XIR_OK) return;
    uint32_t returns=checked_u32(c,c->reading?0:owner->borrow_returns.count);
    if (returns>module->function_count) {c->status=XR_XIR_BAD_STRUCTURE;return;}
    XrXirBorrowReturn *borrowed=checked_array(c,owner->borrow_returns.rows,returns,sizeof(*borrowed),20);
    if (c->reading) owner->borrow_returns=(XrXirBorrowReturns){borrowed,borrowed?returns:0};
    for (uint32_t i=0;i<returns && c->status==XR_XIR_OK;++i) {
        XrXirBorrowReturn row=borrowed[i];
        row.function=checked_u32(c,row.function);row.receiver=checked_u32(c,row.receiver);
        row.nominal=checked_u32(c,row.nominal);row.field=checked_u32(c,row.field);
        row.native_callable=checked_u32(c,row.native_callable);
        if (c->reading) borrowed[i]=row;
    }
    /* Tag 12 wraps one scalar selector and its closed record readers.
     * Tags 13 through 19 append the nullable Value array and the String, Bool and F64 Map readers.
     * Tag 20 appends the four nullable scalar array readers as one group. */
    const uint32_t record_readers_tag = 12, nullable_arrays_tag = 20;
    uint32_t parse = 0;
    if (!c->reading && owner->has_json_parse) {
        const uint32_t *readers = owner->json_parse.special_readers;
        if (readers[XR_XIR_JSON_SPECIAL_READER_STRING_ARRAY_NULLABLE] ||
            readers[XR_XIR_JSON_SPECIAL_READER_I64_ARRAY_NULLABLE] ||
            readers[XR_XIR_JSON_SPECIAL_READER_BOOL_ARRAY_NULLABLE] ||
            readers[XR_XIR_JSON_SPECIAL_READER_F64_ARRAY_NULLABLE]) parse = nullable_arrays_tag;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_F64_MAP_NULLABLE]) parse = 19;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_F64_MAP]) parse = 18;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_BOOL_MAP_NULLABLE]) parse = 17;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_BOOL_MAP]) parse = 16;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_STRING_MAP_NULLABLE]) parse = 15;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_STRING_MAP]) parse = 14;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_VALUE_ARRAY_NULLABLE]) parse = 13;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_VALUE_NULLABLE]) parse = 11;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_OBJECT_NULLABLE]) parse = 10;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_VALUE_ARRAY]) parse = 9;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_I64_MAP_NULLABLE]) parse = 8;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_I64_MAP]) parse = 7;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_BOOL_ARRAY]) parse = 6;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_VALUE] || readers[XR_XIR_JSON_SPECIAL_READER_OBJECT])
            parse = 5;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_I64_NULLABLE] || readers[XR_XIR_JSON_SPECIAL_READER_STRING_NULLABLE] ||
            readers[XR_XIR_JSON_SPECIAL_READER_BOOL_NULLABLE] || readers[XR_XIR_JSON_SPECIAL_READER_F64_NULLABLE])
            parse = 4;
        else if (readers[XR_XIR_JSON_SPECIAL_READER_I64_ARRAY] || readers[XR_XIR_JSON_SPECIAL_READER_F64_ARRAY])
            parse = 3;
        else parse = readers[XR_XIR_JSON_SPECIAL_READER_STRING_ARRAY] ? 2 : 1;
    }
    const uint32_t tag = checked_u32(c, owner->json_record_reader_count ? record_readers_tag : parse);
    const bool record_readers = tag == record_readers_tag;
    parse = record_readers ? checked_u32(c, parse) : tag;
    if (c->status != XR_XIR_OK) return;
    if (parse > nullable_arrays_tag || parse == record_readers_tag || (record_readers && !parse)) {
        c->status = XR_XIR_BAD_STRUCTURE;
        return;
    }
    if (parse) {
        XrXirJsonCodecSite site = c->reading ? (XrXirJsonCodecSite){0} : owner->json_parse;
        site.caller = checked_u32(c, site.caller);
        site.instruction = checked_u32(c, site.instruction);
        site.integer_reader = checked_u32(c, site.integer_reader);
        site.float_reader = checked_u32(c, site.float_reader);
        site.bool_reader = checked_u32(c, site.bool_reader);
        site.string_reader = checked_u32(c, site.string_reader);
        if (parse >= 2) {
            uint32_t *string = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_STRING_ARRAY];
            *string = checked_u32(c, *string);
            if (parse == 2 && !*string) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 3) {
            uint32_t *integer = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_I64_ARRAY];
            uint32_t *floating = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_F64_ARRAY];
            *integer = checked_u32(c, *integer);
            *floating = checked_u32(c, *floating);
            if (parse == 3 && !*integer && !*floating) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 4) {
            bool nullable = false;
            for (uint32_t i = XR_XIR_JSON_SPECIAL_READER_I64_NULLABLE; i <= XR_XIR_JSON_SPECIAL_READER_F64_NULLABLE; ++i) {
                uint32_t *reader = &site.special_readers[i];
                *reader = checked_u32(c, *reader);
                nullable |= *reader != 0;
            }
            if (parse == 4 && !nullable) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 5) {
            uint32_t *value = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_VALUE];
            uint32_t *object = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_OBJECT];
            *value = checked_u32(c, *value);
            *object = checked_u32(c, *object);
            if (parse == 5 && !*value && !*object) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 6) {
            uint32_t *boolean = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_BOOL_ARRAY];
            *boolean = checked_u32(c, *boolean);
            if (parse == 6 && !*boolean) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 7) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_I64_MAP];
            *map = checked_u32(c, *map);
            if (parse == 7 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 8) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_I64_MAP_NULLABLE];
            *map = checked_u32(c, *map);
            if (parse == 8 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 9) {
            uint32_t *array = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_VALUE_ARRAY];
            *array = checked_u32(c, *array);
            if (parse == 9 && !*array) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 10) {
            uint32_t *object = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_OBJECT_NULLABLE];
            *object = checked_u32(c, *object);
            if (parse == 10 && !*object) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 11) {
            uint32_t *value = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_VALUE_NULLABLE];
            *value = checked_u32(c, *value);
            if (parse == 11 && !*value) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 13) {
            uint32_t *array = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_VALUE_ARRAY_NULLABLE];
            *array = checked_u32(c, *array);
            if (parse == 13 && !*array) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 14) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_STRING_MAP];
            *map = checked_u32(c, *map);
            if (parse == 14 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 15) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_STRING_MAP_NULLABLE];
            *map = checked_u32(c, *map);
            if (parse == 15 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 16) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_BOOL_MAP];
            *map = checked_u32(c, *map);
            if (parse == 16 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 17) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_BOOL_MAP_NULLABLE];
            *map = checked_u32(c, *map);
            if (parse == 17 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 18) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_F64_MAP];
            *map = checked_u32(c, *map);
            if (parse == 18 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse >= 19) {
            uint32_t *map = &site.special_readers[XR_XIR_JSON_SPECIAL_READER_F64_MAP_NULLABLE];
            *map = checked_u32(c, *map);
            if (parse == 19 && !*map) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (parse == nullable_arrays_tag) {
            bool nullable = false;
            for (uint32_t i = XR_XIR_JSON_SPECIAL_READER_STRING_ARRAY_NULLABLE;
                i <= XR_XIR_JSON_SPECIAL_READER_F64_ARRAY_NULLABLE; ++i) {
                uint32_t *reader = &site.special_readers[i];
                *reader = checked_u32(c, *reader);
                nullable |= *reader != 0;
            }
            if (!nullable) c->status = XR_XIR_BAD_STRUCTURE;
        }
        if (record_readers && c->status == XR_XIR_OK) {
            uint32_t readers = checked_u32(c, c->reading ? 0 : owner->json_record_reader_count);
            if (!readers || readers > module->function_count) { c->status = XR_XIR_BAD_STRUCTURE; return; }
            XrXirJsonRecordReader *rows = checked_array(c, owner->json_record_readers, readers, sizeof(*rows), 12);
            if (c->reading && rows) {
                owner->json_record_readers = rows;
                owner->json_record_reader_count = readers;
            }
            for (uint32_t i = 0; i < readers && c->status == XR_XIR_OK; ++i) {
                XrXirJsonRecordReader row = rows[i];
                row.module = checked_u32(c, row.module);
                row.function = checked_u32(c, row.function);
                row.result = checked_u32(c, row.result);
                if (c->reading) rows[i] = row;
            }
        }
        if (c->reading && c->status == XR_XIR_OK) {
            owner->json_parse = site;
            owner->has_json_parse = true;
        }
    }
}

static void checked_module(CheckedCursor *c, XrXirModule *m, XrXirConstruction **construction, uint32_t evidence_limit);
static void checked_effect_parameters(CheckedCursor *c, XrXirFunctionEffectContract *contract) {
    XrXirEffectParameter *parameters = checked_array(c, contract->parameters,
        contract->parameter_count, sizeof(*parameters), 4);
    if (c->reading) contract->parameters = parameters;
    for (uint32_t p = 0; p < contract->parameter_count && c->status == XR_XIR_OK; ++p) {
        XrXirEffectParameter value = parameters[p];
        value.kind = checked_u32(c, value.kind);
        if (c->reading) parameters[p] = value;
    }
}
static void checked_root_formula(CheckedCursor *c, XrXirRootFormula *formula) {
    formula->constant_mask = checked_u32(c, formula->constant_mask);
    formula->term_count = checked_u32(c, formula->term_count);
    XrXirRootTerm *terms = checked_array(c, formula->terms, formula->term_count, sizeof(*terms), 8);
    if (c->reading) formula->terms = terms;
    for (uint32_t t = 0; t < formula->term_count && c->status == XR_XIR_OK; ++t) {
        XrXirRootTerm term = terms[t];
        term.kind = checked_u32(c, term.kind);
        term.index = checked_u32(c, term.index);
        if (c->reading) terms[t] = term;
    }
}
static void checked_effect_values(CheckedCursor *c, XrXirFunctionEffectContract *contract) {
    contract->value_count = checked_u32(c, contract->value_count);
    XrXirRootValueIdentity *values = checked_array(c, contract->values,
        contract->value_count, sizeof(*values), 12);
    if (c->reading) contract->values = values;
    for (uint32_t v = 0; v < contract->value_count && c->status == XR_XIR_OK; ++v) {
        XrXirRootValueIdentity value = values[v];
        value.instruction = checked_u32(c, value.instruction);
        value.mode = checked_u32(c, value.mode);
        value.declared_type = (XrXirType)checked_u32(c, (uint32_t)value.declared_type);
        if (c->reading) values[v] = value;
    }
}
static void checked_effect_bindings(CheckedCursor *c, XrXirFunctionEffectContract *contract) {
    contract->binding_count = checked_u32(c, contract->binding_count);
    XrXirEffectCallBinding *bindings = checked_array(c, contract->bindings,
        contract->binding_count, sizeof(*bindings), 16);
    if (c->reading) contract->bindings = bindings;
    for (uint32_t b = 0; b < contract->binding_count && c->status == XR_XIR_OK; ++b) {
        XrXirEffectCallBinding value = bindings[b];
        value.family = checked_u32(c, value.family);
        value.instruction = checked_u32(c, value.instruction);
        value.parameter = checked_u32(c, value.parameter);
        value.value = checked_u32(c, value.value);
        if (c->reading) bindings[b] = value;
    }
}
static void checked_effect_contracts(CheckedCursor *c, XrXirModule *module, XrXirProvenance *p) {
    uint32_t count = checked_u32(c, p->contract_count);
    if (c->status == XR_XIR_OK && count != module->function_count) c->status = XR_XIR_BAD_STRUCTURE;
    XrXirFunctionEffectContract *contracts = checked_array(c, p->contracts, count,
        sizeof(*contracts), 20);
    if (c->reading) { p->contracts = contracts; p->contract_count = contracts ? count : 0; }
    for (uint32_t f = 0; f < count && c->status == XR_XIR_OK; ++f) {
        XrXirFunctionEffectContract contract = contracts[f];
        contract.parameter_count = checked_u32(c, contract.parameter_count);
        if (c->status == XR_XIR_OK && contract.parameter_count != module->functions[f].parameter_count)
            c->status = XR_XIR_BAD_STRUCTURE;
        checked_effect_parameters(c, &contract);
        checked_root_formula(c, &contract.formula);
        checked_effect_values(c, &contract);
        checked_effect_bindings(c, &contract);
        if (c->reading) contracts[f] = contract;
    }
}
static void checked_effect_arguments(CheckedCursor *c, XrXirOrigin *origin) {
    origin->effect_argument_count = checked_u32(c, origin->effect_argument_count);
    XrXirEffectArgument *arguments = checked_array(c, origin->effect_arguments,
        origin->effect_argument_count, sizeof(*arguments), 8);
    if (c->reading) origin->effect_arguments = arguments;
    for (uint32_t a = 0; a < origin->effect_argument_count && c->status == XR_XIR_OK; ++a) {
        XrXirEffectArgument argument = arguments[a];
        argument.parameter = checked_u32(c, argument.parameter);
        argument.type = (XrXirType)checked_u32(c, (uint32_t)argument.type);
        if (c->reading) arguments[a] = argument;
    }
}
static void checked_effect_origins(CheckedCursor *c, XrXirModule *module, XrXirProvenance *p) {
    uint32_t count = checked_u32(c, p->count);
    if (c->status == XR_XIR_OK && count != module->function_count) c->status = XR_XIR_BAD_STRUCTURE;
    XrXirOrigin *origins = checked_array(c, p->origins, count, sizeof(*origins), 12);
    if (c->reading) { p->origins = origins; p->count = origins ? count : 0; }
    for (uint32_t f = 0; f < count && c->status == XR_XIR_OK; ++f) {
        XrXirOrigin origin = origins[f];
        origin.function = checked_u32(c, origin.function);
        origin.argument_count = checked_u32(c, origin.argument_count);
        XrXirType *arguments = checked_array(c, origin.arguments,
            origin.argument_count, sizeof(*arguments), 4);
        origin.arguments = arguments;
        for (uint32_t a = 0; a < origin.argument_count && c->status == XR_XIR_OK; ++a) {
            XrXirType type = (XrXirType)checked_u32(c, (uint32_t)arguments[a]);
            if (c->reading) arguments[a] = type;
        }
        checked_effect_arguments(c, &origin);
        if (c->reading) origins[f] = origin;
    }
}
static void checked_effect_proofs(CheckedCursor *c, XrXirProvenance *p) {
    uint32_t count = checked_u32(c, p->binding_count);
    XrXirEffectBindingProof *bindings = checked_array(c, p->bindings, count,
        sizeof(*bindings), 24);
    if (c->reading) { p->bindings = bindings; p->binding_count = bindings ? count : 0; }
    for (uint32_t b = 0; b < count && c->status == XR_XIR_OK; ++b) {
        XrXirEffectBindingProof proof = bindings[b];
        proof.family = checked_u32(c, proof.family);
        proof.caller = checked_u32(c, proof.caller);
        proof.instruction = checked_u32(c, proof.instruction);
        proof.callee = checked_u32(c, proof.callee);
        proof.parameter = checked_u32(c, proof.parameter);
        proof.actual_value = checked_u32(c, proof.actual_value);
        if (c->reading) bindings[b] = proof;
    }
}
#include "xxir_checked_lexical.inc.c"
static void checked_provenance(CheckedCursor *c, XrXirModule *m, uint32_t evidence_limit) {
    uint32_t kind = checked_u32(c, m->provenance ? m->provenance->kind : XR_XIR_EVIDENCE_ABSENT);
    if (c->status != XR_XIR_OK) return;
    if (kind > evidence_limit || kind > XR_XIR_EVIDENCE_EVALUATION) {
        c->status = XR_XIR_BAD_STRUCTURE; return;
    }
    if (kind == XR_XIR_EVIDENCE_ABSENT) return;
    XrXirProvenance *p = checked_array(c, m->provenance, 1, sizeof(*p), 4);
    if (c->reading) { m->provenance = p; if (p) p->kind = kind; }
    if (!p) return;
    if (kind == XR_XIR_EVIDENCE_TEMPLATE) {
        checked_effect_contracts(c, m, p);
        checked_lexical(c,m,p);
        return;
    }
    XrXirArtifact *source = checked_array(c, p->source, 1, sizeof(*source), 8);
    if (c->reading) {
        p->source = source;
        if (source) {
            source->module.stage = XR_XIR_CHECKED;
            source->context = c->remaining;
            source->target = c->target;
        }
    }
    if (!source) return;
    if (!xr_xir_target_equal(&source->target, &c->target)) { c->status = XR_XIR_BAD_LAYOUT; return; }
    XrXirModule original = source->module;
    checked_module(c, &original, &source->construction, XR_XIR_EVIDENCE_TEMPLATE);
    if (c->reading) source->module = original;
    if (c->status != XR_XIR_OK) return;
    checked_effect_origins(c, m, p);
    checked_effect_proofs(c, p);
    checked_lexical(c,m,p);
}
static void checked_module_fields(CheckedCursor *c, XrXirModule *m, XrXirConstruction **construction, uint32_t evidence_limit) {
    uint32_t kind = checked_u32(c, (uint32_t)m->linkage_kind);
    if (c->status == XR_XIR_OK && kind > XR_XIR_LIBRARY) c->status = XR_XIR_BAD_STRUCTURE;
    if (c->reading && c->status == XR_XIR_OK) m->linkage_kind = (XrXirLinkageKind)kind;
    if (c->status != XR_XIR_OK) return;
    uint32_t count = checked_count(c, m->function_count, &c->structural.functions, 28);
    uint32_t declarations = checked_u32(c, m->declarations ? 1u : 0u);
    if (c->status == XR_XIR_OK && declarations > 1) c->status = XR_XIR_BAD_STRUCTURE;
    XrXirFunction *functions = checked_array(c, m->functions, count, sizeof(*functions), 28);
    m->functions = functions; m->function_count = functions ? count : 0;
    for (uint32_t i = 0; i < m->function_count && c->status == XR_XIR_OK; ++i) {
        XrXirFunction f = functions[i];
        checked_function(c, &f);
        if (c->reading) functions[i] = f;
    }
    if (c->status != XR_XIR_OK) return;
    if (declarations) {
        XrXirDeclarations *owned = checked_array(c, m->declarations, 1, sizeof(*owned), 24);
        m->declarations = owned;
        if (!owned) return;
        XrXirDeclarations d = *owned;
        checked_declarations(c, &d, count);
        if (c->reading) *owned = d;
    }
    checked_generics(c, m);
    checked_types(c, m);
    if (c->status == XR_XIR_OK) checked_construction(c, m, construction);
    if (c->status == XR_XIR_OK) checked_defaults(c, m);
    if (c->status == XR_XIR_OK) checked_provenance(c, m, evidence_limit);
}
static void checked_module(CheckedCursor *c, XrXirModule *m, XrXirConstruction **construction, uint32_t evidence_limit) {
    if (c->status != XR_XIR_OK) return;
    /* Each inventory uses the same current caller limits. The nested Source
     * cursor shares the physical byte range and ledger, but cannot spend its
     * enclosing module's counters. evidence_limit bounds nesting to a leaf. */
    CheckedCursor module = *c;
    module.structural = c->remaining.limits;
    checked_module_fields(&module, m, construction, evidence_limit);
    c->position = module.position;
    c->status = module.status;
    c->next_poll = module.next_poll;
}
#include "xxir_checked_source_ranges.inc.c"

static XrXirStatus checked_digest(const uint8_t *bytes,size_t size,uint8_t digest[32],
    XrCompileRequestControl *control) {
    XrSHA256Context sha;
    xr_sha256_init(&sha);
    XrXirStatus status=xir_compile_resource_status(xir_lower_sha256_span(control,&sha,bytes,32));
    if (status==XR_XIR_OK)
        status=xir_compile_resource_status(xir_lower_sha256_span(control,&sha,bytes+64,size-64));
    if (status==XR_XIR_OK) xr_sha256_final(&sha,digest);
    return status;
}
static XrXirStatus checked_error(XrXirStatus status, XrXirDiagnostic *diagnostic) {
    if (diagnostic) *diagnostic = (XrXirDiagnostic) {status, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE};
    return status;
}
static XrXirStatus checked_encode_mode(const XrXirArtifact *artifact,XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic,bool evaluation,XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = artifact->context;
    XrXirCompileContext *budget = &compile_state;
    if (!output) return checked_error(XR_XIR_BAD_STRUCTURE, diagnostic);

    if (!artifact || artifact->module.stage != XR_XIR_CHECKED)
        return checked_error(XR_XIR_BAD_STAGE, diagnostic);
    if (evaluation?(!artifact->evaluation_only || !xir_effect_evidence_is_evaluation(&artifact->module)):
        xir_artifact_is_evaluation(artifact)) return checked_error(XR_XIR_BAD_STAGE,diagnostic);
    XrXirCompileContext limits = *budget;
    size_t capacity = SIZE_MAX;
    const XrXirTarget source_target = artifact->target;
    const XrXirTarget target = xr_xir_target_unbound(&source_target) ? xr_xir_target_host() : source_target;
    if (!xr_xir_target_is_host(&target))
        return checked_error(XR_XIR_BAD_LAYOUT, diagnostic);
    CheckedCursor c = {NULL, NULL, evaluation?76u:64u, capacity, limits.limits, limits,
        XR_XIR_OK, false, control, 0, source_target};
    XrXirModule module = artifact->module;
    XrXirConstruction *construction = artifact->construction;
    XirCheckedSourceRanges source_ranges = artifact->source_ranges;
    checked_module(&c,&module,&construction,evaluation?XR_XIR_EVIDENCE_EVALUATION:XR_XIR_EVIDENCE_INSTANCE);
    if (!evaluation && module.linkage_kind == XR_XIR_LIBRARY)
        checked_source_ranges(&c, &source_ranges);
    if (c.status != XR_XIR_OK) return checked_error(c.status, diagnostic);
    size_t size = c.position;
    uint8_t *bytes = xir_type_copy_zero(&artifact->context,size,1,&allocation_status,control);
    if (!bytes) return checked_error(allocation_status, diagnostic);

    memcpy(bytes,evaluation?"XRCEV\0\0\0":"XRCHK\0\0\0",8);
    c = (CheckedCursor) {NULL, bytes, 8, size, limits.limits, limits, XR_XIR_OK, false, control, 0, source_target};
    checked_u32(&c, evaluation ? XR_XIR_EVALUATION_SCHEMA : XR_XIR_CHECKED_SCHEMA);
    checked_u32(&c, XR_XIR_CHECKED_CONTRACT);
    checked_u32(&c, XR_XIR_CHECKED);
    checked_u32(&c, target.os | (target.architecture << 8) | (target.abi_version << 16));
    checked_integer(&c, size - 64, 8);
    c.position = 64; module = artifact->module;
    if (evaluation) {
        const XirEvaluationRoot *root=&artifact->module.provenance->evaluation;
        checked_u32(&c,root->caller);checked_u32(&c,root->instruction);checked_u32(&c,root->callee);
    }
    checked_module(&c,&module,&construction,evaluation?XR_XIR_EVIDENCE_EVALUATION:XR_XIR_EVIDENCE_INSTANCE);
    if (!evaluation && module.linkage_kind == XR_XIR_LIBRARY)
        checked_source_ranges(&c, &source_ranges);
    if (c.status != XR_XIR_OK || c.position != size) {
        xr_compile_resources_free(bytes); return checked_error(c.status != XR_XIR_OK ? c.status : XR_XIR_BAD_STRUCTURE, diagnostic);
    }

    XrXirStatus status=checked_digest(bytes,size,bytes+32,control);
    if (status==XR_XIR_OK && control)
        status=xir_compile_resource_status(xr_compile_request_control_poll(control));
    if (status!=XR_XIR_OK) {xr_compile_resources_free(bytes);return checked_error(status,diagnostic);}
    *output = (XrXirCheckedPacket) {bytes, size};
    return XR_XIR_OK;
}
static XrXirStatus checked_encode(const XrXirArtifact *artifact,XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    return checked_encode_mode(artifact,output,diagnostic,false,control);
}
static inline XrXirStatus checked_evaluation_encode(const XrXirArtifact *artifact,XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    return checked_encode_mode(artifact,output,diagnostic,true,control);
}

#endif // XXIR_CHECKED_CODEC_INC_C
