/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_allocations.c - Representative construction failures never publish
 */
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "lir/xlir_builder.h"
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>

#define REQUIRE(c)                                                                                 \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static size_t allocation_index, fail_at = SIZE_MAX, live_allocations, live_bytes;
typedef union AllocationHeader {
    long double scalar_alignment;
    void *pointer_alignment;
    size_t bytes;
} AllocationHeader;
static void *injected_allocate(size_t size) {
    if (allocation_index++ == fail_at || size > SIZE_MAX - sizeof(AllocationHeader)) return NULL;
    AllocationHeader *allocation = xr_malloc(sizeof(*allocation) + size);
    if (!allocation) return NULL;
    allocation->bytes = size;++live_allocations;live_bytes += size;
    return allocation + 1;
}
static void injected_free(void *memory) {
    if (!memory) return;
    AllocationHeader *allocation = (AllocationHeader *)memory - 1;
    REQUIRE(live_allocations && live_bytes >= allocation->bytes);
    --live_allocations;live_bytes -= allocation->bytes;xr_free(allocation);
}

/* Inject into the production allocator calls without replacing graph logic. */
#undef xr_malloc
#define xr_malloc(size) injected_allocate(size)
#undef xr_free
#define xr_free(memory) injected_free(memory)
#include "lir/xlir.c"
#include "lir_recursive_type_fixture.h"

static void creation_failure(size_t point) {
    XrLirType type = XR_LIR_I64;
    XrLirIntrinsic intrinsic = {19, &type, 1, type, true, 0};
    XrLirRegistry registry = {&intrinsic, 1};
    XrLirModule *module = NULL;
    allocation_index = 0;
    fail_at = point;
    REQUIRE(xr_lir_module_create(&registry, &module) == XR_LIR_OUT_OF_MEMORY);
    REQUIRE(module == NULL);
}

static void instruction_failure(void) {
    fail_at = SIZE_MAX;
    XrLirModule *module = NULL;
    REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    XrLirFunctionSpec spec = {.name = "owned", .name_length = 5, .result = XR_LIR_UNIT};
    XrLirFunction function = {0};
    XrLirBlock block = {0};
    REQUIRE(xr_lir_declare_function(module, &spec, &function) == XR_LIR_OK);
    REQUIRE(xr_lir_define_function(module, function) == XR_LIR_OK);
    REQUIRE(xr_lir_add_block(module, function, NULL, 0, &block) == XR_LIR_OK);
    REQUIRE(xr_lir_set_entry(module, function, block) == XR_LIR_OK);
    XrLirInstruction instruction = {.op = XR_LIR_CONST,
                                     .type = XR_LIR_I64,
                                     .bits = 7,
                                     .source = {"fault.xr", 8, 1, 1, 1, 4}};
    XrLirValue value = {0};
    fail_at = allocation_index;
    REQUIRE(xr_lir_emit_value(module, block, &instruction, &value) == XR_LIR_OUT_OF_MEMORY);
    REQUIRE(!value.id && !value.module);
    XrLirDiagnostic diagnostic;
    REQUIRE(xr_lir_module_finish(module, &diagnostic) == XR_LIR_OUT_OF_MEMORY);
    REQUIRE(diagnostic.status == XR_LIR_OUT_OF_MEMORY && diagnostic.message[0]);
    xr_lir_module_destroy(module);
}

static void literal_allocation_failure(unsigned which) {
    fail_at = SIZE_MAX;allocation_index = 0;
    XrLirModule *module = NULL;REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    XrLirLiteral first = {0}, output = {0};
    if (which == 2) REQUIRE(xr_lir_add_literal(module, "kept", 4, &first) == XR_LIR_OK);
    fail_at = allocation_index + (which == 1 ? 1u : 0u);
    REQUIRE(xr_lir_add_literal(module, "bytes", 5, &output) == XR_LIR_OUT_OF_MEMORY);
    REQUIRE(!output.module && !output.id);
    REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OUT_OF_MEMORY);
    xr_lir_module_destroy(module);REQUIRE(!live_allocations && !live_bytes);
    fail_at = SIZE_MAX;module = NULL;
    REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    REQUIRE(xr_lir_add_literal(module, "bytes", 5, &output) == XR_LIR_OK);
    REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    const uint8_t *bytes = NULL;size_t length = 0;
    REQUIRE(xr_lir_literal_view(module, output, &bytes, &length) == XR_LIR_OK);
    REQUIRE(length == 5 && !memcmp(bytes, "bytes", 5));
    xr_lir_module_destroy(module);REQUIRE(!live_allocations && !live_bytes);
}

