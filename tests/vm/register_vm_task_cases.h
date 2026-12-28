/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * register_vm_task_cases.h - Tasks, their groups and cancellation in bytecode.
 *
 * KEY CONCEPT:
 *   A task handle is a managed value, so a program that holds one comes from
 *   LIR. Each case runs it, then changes one word or one access of it, which
 *   admission must refuse. A group and a cancellation set aside need no value
 *   image, so their words are written by hand.
 */

#ifndef REGISTER_VM_TASK_CASES_H
#define REGISTER_VM_TASK_CASES_H

#include "vm/register/xrbc_code_owner.h"

#define TASK_NOTHING ((uint32_t)XR_RBC_JMP) /* to the next word */

typedef struct TaskProgram {
    XrLirModule *lir;
    XrRbcProgram *program;
    const XrRbcModule *module;
} TaskProgram;

static XrLirFunction task_function(XrLirModule *m, const char *name, const XrLirType *parameters, uint32_t count,
    XrLirType result) {
    XrLirFunction f = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name=name, .name_length=strlen(name), .result=result,
        .parameters=parameters, .parameter_count=count, .may_suspend=true}, &f));
    OK(xr_lir_define_function(m, f));
    return f;
}
static XrLirBlock task_entry(XrLirModule *m, XrLirFunction f) {
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    return entry;
}
static XrLirValue task_block_value(XrLirModule *m, XrLirBlock block, uint32_t index) {
    XrLirValue value = {0};
    OK(xr_lir_block_parameter(m, block, index, &value));
    return value;
}
/* A worker that returns its one argument. */
static XrLirFunction task_echo(XrLirModule *m, const char *name, XrLirType type) {
    XrLirFunction worker = test_function(m, name, &type, 1, type);
    XrLirValue argument = {0};
    OK(xr_lir_function_parameter(m, worker, 0, &argument));
    test_return(m, task_entry(m, worker), argument);
    return worker;
}
/* A constructed module has no readable function views yet. Each program
 * supplies the entry kind it declared for the selected worker. */
typedef struct TaskWorker {
    XrLirFunction function;
    uint32_t kind;
} TaskWorker;
static XrLirValue task_go(XrLirModule *m, XrLirBlock block, TaskWorker worker, XrLirType handle,
    const XrLirValue *arguments, uint32_t count) {
    XrLirValue task = {0};
    OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_GO, .type=handle, .callee=worker.function,
        .bits=worker.kind, .operands=arguments, .operand_count=count}, &task));
    return task;
}
static XrLirValue task_member(XrLirModule *m, XrLirBlock block, XrLirValue group, TaskWorker worker,
    XrLirType handle, XrLirValue argument) {
    XrLirValue operands[] = {group, argument}, task = {0};
    OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPED_GO, .type=handle, .callee=worker.function,
        .bits=worker.kind, .operands=operands, .operand_count=2}, &task));
    return task;
}
static void task_effect(XrLirModule *m, XrLirBlock block, XrLirOp op, const XrLirValue *operand) {
    OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op=op, .type=XR_LIR_UNIT, .operands=operand,
        .operand_count=operand ? 1u : 0u}));
}
/* Waits for TASK, which each edge hands on behind the result or the status. */
static void task_wait(XrLirModule *m, XrLirBlock block, XrLirType result, XrLirValue task, XrLirBlock next,
    const XrLirBlock *landing) {
    XrLirInstruction wait = {.op=XR_LIR_TASK_AWAIT, .type=result, .operands=&task, .operand_count=1,
        .edges={{.target=next, .arguments=&task, .argument_count=1}}, .edge_count=1};
    if (landing) {
        wait.bits = XR_LIR_AWAIT_LANDED;
        wait.edges[1] = (XrLirEdge){.target=*landing, .arguments=&task, .argument_count=1};
        wait.edge_count = 2;
    }
    OK(xr_lir_set_terminator(m, block, &wait));
}
static void task_join(XrLirModule *m, XrLirBlock block, XrLirValue group, uint64_t kind, XrLirBlock next,
    const XrLirValue *kept) {
    OK(xr_lir_set_terminator(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPE_JOIN, .type=XR_LIR_UNIT,
        .operands=&group, .operand_count=1, .bits=kind,
        .edges={{.target=next, .arguments=kept, .argument_count=kept ? 1u : 0u}}, .edge_count=1}));
}

