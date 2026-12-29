/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fixed_window_source_cases.h - Borrowed fixed places and owned indexed rows
 */
#ifndef XR_TEST_FIXED_WINDOW_SOURCE_CASES_H
#define XR_TEST_FIXED_WINDOW_SOURCE_CASES_H
#include "lir/xlir_view.h"

// Only a matching fixed plan can lend to a window, and only a fresh row can receive an indexed copy.
static void fixed_window_admission(const XrRbcProgram *program, bool state) {
    const XrRbcModule *module = xr_rbc_program_view(program);
    bool borrowed = false, copied = false, ended = false, returned = false;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, f);
        if (!code) continue;
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc];
            if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS) continue;
            CHECK((word >> 16) < code->access_count);
            XrRbcValueAccess *access = (XrRbcValueAccess *)(void *)&code->accesses[word >> 16];
            if (access->operation == XR_RBC_VALUE_RETURN && access->index) {
                uint32_t event = access->index;
                CHECK(xr_rbc_value_instruction_valid(module, function, pc));
                access->index = 0;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                access->index = event;
                CHECK(xr_rbc_value_instruction_valid(module, function, pc));
                returned = true;
            }
            if (access->operation != XR_RBC_VALUE_SLICE) continue;
            CHECK(xr_rbc_value_instruction_valid(module, function, pc));
            XrRbcValueAccess saved = *access;
            if (access->index == XR_LIR_SLICE_OP_NEW) {
                CHECK(access->other && access->count == 3);
                CHECK(access->source == (state ? (uint32_t)XR_LIR_STATE_REF : 0u));
                access->other = code->homes->values[access->result].type;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                access->other = 0;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                *access = saved;
                access->source = state ? 0 : XR_LIR_STATE_REF;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                borrowed = true;
            } else if (access->index == XR_LIR_SLICE_OP_GET) {
                access->result = code->arguments[access->first + 1];
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                access->result = code->arguments[access->first];
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                copied = true;
            } else if (access->index == XR_LIR_SLICE_OP_CLEANUP) {
                XrLirHomeEvent *event = (XrLirHomeEvent *)(void *)&code->homes->events[access->window - 1];
                CHECK(event->view_storage == XR_LIR_SLICE_STORAGE_LOCAL_KEEPER);
                event->view_storage = XR_LIR_SLICE_STORAGE_BORROWED_FORMAL;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                event->view_storage = XR_LIR_SLICE_STORAGE_LOCAL_KEEPER;
                access->window = 0;
                CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
                ended = true;
            }
            *access = saved;
            CHECK(xr_rbc_value_instruction_valid(module, function, pc));
        }
    }
    CHECK(borrowed && copied && ended && returned == state);
}

static void fixed_window_rows(void) {
    XrRbcProgram *program = callable(
        "struct Row { id:i64; title:string; views:i64 }\n"
        "fn pick(data:Slice<Row>, i:i64) -> Row { return data[i] }\n"
        "fn get(rows:ref [Row;2], i:i64) -> Row { return pick(rows[:], i) }\n"
        "fn probe(i:i64) -> i64 {\n"
        "    var rows:[Row;2] = [Row{id:1,title:\"first ${i}\",views:7},Row{id:2,title:\"last ${i}\",views:13}]\n"
        "    const old = get(ref rows, i)\n"
        "    rows[i] = Row{id:9,title:\"different\",views:42}\n"
        "    return old.views * 100 + len(old.title)\n"
        "}\nprobe(1)\n");
    fixed_window_admission(program, false);
    CHECK(run(program, 0) == 707 && run(program, 1) == 1306);
    VM_FATAL(run(program, UINT64_MAX), "[Uncaught Panic] E0430: array index out of range: -1 (length 2)\n");
    VM_FATAL(run(program, 2), "[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n");
    xr_rbc_program_destroy(program);
}

static void fixed_window_state(void) {
    XrRbcProgram *program = callable_lowered(lower(
        "struct Row { id:i64; title:string; views:i64 }\n"
        "fn read(data:Slice<Row>) -> string { return data[0].title }\n"
        "fn tail(data:Slice<Row>) -> Slice<Row> { return data[1:] }\n"
        "var rows:[Row;2] = [Row{id:1,title:\"one\",views:7},Row{id:2,title:\"two\",views:13}]\n"
        "fn probe() {\n"
        "    const old = read(tail(rows[:]))\n"
        "    rows[1] = rows[0]\n"
        "    assert(old == \"two\" && read(tail(rows[:])) == \"one\")\n"
        "}\nprobe()\n", false));
    fixed_window_admission(program, true);
    uint64_t ignored = 0;
    CHECK(execute(program, NULL, 0, &ignored) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
}

// Narrow integers must stay packed across the boundary between small and large aggregates.
static void fixed_window_integers(void) {
    XrRbcProgram *program = callable(
        "fn read(bytes:Slice<u8>, words:Slice<u32>, i:i64)->i64 {\n"
        "    return (bytes[i] as i64) * 1000 + (words[i] as i64)\n"
        "}\n"
        "fn probe(i:i64)->i64 {\n"
        "    var bytes:[u8;16] = [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,255]\n"
        "    var words:[u32;17] = [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,734]\n"
        "    return read(bytes[2:], words[3:], i)\n"
        "}\nprobe(0)\n");
    CHECK(run(program, 0) == 2003 && run(program, 13) == 255734);
    xr_rbc_program_destroy(program);
    program = callable_lowered(lower(
        "fn score(a:Slice<i64>, b:Slice<u64>) -> i64 { return a[0] + (b[1] as i64) }\n"
        "var signedValues:[i64;3] = [11,23,41]\n"
        "var words:[u64;2] = [5,19]\n"
        "assert(score(signedValues[1:], words[:]) == 42)\n", false));
    uint64_t ignored = 0;
    CHECK(execute(program, NULL, 0, &ignored) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
}
#endif // XR_TEST_FIXED_WINDOW_SOURCE_CASES_H