static XrLirStatus add_declaration(XrLirModule *module, bool records, uint32_t n) {
    char name[] = "key0";
    name[3] = (char)('0' + n);
    if (records) {
        XrLirRecordIdentity identity = {.module="test", .module_length=4, .name=name, .name_length=4};
        XrLirType type = XR_LIR_I64;
        XrLirStatus status = xr_lir_record_type(module, &identity, NULL, 0, &type);
        REQUIRE(type == (status == XR_LIR_OK ? XR_LIR_TYPE_COUNT + n : XR_LIR_I64));
        return status;
    }
    XrLirFunctionSpec spec = {.name=name, .name_length=4, .result=XR_LIR_UNIT};
    XrLirFunction function = {module, 1};
    XrLirStatus status = xr_lir_declare_function(module, &spec, &function);
    if (status == XR_LIR_OK) REQUIRE(function.module == module && function.id == n + 1);
    else REQUIRE(!function.module && !function.id);
    return status;
}

static void check_declaration_prefix(const XrLirModule *module, bool records, uint32_t count) {
    const XrLirDeclarationIndex *index = records ? &module->record_declarations : &module->function_names;
    const uint32_t *slots = records ? index->slots : module->inline_function_names;
    REQUIRE(slots && index->count == count);
    if (!records) REQUIRE(!index->slots && index->capacity == 32);
    REQUIRE((records ? module->type_count : module->function_count) == count);
    uint32_t occupied = 0;
    for (uint32_t i = 0; i < index->capacity; ++i) occupied += slots[i] != 0;
    REQUIRE(occupied == count);
    for (uint32_t n = 0; n < count; ++n) {
        char name[] = "key0";
        name[3] = (char)('0' + n);
        if (records) {
            const XrLirRecordIdentity *id = &module->types[n].record;
            REQUIRE(id->module_length == 4 && !memcmp(id->module, "test", 4));
            REQUIRE(id->name_length == 4 && !memcmp(id->name, name, 4));
        } else {
            const XrLirFunctionData *f = &module->functions[n];
            REQUIRE(f->name_length == 4 && !memcmp(f->name, name, 4));
        }
        uint32_t hash = records ? xr_hash_bytes_update(xr_hash_bytes("test", 4), name, 4) : xr_hash_bytes(name, 4);
        uint32_t slot = hash & (index->capacity - 1);
        while (slots[slot] && slots[slot] != n + 1)
            slot = (slot + 1) & (index->capacity - 1);
        REQUIRE(slots[slot] == n + 1);
    }
}