static TaskProgram task_program(XrLirModule *m, XrLirFunction root) {
    XrLirDiagnostic diagnostic = {0};
    XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
    if (finished != XR_LIR_OK) fprintf(stderr, "task program: %s\n", diagnostic.message);
    CHECK(finished == XR_LIR_OK);
    TaskProgram p = {.lir=m};
    CHECK(xr_rbc_compile(m, root, &p.program, NULL) == XR_RBC_COMPILE_OK);
    p.module = xr_rbc_program_view(p.program);
    return p;
}
static void task_program_free(TaskProgram *p) {
    xr_rbc_program_destroy(p->program);
    xr_lir_module_destroy(p->lir);
    *p = (TaskProgram){0};
}
static uint64_t task_program_run(const TaskProgram *p) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(p->program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    uint64_t bits = 0;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_outcome_bits(outcome, &bits);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    return bits;
}
static XrRbcStatus task_program_admitted(const TaskProgram *p) {
    return xr_rbc_module_admit(p->module, xr_rbc_program_locations(p->program));
}

/* The word in place NTH with this opcode, over every function in order. */
static uint32_t *task_word(const TaskProgram *p, XrRbcOp op, unsigned nth) {
    for (size_t f = 0; f < p->module->function_count; ++f)
        for (size_t pc = 0; pc < p->module->functions[f].code_count; ++pc) {
            uint32_t *word = (uint32_t *)&p->module->functions[f].code[pc];
            if (xr_rbc_word_op(*word) == op && !nth--) return word;
        }
    CHECK(!"the program has no such word");
    return NULL;
}
typedef struct TaskAccess { uint32_t *word; XrRbcValueAccess *access; } TaskAccess;
static TaskAccess task_access(const TaskProgram *p, XrRbcValueOperation operation, unsigned nth) {
    for (size_t f = 0; f < p->module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(p->module, (uint32_t)f);
        for (size_t pc = 0; code && pc < p->module->functions[f].code_count; ++pc) {
            uint32_t *word = (uint32_t *)&p->module->functions[f].code[pc];
            if ((*word & 65535u) != XR_RBC_VALUE_ACCESS || code->accesses[*word >> 16].operation != operation ||
                nth--) continue;
            return (TaskAccess){word, (XrRbcValueAccess *)&code->accesses[*word >> 16]};
        }
    }
    CHECK(!"the program has no such access");
    return (TaskAccess){0};
}
/* Whether admission takes the program with WORDS in place of those at AT. */
static bool task_words_admitted(const TaskProgram *p, uint32_t *const *at, const uint32_t *words, size_t count) {
    uint32_t saved[4];
    CHECK(count <= sizeof(saved) / sizeof(saved[0]) && task_program_admitted(p) == XR_RBC_OK);
    for (size_t n = 0; n < count; ++n) saved[n] = *at[n];
    for (size_t n = 0; n < count; ++n) *at[n] = words[n];
    XrRbcStatus status = task_program_admitted(p);
    CHECK(status == XR_RBC_OK || status == XR_RBC_INVALID);
    for (size_t n = 0; n < count; ++n) *at[n] = saved[n];
    CHECK(task_program_admitted(p) == XR_RBC_OK);
    return status == XR_RBC_OK;
}
static bool task_word_admitted(const TaskProgram *p, uint32_t *at, uint32_t word) {
    return task_words_admitted(p, &at, &word, 1);
}

/* Two waits for one worker, then the end of its handle. The first result is
 * the result of the program, so nothing needs the second wait. */
static TaskProgram task_awaited_twice(XrLirType type, uint64_t input, uint64_t affinity) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType handle = test_task_type(m, type, 0);
    XrLirFunction worker = task_echo(m, "echo", type);
    XrLirFunction other = test_function(m, "other", NULL, 0, type);
    XrLirBlock body = task_entry(m, other);
    test_return(m, body, test_constant(m, body, type, 1));
    XrLirFunction root = task_function(m, "root", NULL, 0, type);
    XrLirBlock entry = task_entry(m, root), again = test_block(m, root, (XrLirType[]){type, handle}, 2);
    XrLirBlock last = test_block(m, root, (XrLirType[]){type, handle}, 2);
    XrLirValue argument = test_constant(m, entry, type, input);
    XrLirValue task = {0};
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_GO, .type=handle, .callee=worker,
        .operands=&argument, .operand_count=1, .bits=affinity}, &task));
    task_wait(m, entry, type, task, again, NULL);
    task_wait(m, again, type, task_block_value(m, again, 1), last, NULL);
    task = task_block_value(m, last, 1);
    task_effect(m, last, XR_LIR_VALUE_DROP, &task);
    test_return(m, last, task_block_value(m, again, 0));
    return task_program(m, root);
}

