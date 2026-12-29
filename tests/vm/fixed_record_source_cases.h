/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fixed_record_source_cases.h - Indexed reads and replacement of inline records
 */
#ifndef XR_TEST_FIXED_RECORD_SOURCE_CASES_H
#define XR_TEST_FIXED_RECORD_SOURCE_CASES_H

/* The item is a record with an owner. Neither the index nor the receiving
 * array can stand in for that item, even when its location is addressable. */
static void fixed_record_reject_mismatch(const XrRbcProgram *program) {
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcFunction *function = &module->functions[0];
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, 0);
    CHECK(code && code->homes);
    bool get = false, update = false;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc];
        if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS) continue;
        CHECK((word >> 16) < code->access_count);
        XrRbcValueAccess *access = (XrRbcValueAccess *)(void *)&code->accesses[word >> 16];
        bool read = access->operation == XR_RBC_VALUE_FIXED_GET;
        if (!read && access->operation != XR_RBC_VALUE_FIXED_SET) continue;
        CHECK(xr_rbc_value_instruction_valid(module, function, pc));
        uint32_t *item = read ? &access->result : &access->window;
        uint32_t saved = *item;
        *item = access->source;
        CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
        *item = access->other;
        CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
        *item = saved;
        if (!read) {
            uint32_t destination = access->result;
            CHECK(destination);
            access->result = 0;
            CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
            access->result = access->source;
            CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
            access->result = destination;
        }
        CHECK(xr_rbc_value_instruction_valid(module, function, pc));
        get |= read;
        update |= !read;
    }
    CHECK(get && update);
}

static void fixed_record_items(void) {
    XrRbcProgram *program = callable(
        "struct Row { id: i64; title: string; views: i64 }\n"
        "fn edit(i: i64) -> i64 {\n"
        "    var rows: [Row; 2] = [Row{id:1, title:\"one\", views:7}, Row{id:2, title:\"second\", views:13}]\n"
        "    if (i < 0) { return rows[i].views }\n"
        "    const before = rows\n"
        "    rows[i] = Row{id:9, title:\"new ${i}\", views:42}\n"
        "    return len(before[i].title) * 100 + len(rows[i].title) * 10 + rows[1-i].id\n"
        "}\nedit(1)\n");
    fixed_record_reject_mismatch(program);
    CHECK(run(program, 0) == 352);
    CHECK(run(program, 1) == 651);
    VM_FATAL(run(program, UINT64_MAX), "[Uncaught Panic] E0430: array index out of range: -1 (length 2)\n");
    VM_FATAL(run(program, 2), "[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n");
    xr_rbc_program_destroy(program);
}

// The old row outlives the update and the old array outlives its callee.
static void fixed_record_bindings(void) {
    XrRbcProgram *program = callable_lowered(lower(
        "struct Row { id: i64; title: string; views: i64 }\n"
        "fn make(i:i64) -> [Row;2] {\n"
        "    return [Row{id:i,title:\"first ${i}\",views:7}, Row{id:i+1,title:\"next ${i}\",views:13}]\n"
        "}\n"
        "fn change(rows:ref [Row;2], i:i64) -> Row {\n"
        "    const old = rows[i]\n"
        "    rows[i] = Row{id:9,title:\"after ${i}\",views:42}\n"
        "    return old\n"
        "}\n"
        "fn pick(rows:[Row;2], i:i64) -> Row { return rows[i] }\n"
        "var table: [Row;2] = make(3)\n"
        "fn probe() {\n"
        "    var local = table\n"
        "    const previous = change(ref table, 1)\n"
        "    assert(previous.title == \"next 3\")\n"
        "    assert(pick(table,1).title == \"after 1\")\n"
        "    assert(local[1].title == \"next 3\")\n"
        "    const saved = change(ref local,0)\n"
        "    assert(saved.title == \"first 3\")\n"
        "    assert(local[0].views == 42)\n"
        "    assert(table[0].views == 7)\n"
        "    const replaced = change(ref local,1)\n"
        "    assert(replaced.title == \"next 3\")\n"
        "    assert(previous.title == \"next 3\")\n"
        "}\nprobe()\n", false));
    uint64_t ignored = 0;
    CHECK(execute(program, NULL, 0, &ignored) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
}
#endif // XR_TEST_FIXED_RECORD_SOURCE_CASES_H