static void declaration_growth_failures(bool records) {
    // The ninth record grows the declaration and type indices. The ninth
    // function copies the name and grows the vector, still using inline slots.
    for (size_t point = 0; point < 3; ++point) {
        fail_at = SIZE_MAX;
        XrLirModule *module = NULL;
        REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
        for (uint32_t n = 0; n < 8; ++n) REQUIRE(add_declaration(module, records, n) == XR_LIR_OK);
        const XrLirDeclarationIndex *index = records ? &module->record_declarations : &module->function_names;
        REQUIRE(index->capacity == (records ? 16u : 32u));
        size_t live = live_allocations, bytes = live_bytes;
        check_declaration_prefix(module, records, 8);
        allocation_index = 0;
        fail_at = point < 2 ? point : SIZE_MAX;
        XrLirStatus status = add_declaration(module, records, 8);
        fail_at = SIZE_MAX;
        REQUIRE(index->capacity == (records && !point ? 16u : 32u));
        if (point < 2) {
            REQUIRE(status == XR_LIR_OUT_OF_MEMORY && allocation_index == point + 1);
            if (records) REQUIRE(module->type_index_capacity == 16);
            else REQUIRE(live == live_allocations && bytes == live_bytes);
            check_declaration_prefix(module, records, 8);
            XrLirDiagnostic diagnostic = {0};
            REQUIRE(xr_lir_module_finish(module, &diagnostic) == XR_LIR_OUT_OF_MEMORY);
            REQUIRE(diagnostic.status == XR_LIR_OUT_OF_MEMORY && diagnostic.message[0]);
            REQUIRE(!xr_lir_module_is_readable(module));
        } else {
            REQUIRE(status == XR_LIR_OK);
            check_declaration_prefix(module, records, 9);
            for (uint32_t n = 0; n < module->function_count; ++n) {
                XrLirFunction function = {module, n + 1};
                XrLirBlock block = {0};
                XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
                REQUIRE(xr_lir_define_function(module, function) == XR_LIR_OK);
                REQUIRE(xr_lir_add_block(module, function, NULL, 0, &block) == XR_LIR_OK);
                REQUIRE(xr_lir_set_entry(module, function, block) == XR_LIR_OK);
                REQUIRE(xr_lir_set_terminator(module, block, &ret) == XR_LIR_OK);
            }
            REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
            if (records) check_declaration_prefix(module, true, 9);
            else REQUIRE(!index->slots && !index->count && !index->capacity);
        }
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
    }
}

static XrLirStatus type_pool_build(XrLirModule **module) {
    XrLirStatus status = xr_lir_module_create(NULL, module);
    for (uint32_t n = 1; status == XR_LIR_OK && n <= 24; ++n) {
        XrLirType output = XR_LIR_I64;
        status = xr_lir_fixed_array_type(*module, XR_LIR_U8, n, &output);
        if (status != XR_LIR_OK) REQUIRE(output == XR_LIR_I64);
        for (uint32_t depth = 0; depth < 2 && status == XR_LIR_OK; ++depth) {
            XrLirType nullable = XR_LIR_I64;
            status = xr_lir_nullable_type(*module, output, &nullable);
            if (status != XR_LIR_OK) REQUIRE(nullable == XR_LIR_I64);
            output = nullable;
        }
        if (status == XR_LIR_OK) {
            XrLirCallableParameter parameters[] = {{.type=XR_LIR_I64}, {.type=output}};
            XrLirCallableType signature = {.parameters=parameters, .parameter_count=2, .result=output};
            XrLirType callable = XR_LIR_I64;
            status = xr_lir_callable_type(*module, &signature, &callable);
            if (status != XR_LIR_OK) REQUIRE(callable == XR_LIR_I64);
            if (status == XR_LIR_OK) {
                XrLirType cell = XR_LIR_I64;
                status = xr_lir_cell_type(*module, (XrLirCellType){callable, 0}, &cell);
                if (status != XR_LIR_OK) REQUIRE(cell == XR_LIR_I64);
            }
        }
        if (status == XR_LIR_OK) {
            XrLirType tuple = XR_LIR_I64;
            status = xr_lir_tuple_i64_type(*module, n, &tuple);
            if (status != XR_LIR_OK) REQUIRE(tuple == XR_LIR_I64);
        }
        if (status == XR_LIR_OK) {
            XrLirRecordField fields[] = {{"name", 4, XR_LIR_STRING, 0, 0}, {"score", 5, XR_LIR_I64, 0, 0}};
            XrLirType record = XR_LIR_I64;
            XrLirRecordArgument argument = {.type=XR_LIR_I64};
            XrLirRecordIdentity identity = {.module="test", .module_length=4, .name="Entry", .name_length=5, .arguments=&argument, .argument_count=1};
            status = xr_lir_record_type(*module, &identity, fields, 2, &record);
            if (status != XR_LIR_OK) REQUIRE(record == XR_LIR_I64);
        }
        if(status==XR_LIR_OK) {
            XrLirMapLiteralOrigin origins[]={{0,3,12},{1,4,9}};
            XrLirMapLiteral literal={"app.xr",6,origins,2};uint32_t ordinal=77;
            status=xr_lir_map_literal_add(*module,&literal,&ordinal);
            if(status!=XR_LIR_OK)REQUIRE(ordinal==77);
        }
    }
    return status;
}