static void test_task_words(void) {
    TaskProgram p = task_awaited_twice(XR_LIR_I64, 42, 0);
    CHECK(task_program_run(&p) == 42);
    TaskAccess spawn = task_access(&p, XR_RBC_VALUE_TASK_SPAWN, 0);
    uint32_t *drop = task_word(&p, XR_RBC_OWNER_DROP, 0), *waits[2], *results[2];
    for (unsigned n = 0; n < 2; ++n) {
        waits[n] = task_access(&p, XR_RBC_VALUE_TASK_AWAIT, n).word;
        results[n] = task_access(&p, XR_RBC_VALUE_TASK_RESULT, n).word;
    }
    /* Without the second wait the program is the same. */
    uint32_t *second[] = {waits[1], results[1]};
    CHECK(task_words_admitted(&p, second, (uint32_t[]){TASK_NOTHING, TASK_NOTHING}, 2));
    CHECK(!task_word_admitted(&p, waits[1], TASK_NOTHING)); /* a result that no wait left */
    CHECK(!task_word_admitted(&p, results[1], TASK_NOTHING)); /* and one that nothing takes */
    CHECK(!task_word_admitted(&p, results[1], *waits[1]));
    CHECK(!task_word_admitted(&p, results[0], *drop)); /* a use of a result that nothing took */
    XrRbcValueAccess saved = *spawn.access;
    spawn.access->index = (uint32_t)p.module->function_count;
    CHECK(task_program_admitted(&p) == XR_RBC_INVALID);
    *spawn.access = saved;
    for (uint32_t f = 0; f < p.module->function_count; ++f) {
        if (f == saved.index) continue;
        spawn.access->index = f; /* no other function takes this argument and gives this result */
        CHECK(task_program_admitted(&p) == XR_RBC_INVALID);
    }
    *spawn.access = saved;
    CHECK(task_program_admitted(&p) == XR_RBC_OK && task_program_run(&p) == 42);
    /* The place of the handle is empty where its spawn did not run. */
    *spawn.word = TASK_NOTHING;
    CHECK(task_program_admitted(&p) == XR_RBC_OK);
    VM_FATAL(task_program_run(&p), VM_VALUE_FAILURE(1, "unknown source"));
    task_program_free(&p);
}

static void test_bool_task_words(void) {
    /* A task of the main thread always runs as an execution of its own. */
    TaskProgram p = task_awaited_twice(XR_LIR_I1, 1, XR_LIR_GO_MAIN);
    /* The input is loaded into the place that the spawn reads. */
    TaskAccess spawn = task_access(&p, XR_RBC_VALUE_TASK_SPAWN, 0);
    uint32_t *load = spawn.word;
    while (xr_rbc_word_op(*load) != XR_RBC_LOADI) --load;
    CHECK(*load >> 16 == 1 && task_program_run(&p) == 1);
    *load = (*load & 65535u);
    CHECK(task_program_run(&p) == 0);
    *load = (*load & 65535u) | (2u << 16);
    VM_FATAL(task_program_run(&p), VM_VALUE_FAILURE(1, "unknown source"));
    task_program_free(&p);
}

/* The handle states what its task delivers, and a wait follows that. */
static void test_task_row_words(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    enum { NUMBER, FLAG, KINDS };
    const XrLirType types[KINDS] = {XR_LIR_I64, XR_LIR_I1};
    XrLirType handles[KINDS];
    XrLirFunction workers[KINDS];
    for (unsigned n = 0; n < KINDS; ++n) {
        handles[n] = test_task_type(m, types[n], 0);
        workers[n] = task_echo(m, n ? "flag" : "number", types[n]);
    }
    XrLirFunction root = task_function(m, "root", NULL, 0, XR_LIR_I64);
    XrLirBlock entry = task_entry(m, root), next = test_block(m, root, (XrLirType[]){XR_LIR_I64, handles[NUMBER]}, 2);
    XrLirBlock last = test_block(m, root, (XrLirType[]){XR_LIR_I1, handles[FLAG]}, 2);
    XrLirBlock yes = test_block(m, root, NULL, 0), no = test_block(m, root, NULL, 0);
    XrLirValue seven = test_constant(m, entry, XR_LIR_I64, 7), one = test_constant(m, entry, XR_LIR_I1, 1);
    task_wait(m, entry, XR_LIR_I64, task_go(m, entry, (TaskWorker){workers[NUMBER], XR_LIR_GO_SYNC},
        handles[NUMBER], &seven, 1), next, NULL);
    XrLirValue number = task_block_value(m, next, 1);
    task_effect(m, next, XR_LIR_VALUE_DROP, &number);
    task_wait(m, next, XR_LIR_I1, task_go(m, next, (TaskWorker){workers[FLAG], XR_LIR_GO_SYNC},
        handles[FLAG], &one, 1), last, NULL);
    XrLirValue flag = task_block_value(m, last, 1), said = task_block_value(m, last, 0);
    task_effect(m, last, XR_LIR_VALUE_DROP, &flag);
    OK(xr_lir_set_terminator(m, last, &(XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&said,
        .operand_count=1, .edges={{.target=yes}, {.target=no}}, .edge_count=2}));
    test_return(m, yes, task_block_value(m, next, 0));
    test_return(m, no, test_constant(m, no, XR_LIR_I64, 0));
    TaskProgram p = task_program(m, root);
    CHECK(task_program_run(&p) == 7);

    TaskAccess results[KINDS], spawns[KINDS];
    for (unsigned n = 0; n < KINDS; ++n) {
        results[n] = task_access(&p, XR_RBC_VALUE_TASK_RESULT, n);
        spawns[n] = task_access(&p, XR_RBC_VALUE_TASK_SPAWN, n);
    }
    uint32_t places[KINDS] = {results[NUMBER].access->result, results[FLAG].access->result};
    for (unsigned n = 0; n < KINDS; ++n) {
        results[n].access->result = places[!n]; /* the other kind of word */
        CHECK(task_program_admitted(&p) == XR_RBC_INVALID);
        results[n].access->result = places[n];
        uint32_t worker = spawns[n].access->index;
        spawns[n].access->index = spawns[!n].access->index; /* a handle of another result */
        CHECK(task_program_admitted(&p) == XR_RBC_INVALID);
        spawns[n].access->index = worker;
    }
    CHECK(task_program_admitted(&p) == XR_RBC_OK && task_program_run(&p) == 7);
    task_program_free(&p);
}