typedef enum ImportRows { IMPORT_FN, IMPORT_FN_AND_REF, IMPORT_RECORD, IMPORT_RECURSIVE, IMPORT_COUNT } ImportRows;
static void callable_import_failures(ImportRows rows) {
    static const char *const titles[IMPORT_COUNT] = {"Fn", "Fn/reference", "Record/Nullable", "Recursive struct and enum"};
    const bool lent = rows == IMPORT_FN_AND_REF, records = rows == IMPORT_RECORD;
    fail_at = SIZE_MAX;
    XrLirModule *source = NULL;
    REQUIRE(xr_lir_module_create(NULL, &source) == XR_LIR_OK);
    XrLirType type = XR_LIR_I64;
    if (rows == IMPORT_RECURSIVE) {
        const XrLirRecordIdentity identity = {.module="test", .module_length=4, .name="Folder", .name_length=6};
        const XrLirRecordIdentity entry = {.module="test", .module_length=4, .name="Entry", .name_length=5};
        const XrLirSumVariant arms[] = {{.name="File", .name_length=4}, {.name="Sub", .name_length=3, .field_count=1}};
        XrLirRecordField fields[] = {{"kids", 4, XR_LIR_ARRAY, 0, 0}, {"name", 4, XR_LIR_STRING, 0, 0}};
        REQUIRE(recursive_array_type(source, &identity, fields, 2, NULL, 0, &type) == XR_LIR_OK);
        XrLirRecordField part = {"inside", 6, type, 0, 0};
        REQUIRE(xr_lir_error_sum_type(source, &entry, &part, 1, arms, 2, &type) == XR_LIR_OK);
        REQUIRE(xr_lir_array_catalog_install(source) == XR_LIR_OK);
    } else for (uint32_t i = 0; i < 16; ++i) {
        if (records) {
            XrLirRecordField field = {"child", 5, type, 0, 0};
            XrLirRecordArgument argument = {.type=type};
            XrLirRecordIdentity identity = {.module="test", .module_length=4, .name="Chain", .name_length=5, .arguments=&argument, .argument_count=1};
            REQUIRE(xr_lir_record_type(source, &identity, &field, 1, &type) == XR_LIR_OK);
            REQUIRE(xr_lir_nullable_type(source, type, &type) == XR_LIR_OK);
            continue;
        }
        XrLirCallableParameter parameter = {.type=type, .mode=lent ? XR_PARAM_REF : XR_PARAM_READ};
        /* A function value is inline storage, a plain integer has a reference of its own. */
        if (lent && !i) parameter.type = XR_LIR_I64_REF;
        else if (lent) REQUIRE(xr_lir_value_ref_type(source, type, &parameter.type) == XR_LIR_OK);
        XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=type};
        REQUIRE(xr_lir_callable_type(source, &signature, &type) == XR_LIR_OK);
    }
    REQUIRE(xr_lir_module_finish(source, NULL) == XR_LIR_OK);
    size_t retained_count = live_allocations, retained_bytes = live_bytes;
    allocation_index = 0;
    XrLirModule *target = NULL;
    XrLirType imported = 0;
    REQUIRE(xr_lir_module_create(NULL, &target) == XR_LIR_OK);
    REQUIRE(xr_lir_import_type(target, source, type, &imported) == XR_LIR_OK);
    size_t sites = allocation_index;
    xr_lir_module_destroy(target);
    for (size_t point = 0; point < sites; ++point) {
        fail_at = point;
        allocation_index = 0;
        target = NULL;
        imported = 0;
        XrLirStatus status = xr_lir_module_create(NULL, &target);
        if (status == XR_LIR_OK) status = xr_lir_import_type(target, source, type, &imported);
        REQUIRE(status == XR_LIR_OUT_OF_MEMORY && !imported);
        xr_lir_module_destroy(target);
        REQUIRE(live_allocations == retained_count && live_bytes == retained_bytes);
    }
    fail_at = SIZE_MAX;
    REQUIRE(xr_lir_verify(source, NULL) == XR_LIR_OK);
    xr_lir_module_destroy(source);
    REQUIRE(!live_allocations && !live_bytes);
    printf("%s cross-owner import failures covered %zu allocation sites\n",
        titles[rows], sites);
}