static void test_unit_task_words(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType handle = test_task_type(m, XR_LIR_UNIT, 0);
    XrLirFunction worker = test_function(m, "worker", NULL, 0, XR_LIR_UNIT);
    test_return(m, task_entry(m, worker), (XrLirValue){0});
    XrLirFunction root = task_function(m, "root", NULL, 0, XR_LIR_I64);
    XrLirBlock entry = task_entry(m, root), again = test_block(m, root, &handle, 1), last = test_block(m, root, &handle, 1);
    task_wait(m, entry, XR_LIR_UNIT, task_go(m, entry, (TaskWorker){worker, XR_LIR_GO_SYNC}, handle, NULL, 0), again, NULL);
    task_wait(m, again, XR_LIR_UNIT, task_block_value(m, again, 0), last, NULL);
    XrLirValue task = task_block_value(m, last, 0);
    task_effect(m, last, XR_LIR_VALUE_DROP, &task);
    test_return(m, last, test_constant(m, last, XR_LIR_I64, 5));
    TaskProgram p = task_program(m, root);
    CHECK(task_program_run(&p) == 5);
    task_program_free(&p);
}

/* A member joins its group in the word behind its spawn and nowhere else. */
static void test_task_member_words(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType handle = test_task_type(m, XR_LIR_I64, 0);
    XrLirFunction worker = task_echo(m, "echo", XR_LIR_I64), root = task_function(m, "root", NULL, 0, XR_LIR_I64);
    XrLirBlock entry = task_entry(m, root), joined = test_block(m, root, &handle, 1);
    XrLirBlock last = test_block(m, root, (XrLirType[]){XR_LIR_I64, handle}, 2);
    XrLirValue group = {0}, input = test_constant(m, entry, XR_LIR_I64, 42);
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SCOPE_BEGIN, .type=XR_LIR_TASK_GROUP}, &group));
    XrLirValue member = task_member(m, entry, group, (TaskWorker){worker, XR_LIR_GO_SYNC}, handle, input);
    task_effect(m, entry, XR_LIR_SCOPE_WAIT, &group);
    task_join(m, entry, group, 0, joined, &member);
    task_wait(m, joined, XR_LIR_I64, task_block_value(m, joined, 0), last, NULL);
    XrLirValue task = task_block_value(m, last, 1);
    task_effect(m, last, XR_LIR_VALUE_DROP, &task);
    test_return(m, last, task_block_value(m, last, 0));
    TaskProgram p = task_program(m, root);
    CHECK(task_program_run(&p) == 42);
    uint32_t *registered = task_word(&p, XR_RBC_SCOPE_MEMBER, 0), *wait = task_word(&p, XR_RBC_SCOPE_WAIT, 0);
    uint32_t *join = task_word(&p, XR_RBC_SCOPE_JOIN, 0);
    CHECK(task_words_admitted(&p, &wait, &(uint32_t){TASK_NOTHING}, 1)); /* the join waits too */
    CHECK(!task_word_admitted(&p, wait, *registered)); /* registering without a spawn */
    CHECK(!task_word_admitted(&p, wait, *join)); /* a second join */
    CHECK(!task_word_admitted(&p, join, TASK_NOTHING)); /* returning with a live group */
    CHECK(!task_words_admitted(&p, (uint32_t *[]){wait, join}, (uint32_t[]){*join, *wait}, 2));
    CHECK(!task_word_admitted(&p, task_word(&p, XR_RBC_SCOPE_BEGIN, 0), TASK_NOTHING));
    uint32_t back = 0;
    CHECK(xr_rbc_encode(&back, (XrRbcOperands){XR_RBC_JMP, 0, 0, 0, registered - (wait + 1)}));
    CHECK(!task_word_admitted(&p, wait, back)); /* reaching the registration past its spawn */
    CHECK(task_program_run(&p) == 42);
    task_program_free(&p);
}

/* One join closes a group on every path, whatever its members are. */
static void test_task_group_words(void) {
    uint32_t code[5];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_BITS};
    XrRbcFunction function = {.code=code, .code_count=5, .register_count=2, .register_kinds=kinds,
        .register_kind_count=2};
    const XrRbcModule module = {.functions=&function, .function_count=1};
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    immediate(code, 1, XR_RBC_LOADI, 1, 42);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    code[3] = TASK_NOTHING;
    emit(code, 4, XR_RBC_RET, 1, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    emit(code, 2, XR_RBC_SCOPE_WAIT, 0, 0, 0); /* a wait leaves the group to its join */
    emit(code, 3, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    code[3] = TASK_NOTHING;
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 3, XR_RBC_SCOPE_WAIT, 0, 0, 0); /* and a joined group has no wait */
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 3, XR_RBC_SCOPE_JOIN, 0, 0, 0); /* a second join */
    reject_prepare(&module, 0, NULL, 0);
    code[2] = XR_RBC_SCOPE_WAIT | (1u << 16); /* a wait has no option */
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    code[3] = TASK_NOTHING;
    function.parameter_count = 1;
    reject_prepare(&module, 0, &bits, 1); /* caller cannot forge a group capability */
    function.parameter_count = 0;

    /* An early exit joins too, after it cancelled the members. */
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 1, 0);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    code[2] = XR_RBC_SCOPE_JOIN | (3u << 16); /* an unknown kind of exit */
    reject_prepare(&module, 0, NULL, 0);
    function.may_cancel = true;
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, XR_RBC_EXIT_CANCELLED, 0); /* no cancellation is set aside */
    reject_prepare(&module, 0, NULL, 0);
    function.may_cancel = false; /* and here none can arrive */
    reject_prepare(&module, 0, NULL, 0);
    code[2] = XR_RBC_SCOPE_JOIN | (1u << 24);
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 1, 0);
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 1, 0); /* a member that fails leaves the others running */
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    code[0] = XR_RBC_SCOPE_BEGIN | (2u << 16); /* the only option of a group */
    reject_prepare(&module, 0, NULL, 0);
}

/* A scope inside a scope opens a group of its own. Each group has one join,
 * the inner one first. */
static void test_nested_task_group_words(void) {
    uint32_t code[6];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_TASK_GROUP, XR_RBC_BITS};
    XrRbcFunction function = {.code=code, .code_count=6, .register_count=3, .register_kinds=kinds,
        .register_kind_count=3};
    const XrRbcModule module = {.functions=&function, .function_count=1};
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 1, 0, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    immediate(code, 3, XR_RBC_LOADI, 2, 42);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 5, XR_RBC_RET, 2, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);

    emit(code, 4, XR_RBC_SCOPE_JOIN, 1, 0, 0); /* the inner group twice, the outer one never */
    reject_prepare(&module, 0, NULL, 0);
    code[4] = TASK_NOTHING; /* returning with a live outer group */
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 0, 0, 0); /* the outer group before the inner one */
    emit(code, 4, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_WAIT, 0, 0, 0); /* waiting for the group around the innermost */
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 2, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 0, 0, 0); /* opening over a live group */
    reject_prepare(&module, 0, NULL, 0);
}

static void test_loop_task_group_words(void) {
    uint32_t code[7];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_BITS};
    XrRbcFunction function = {.code=code, .code_count=7, .register_count=2, .register_kinds=kinds,
        .register_kind_count=2};
    const XrRbcModule module = {.functions=&function, .function_count=1};
    immediate(code, 0, XR_RBC_LOADI, 1, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    CHECK(xr_rbc_encode(code + 2, (XrRbcOperands){XR_RBC_ADDI, 1, 1, 0, 1}));
    immediate(code, 3, XR_RBC_LTI, 1, 3);
    CHECK(xr_rbc_jump(code + 4, 4, 2, 7));
    emit(code, 5, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 6, XR_RBC_RET, 1, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 3);

    CHECK(xr_rbc_jump(code + 4, 4, 1, 7)); /* A backedge cannot overwrite its still-live group. */
    reject_prepare(&module, 0, NULL, 0);
    CHECK(xr_rbc_jump(code + 4, 4, 6, 7)); /* One branch would return without joining. */
    reject_prepare(&module, 0, NULL, 0);
}