static void type_pool_failures(void) {
    fail_at = SIZE_MAX;
    allocation_index = 0;
    XrLirModule *source = NULL;
    REQUIRE(type_pool_build(&source) == XR_LIR_OK);
    size_t construction_sites = allocation_index;
    REQUIRE(xr_lir_module_finish(source, NULL) == XR_LIR_OK);
    xr_lir_module_destroy(source);
    REQUIRE(!live_allocations && !live_bytes);
    for (size_t point = 0; point < construction_sites; ++point) {
        allocation_index = 0;
        fail_at = point;
        XrLirModule *module = NULL;
        REQUIRE(type_pool_build(&module) == XR_LIR_OUT_OF_MEMORY);
        if (module) REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OUT_OF_MEMORY);
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
    }
    fail_at = SIZE_MAX;
    source = NULL;
    REQUIRE(type_pool_build(&source) == XR_LIR_OK);
    REQUIRE(xr_lir_module_finish(source, NULL) == XR_LIR_OK);
    size_t retained_count = live_allocations, retained_bytes = live_bytes;
    allocation_index = 0;
    XrLirModule *copy = NULL;
    REQUIRE(xr_lir_module_create(NULL, &copy) == XR_LIR_OK);
    REQUIRE(xr_lir_copy_types(copy, source) == XR_LIR_OK);
    size_t receiving_sites = allocation_index;
    xr_lir_module_destroy(copy);
    for (size_t point = 0; point < receiving_sites; ++point) {
        fail_at = point;
        allocation_index = 0;
        copy = NULL;
        XrLirStatus status = xr_lir_module_create(NULL, &copy);
        if (status == XR_LIR_OK) status = xr_lir_copy_types(copy, source);
        REQUIRE(status == XR_LIR_OUT_OF_MEMORY);
        if (copy) REQUIRE(xr_lir_module_finish(copy, NULL) == XR_LIR_OUT_OF_MEMORY);
        xr_lir_module_destroy(copy);
        REQUIRE(live_allocations == retained_count && live_bytes == retained_bytes);
    }
    fail_at = SIZE_MAX;
    REQUIRE(xr_lir_verify(source, NULL) == XR_LIR_OK);
    xr_lir_module_destroy(source);
    REQUIRE(!live_allocations && !live_bytes);
    printf("type pool construction/receiving failures covered %zu/%zu allocation sites\n",
        construction_sites, receiving_sites);
}

static void callable_parameter_failures(bool explicit_contracts) {
    size_t sites = 0;
    for (size_t point = 0; !point || point <= sites; ++point) {
        fail_at = SIZE_MAX;
        XrLirModule *module = NULL;
        REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
        XrLirType callable = 0;
        XrLirCallableType signature = {.result=XR_LIR_I64};
        REQUIRE(xr_lir_callable_type(module, &signature, &callable) == XR_LIR_OK);
        XrLirType parameters[] = {callable, XR_LIR_I64, callable};
        XrLirFunctionCallableParameter rows[] = {
            {.contract={.type=callable}},
            {.parameter=2, .contract={.type=callable, .escaping=true}}
        };
        XrLirFunctionSpec spec = {.name="receiver", .name_length=8, .parameters=parameters,
            .parameter_count=3, .result=XR_LIR_UNIT};
        if (explicit_contracts) {
            spec.callable_parameters = rows;
            spec.callable_parameter_count = 2;
        }
        allocation_index = 0;
        fail_at = point ? point - 1 : SIZE_MAX;
        XrLirFunction function = {0};
        XrLirStatus status = xr_lir_declare_function(module, &spec, &function);
        if (!point) {
            sites = allocation_index;
            REQUIRE(status == XR_LIR_OK);
            XrLirFunctionData *data = &module->functions[function.id - 1];
            REQUIRE(data->callable_parameter_count == 2 && data->callable_parameters != rows);
            memset(rows, 0, sizeof(rows));
            REQUIRE(data->callable_parameters[0].contract.type == callable &&
                !data->callable_parameters[0].contract.escaping);
            REQUIRE(data->callable_parameters[1].parameter == 2 &&
                data->callable_parameters[1].contract.escaping == explicit_contracts);
        } else REQUIRE(status == XR_LIR_OUT_OF_MEMORY && !function.module && !function.id);
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
    }
    fail_at = SIZE_MAX;
    printf("callable formal %s contracts cover %zu receiving allocation sites\n",
        explicit_contracts ? "explicit" : "default", sites);
}