/* A mask nests: each one remembers what was there before it. */
static void test_cancel_mask_words(void) {
    uint32_t code[5];
    const XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_BITS, XR_RBC_TASK_GROUP};
    XrRbcFunction function = {.code=code, .code_count=5, .register_count=3, .register_kinds=kinds,
        .register_kind_count=3, .may_cancel=true};
    XrRbcModule module = {.functions=&function, .function_count=1};
    emit(code, 0, XR_RBC_CANCEL_MASK, 0, 0, 0);
    emit(code, 1, XR_RBC_CANCEL_MASK, 1, 0, 0);
    emit(code, 2, XR_RBC_CANCEL_UNMASK, 1, 0, 0);
    emit(code, 3, XR_RBC_CANCEL_UNMASK, 0, 0, 0);
    uint64_t bits = 9;
    for (uint32_t mask = 0; mask < 2; ++mask) {
        emit(code, 4, XR_RBC_RET, mask, 0, 0);
        CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == mask);
    }
    function.may_cancel = false;
    reject_prepare(&module, 0, NULL, 0);
    function.may_cancel = true;
    for (uint32_t op = XR_RBC_CANCEL_MASK; op <= XR_RBC_CANCEL_UNMASK; ++op) {
        emit(code, 0, op, 2, 0, 0); /* a group is not a mask */
        reject_prepare(&module, 0, NULL, 0);
    }
}

/* A function that waits for a task it cancelled itself. The wait ends as
 * cancelled whether that task ever ran or not, so nothing here depends on
 * time. The landing joins the group of the function, then runs a cleanup that
 * is cancelled the same way, and the next one behind it. */
static TaskProgram task_cancelled_wait(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType handle = test_task_type(m, XR_LIR_I64, 0), number = XR_LIR_I64;
    const XrLirType received[] = {XR_LIR_I64, handle}, ended[] = {XR_LIR_U8, handle};
    XrLirFunction leaf = task_echo(m, "leaf", XR_LIR_I64);
    /* The worker waits for one short task after another until it is cancelled. */
    XrLirFunction worker = task_function(m, "worker", &number, 1, XR_LIR_I64);
    XrLirBlock entry = task_entry(m, worker), turn = test_block(m, worker, NULL, 0);
    XrLirBlock next = test_block(m, worker, received, 2), landing = test_block(m, worker, ended, 2);
    XrLirValue input = {0};
    OK(xr_lir_function_parameter(m, worker, 0, &input));
    test_branch(m, entry, turn, NULL, 0);
    task_wait(m, turn, XR_LIR_I64, task_go(m, turn, (TaskWorker){leaf, XR_LIR_GO_SYNC}, handle, &input, 1), next, &landing);
    XrLirValue task = task_block_value(m, next, 1);
    task_effect(m, next, XR_LIR_VALUE_DROP, &task);
    test_branch(m, next, turn, NULL, 0);
    task = task_block_value(m, landing, 1);
    task_effect(m, landing, XR_LIR_VALUE_DROP, &task);
    XrLirValue status = task_block_value(m, landing, 0);
    OK(xr_lir_set_terminator(m, landing, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
        .operands=&status, .operand_count=1}));

    XrLirFunction root = task_function(m, "root", NULL, 0, XR_LIR_I64);
    entry = task_entry(m, root);
    next = test_block(m, root, received, 2);
    landing = test_block(m, root, ended, 2);
    XrLirBlock done = test_block(m, root, &handle, 1), cleanup = test_block(m, root, &handle, 1);
    XrLirBlock rest = test_block(m, root, received, 2), aborted = test_block(m, root, ended, 2);
    XrLirBlock behind = test_block(m, root, &handle, 1);
    XrLirValue group = {0};
    input = test_constant(m, entry, XR_LIR_I64, 30000);
    const TaskWorker waiting = {worker, XR_LIR_GO_MAY_SUSPEND};
    task = task_go(m, entry, waiting, handle, &input, 1);
    task_effect(m, entry, XR_LIR_TASK_CANCEL, &task);
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SCOPE_BEGIN, .type=XR_LIR_TASK_GROUP}, &group));
    XrLirValue member = task_member(m, entry, group, waiting, handle, input);
    task_effect(m, entry, XR_LIR_VALUE_DROP, &member);
    task_wait(m, entry, XR_LIR_I64, task, next, &landing);

    XrLirValue value = task_block_value(m, next, 0), kept = task_block_value(m, next, 1);
    test_print(m, next, value); /* Never: the wait does not end this way. */
    test_print(m, next, value);
    task_join(m, next, group, 0, done, &kept);
    kept = task_block_value(m, done, 0);
    task_effect(m, done, XR_LIR_VALUE_DROP, &kept);
    test_return(m, done, value);

    task_effect(m, landing, XR_LIR_UNWIND_BEGIN, NULL);
    kept = task_block_value(m, landing, 1);
    task_join(m, landing, group, XR_LIR_AWAIT_CANCELLED, cleanup, &kept);
    task_wait(m, cleanup, XR_LIR_I64, task_block_value(m, cleanup, 0), rest, &aborted);
    test_print(m, rest, task_block_value(m, rest, 0)); /* Never: the rest of the first cleanup. */
    kept = task_block_value(m, rest, 1);
    test_branch(m, rest, behind, &kept, 1);
    task_effect(m, aborted, XR_LIR_UNWIND_CONTINUE, NULL);
    kept = task_block_value(m, aborted, 1);
    test_branch(m, aborted, behind, &kept, 1);
    test_print(m, behind, test_constant(m, behind, XR_LIR_I64, 7));
    task_effect(m, behind, XR_LIR_UNWIND_END, NULL);
    kept = task_block_value(m, behind, 0);
    task_effect(m, behind, XR_LIR_VALUE_DROP, &kept);
    status = task_block_value(m, landing, 0);
    OK(xr_lir_set_terminator(m, behind, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
        .operands=&status, .operand_count=1}));
    return task_program(m, root);
}

static void count_line(void *context, bool acquire) {
    *(unsigned *)context += acquire;
}

/* Runs the program, which ends as cancelled, and returns how many lines it wrote. */
static unsigned cancelled_wait_lines(const TaskProgram *p) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(p->program, NULL, 0, &execution) == XR_RBC_OK);
    unsigned lines = 0;
    xrt_stdout_set_guard(count_line, &lines);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    xrt_stdout_set_guard(NULL, NULL);
    XrXirValueStatus fault = XR_XIR_VALUE_OK;
    uint32_t source = 0;
    const XrtLocationOwner *owner = NULL;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_VALUE_FAILURE &&
        xr_rbc_outcome_value_failure(outcome, &fault, &source, &owner) && fault == XR_XIR_VALUE_CANCELLED);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    return lines;
}

static void test_cancelled_wait_words(void) {
    TaskProgram p = task_cancelled_wait();
    for (unsigned turn = 0; turn < 4; ++turn) CHECK(cancelled_wait_lines(&p) == 1);

    /* The program has these words once each, except the prints and the joins. */
    uint32_t *begin = task_word(&p, XR_RBC_UNWIND_BEGIN, 0), *resume = task_word(&p, XR_RBC_UNWIND_CONTINUE, 0);
    uint32_t *end = task_word(&p, XR_RBC_UNWIND_END, 0), *normal = NULL, *cancelled = NULL;
    for (unsigned n = 0; n < 2; ++n) {
        uint32_t *join = task_word(&p, XR_RBC_SCOPE_JOIN, n);
        *(((*join >> 16) & 255u) == XR_RBC_EXIT_CANCELLED ? &cancelled : &normal) = join;
    }
    CHECK(normal && cancelled && ((*normal >> 16) & 255u) == XR_RBC_EXIT_NORMAL);
    CHECK(xr_rbc_word_op(normal[-1]) == XR_RBC_PRINT && xr_rbc_word_op(normal[-2]) == XR_RBC_PRINT);
    CHECK(xr_rbc_word_op(end[-1]) == XR_RBC_PRINT);
    uint32_t *const prints[] = {normal - 2, normal - 1, end - 1};
    CHECK(task_words_admitted(&p, prints, (uint32_t[]){TASK_NOTHING, TASK_NOTHING, TASK_NOTHING}, 3));

    const struct { uint32_t *at, word; } refused[] = {
        {begin, TASK_NOTHING}, /* a cancelled join, and an end, with no cancellation set aside */
        {end, TASK_NOTHING}, /* leaving with one set aside */
        {end - 1, XR_RBC_UNWIND_END}, /* ending it twice */
        {normal - 1, XR_RBC_UNWIND_END}, /* ending one on the path that was not cancelled */
        {normal - 1, XR_RBC_UNWIND_CONTINUE},
        {resume, XR_RBC_UNWIND_BEGIN}, /* two depths meet behind the first cleanup */
        {resume, XR_RBC_UNWIND_END},
        {cancelled, TASK_NOTHING}, /* the group is still open */
    };
    for (size_t n = 0; n < sizeof(refused) / sizeof(refused[0]); ++n)
        CHECK(!task_word_admitted(&p, refused[n].at, refused[n].word));
    /* A join cannot be cancelled, so it has no landing, whether that landing
     * would find the group open or already joined. */
    uint32_t landed = 0;
    CHECK(xr_rbc_encode(&landed, (XrRbcOperands){XR_RBC_JMP, 0, 0, 0, begin - normal}));
    CHECK(!task_words_admitted(&p, prints, (uint32_t[]){XR_RBC_CANCEL_MARK, landed}, 2));
    CHECK(!task_words_admitted(&p, (uint32_t *[]){normal - 2, normal - 1, cancelled},
        (uint32_t[]){XR_RBC_CANCEL_MARK, landed, TASK_NOTHING}, 3));
    /* The group ends before the cancellation it was open under. */
    CHECK(!task_words_admitted(&p, (uint32_t *[]){cancelled, end}, (uint32_t[]){*end, *cancelled}, 2));
    CHECK(cancelled_wait_lines(&p) == 1);
    task_program_free(&p);

    /* The same rules hold where the function owns nothing at all. */
    for (uint32_t op = XR_RBC_UNWIND_BEGIN; op <= XR_RBC_UNWIND_END; ++op) {
        uint32_t code[2];
        emit(code, 0, op, 0, 0, 0);
        emit(code, 1, XR_RBC_RET0, 0, 0, 0);
        XrRbcFunction plain = {.code=code, .code_count=2, .register_count=1, .unit_result=true, .may_cancel=true};
        XrRbcModule module = {.functions=&plain, .function_count=1};
        reject_prepare(&module, 0, NULL, 0);
        code[0] = TASK_NOTHING;
        uint64_t bits = 0;
        CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK);
    }

    /* A mark opens an edit or ends one. */
    for (uint32_t open = 0; open < 3; ++open) {
        uint32_t code[2];
        code[0] = XR_RBC_EDIT_MARK | (open << 8);
        emit(code, 1, XR_RBC_RET0, 0, 0, 0);
        XrRbcFunction plain = {.code=code, .code_count=2, .register_count=1, .unit_result=true};
        XrRbcModule module = {.functions=&plain, .function_count=1};
        uint64_t bits = 0;
        if (open > 1) reject_prepare(&module, 0, NULL, 0);
        else CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK);
    }
}