static void map_catalog_failures(void) {
    size_t sites = 0;
    for (size_t point = 0; !point || point <= sites; ++point) {
        fail_at = SIZE_MAX;
        XrLirModule *module = NULL;
        REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
        allocation_index = 0;
        fail_at = point ? point - 1 : SIZE_MAX;
        XrLirStatus status = xr_lir_map_catalog_install(module, false, false, false, false, false);
        if (!point) { sites = allocation_index; REQUIRE(status == XR_LIR_OK && sites); }
        else REQUIRE(status == XR_LIR_OUT_OF_MEMORY);
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
    }
    fail_at = SIZE_MAX;
    printf("Map typed catalog %zu receiving allocation failures drained\n", sites);
}

/* Pass borrowed, unterminated slices. The first and seventeenth names have
 * the same byte hash, and the next name has the first as a strict prefix. */
static XrLirStatus declare_number(XrLirModule *module, uint32_t n, XrLirFunction *function) {
    char name[16];
    int length = snprintf(name, sizeof(name), "item%u", n);
    REQUIRE(length > 0 && (size_t)length < sizeof(name));
    if (n == 0 || n == 16 || n == 17) {
        length = n == 17 ? 11 : 10;
        memcpy(name, n == 16 ? "fn_04e7el7" : "fn_1o5ppveX", (size_t)length);
    }
    memset(name + length, '#', sizeof(name) - (size_t)length);
    XrLirFunctionSpec spec = {.name=name, .name_length=(size_t)length, .result=XR_LIR_UNIT};
    XrLirStatus status = xr_lir_declare_function(module, &spec, function);
    memset(name, '!', sizeof(name));
    return status;
}

static XrLirModule *declaration_prefix(uint32_t count) {
    XrLirModule *module = NULL;
    fail_at = SIZE_MAX;
    REQUIRE(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    for (uint32_t i = 0; i < count; ++i) {
        XrLirFunction function = {0};
        REQUIRE(declare_number(module, i, &function) == XR_LIR_OK);
        REQUIRE(function.module == module && function.id == i + 1);
        REQUIRE(module->function_names.count == i + 1);
        REQUIRE((module->function_names.slots == NULL) == (i < 16));
        REQUIRE(module->function_names.slots != module->inline_function_names);
    }
    return module;
}

static void declaration_growth(uint32_t count) {
    /* Fail every allocation at the small-table transition and during rehash.
     * The builder keeps its first error. Only a fresh owner can retry. */
    for (size_t point = 0; ; ++point) {
        XrLirModule *module = declaration_prefix(count);
        XrLirFunction function = {module, 1};
        size_t live = live_allocations, bytes = live_bytes;
        const XrLirDeclarationIndex *index = &module->function_names;
        const uint32_t *previous = index->slots;
        uint32_t capacity = index->capacity;
        REQUIRE(capacity == 2 * count && index->count == count);
        REQUIRE((previous == NULL) == (count == 16));
        const uint32_t *slots = previous ? previous : module->inline_function_names;
        uint32_t saved[64];
        REQUIRE(capacity <= sizeof(saved) / sizeof(*saved));
        memcpy(saved, slots, capacity * sizeof(*saved));
        allocation_index = 0;
        fail_at = point;
        XrLirStatus status = declare_number(module, count, &function);
        fail_at = SIZE_MAX;
        if (status == XR_LIR_OK) {
            REQUIRE(point == allocation_index && point >= 3 && function.id == count + 1);
            REQUIRE(index->slots && index->capacity >= 2 * (size_t)function.id);
            REQUIRE(index->count == function.id && index->capacity == 2 * capacity);
        } else {
            REQUIRE(status == XR_LIR_OUT_OF_MEMORY && !function.module && !function.id);
            REQUIRE(module->function_count == count);
            REQUIRE(live == live_allocations && bytes == live_bytes);
            REQUIRE(index->capacity == capacity && index->slots == previous && index->count == count);
            REQUIRE(!memcmp(saved, slots, capacity * sizeof(*saved)));
            for (uint32_t i = 0; i < capacity; ++i)
                REQUIRE(slots[i] <= count);
            REQUIRE(declare_number(module, count, &function) == XR_LIR_OUT_OF_MEMORY);
            REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OUT_OF_MEMORY);
        }
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
        if (status == XR_LIR_OK) break;
    }
}