static void test_worker_wait_chain(void) {
    /* Each worker waits for the next one, then awaits the same result again.
     * Only the leaf is ready to return when the runnable queue first drains. */
    enum { depth = 64 };
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType handle = test_task_type(m, XR_LIR_I64, 0), number = XR_LIR_I64;
    const XrLirType received[] = {XR_LIR_I64, handle};
    TaskWorker next = {task_echo(m, "leaf", XR_LIR_I64), XR_LIR_GO_SYNC};
    for (uint32_t n = 1; n < depth; ++n) {
        char name[16];
        snprintf(name, sizeof(name), "link%u", n);
        XrLirFunction link = task_function(m, name, &number, 1, XR_LIR_I64);
        XrLirBlock entry = task_entry(m, link), again = test_block(m, link, received, 2);
        XrLirBlock last = test_block(m, link, received, 2);
        XrLirValue argument = {0};
        OK(xr_lir_function_parameter(m, link, 0, &argument));
        task_wait(m, entry, XR_LIR_I64, task_go(m, entry, next, handle, &argument, 1), again, NULL);
        task_wait(m, again, XR_LIR_I64, task_block_value(m, again, 1), last, NULL);
        XrLirValue task = task_block_value(m, last, 1);
        task_effect(m, last, XR_LIR_VALUE_DROP, &task);
        test_return(m, last, test_binary(m, last, XR_LIR_ADD, argument, task_block_value(m, last, 0), XR_LIR_PREDICATE_NONE));
        next = (TaskWorker){link, XR_LIR_GO_MAY_SUSPEND};
    }
    XrLirFunction root = task_function(m, "root", NULL, 0, XR_LIR_I64);
    XrLirBlock entry = task_entry(m, root);
    test_return(m, entry, test_call(m, entry, next.function, test_constant(m, entry, XR_LIR_I64, 1)));
    TaskProgram p = task_program(m, root);
    CHECK(task_program_run(&p) == depth);
    task_program_free(&p);
}

#endif // REGISTER_VM_TASK_CASES_H