static void declaration_names(void) {
    REQUIRE(xr_hash_bytes("fn_1o5ppve", 10) == xr_hash_bytes("fn_04e7el7", 10));
    declaration_growth(16);
    declaration_growth(32);
    for (uint32_t count = 16; count <= 128; count *= 2) {
        XrLirModule *module = declaration_prefix(count);
        XrLirFunction function = {module, 1};
        const char *duplicate = count == 16 ? "fn_1o5ppve!" : "fn_04e7el7!";
        XrLirType parameter = XR_LIR_I64;
        XrLirFunctionSpec spec = {.name=duplicate, .name_length=10, .result=XR_LIR_I64,
            .parameters=&parameter, .parameter_count=1};
        fail_at = allocation_index;
        REQUIRE(xr_lir_declare_function(module, &spec, &function) == XR_LIR_INVALID_ARGUMENT);
        REQUIRE(!function.module && !function.id && allocation_index == fail_at);
        REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_INVALID_ARGUMENT);
        xr_lir_module_destroy(module);
        REQUIRE(!live_allocations && !live_bytes);
    }
    XrLirModule *module = declaration_prefix(129);
    for (uint32_t id = 1; id <= 129; ++id) {
        XrLirFunction function = {module, id};
        XrLirBlock entry = {0};
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
        REQUIRE(xr_lir_define_function(module, function) == XR_LIR_OK);
        REQUIRE(xr_lir_add_block(module, function, NULL, 0, &entry) == XR_LIR_OK);
        REQUIRE(xr_lir_set_entry(module, function, entry) == XR_LIR_OK);
        REQUIRE(xr_lir_set_terminator(module, entry, &ret) == XR_LIR_OK);
    }
    REQUIRE(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    REQUIRE(!module->function_names.slots && !module->function_names.capacity && !module->function_names.count);
    REQUIRE(!strcmp(module->functions[0].name, "fn_1o5ppve"));
    REQUIRE(!strcmp(module->functions[16].name, "fn_04e7el7"));
    REQUIRE(!strcmp(module->functions[17].name, "fn_1o5ppveX"));
    xr_lir_module_destroy(module);
    REQUIRE(!live_allocations && !live_bytes);
}

int main(void) {
    declaration_growth_failures(true);
    declaration_growth_failures(false);
    declaration_names();
    map_catalog_failures();
    callable_parameter_failures(false);
    callable_parameter_failures(true);
    for (int rows = 0; rows < IMPORT_COUNT; ++rows) callable_import_failures((ImportRows)rows);
    type_pool_failures();
    creation_failure(0);
    creation_failure(2);
    instruction_failure();
    REQUIRE(!live_allocations && !live_bytes);
    for (unsigned which = 0; which < 3; ++which) literal_allocation_failure(which);
    puts("representative LIR construction failures preserve unpublished outputs");
    return 0;
}
