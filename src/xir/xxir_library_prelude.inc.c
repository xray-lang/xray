/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* Fixed canonical inventory after complete Checked and construction verification.
 * Native descriptor proof remains the existing common nominal verifier. */
#ifndef XXIR_LIBRARY_PRELUDE_INC
#define XXIR_LIBRARY_PRELUDE_INC
#include "xxir_library_governed.inc.c"
#include "xxir_prelude_source_internal.h"
#include "../types/xty_interface.h"
#include "xxir_implementation.h"
#include "xxir_stringable_internal.h"
#include "xxir_task_local_type.h"
#include "xxir_task_failures.h"
#include "xxir_test_failure.h"
static XrXirStatus library_prelude_literal(
    XrXirLiteral actual,const char *expected,bool *equal) {
    size_t length=0;
    while (true) {

        if (!expected[length]) break;
        if (length==SIZE_MAX-1) return XR_XIR_BUDGET;
        ++length;
    }

    *equal=actual.length==length && !memcmp(actual.bytes,expected,length); return XR_XIR_OK;
}
static XrXirStatus library_range_record(const XrXirNominalDeclaration *record) {
    if(record->kind!=XR_XIR_NOMINAL_CLASS || record->exported!=1 || record->parent || record->parameter_count ||
        record->variant_count || record->flags || record->native.native_id || record->field_count!=4 || !record->fields)
        return XR_XIR_BAD_STRUCTURE;
    const char *names[]={"start","end","_step","_inclusive"};
    for(uint32_t f=0;f<4;++f) {
        bool equal=false;XrXirStatus status=library_prelude_literal(record->fields[f].name,names[f],&equal);
        if(status!=XR_XIR_OK) return status;
        if(!equal || record->fields[f].flags!=(uint32_t)(f<2?0:XR_XIR_FIELD_PRIVATE) ||
            record->fields[f].type!=(f==3?XR_XIR_BOOL:XR_XIR_I64)) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
/* Cold prelude reception checks the complete ordinary definition, including
 * data flow and branches. A type name or input hash cannot replace that body. */
static const XrXirInstruction library_range_init_ops[]={
    {XR_XIR_LOCAL_UNINIT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LOCAL_UNINIT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LOCAL_UNINIT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LOCAL_UNINIT,XR_XIR_BOOL,{0,0},{0,0},1,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{3,0},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{4,1},{0,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{5,9},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{6,2},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{3,0},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{4,0},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{5,0},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_BOOL,{6,0},{0,0},0,{0}},
    {XR_XIR_CLASS_NEW,XR_XIR_UNIT,{0,4},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{16,0},{0,0},0,{0}},
};
static const XrXirBlock library_range_init_blocks[]={
    {.count=15},
};
static const XrXirInstruction library_range_count_ops[]={
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{1,2},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{3,0},{1,2},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{5,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{3,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},INT64_MAX,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_I64,{9,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{11,12},{0,0},0,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_BOOL,{13,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{13,0},{4,5},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_GE_INT,XR_XIR_BOOL,{16,17},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{14,18},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{5,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_BOOL,{14,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{21,0},{6,10},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ADD_INT,XR_XIR_I64,{23,24},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_SUB_INT,XR_XIR_I64,{26,25},{0,0},XR_XIR_WRITTEN_NEGATION,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_SUB_INT,XR_XIR_I64,{8,27},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_GE_INT,XR_XIR_BOOL,{28,29},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{30,0},{7,8},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{8,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{9,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ADD_INT,XR_XIR_I64,{34,27},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ADD_INT,XR_XIR_I64,{35,36},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{10,37},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{11,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_SUB_INT,XR_XIR_I64,{40,41},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{10,42},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{11,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_BOOL,{0,0},{0,0},3,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_BOOL,{45,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{45,0},{12,13},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{10,0},{0,0},0,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{48,8},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{46,49},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{13,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_BOOL,{46,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{52,0},{14,15},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{10,0},{0,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ADD_INT,XR_XIR_I64,{54,55},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{56,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{16,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{10,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{59,0},{0,0},0,{0}},
};
static const XrXirBlock library_range_count_blocks[]={
    {.count=4},
    {.first=4,.count=2},
    {.first=6,.count=1},
    {.first=7,.count=8},
    {.first=15,.count=5},
    {.first=20,.count=2},
    {.first=22,.count=9},
    {.first=31,.count=1},
    {.first=32,.count=1},
    {.first=33,.count=6},
    {.first=39,.count=5},
    {.first=44,.count=3},
    {.first=47,.count=4},
    {.first=51,.count=2},
    {.first=53,.count=4},
    {.first=57,.count=1},
    {.first=58,.count=2},
};

static const XrXirInstruction library_range_contains_ops[]={
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{1,2},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{3,0},{1,2},0,{0}},
    {XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{5,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{3,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_BOOL,{0,0},{0,0},3,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{8,0},{4,5},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LE_INT,XR_XIR_BOOL,{1,10},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{11,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{6,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{1,14},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{15,0},{0,0},0,{0}},
};
static const XrXirBlock library_range_contains_blocks[]={
    {.count=3},
    {.first=3,.count=2},
    {.first=5,.count=1},
    {.first=6,.count=2},
    {.first=8,.count=3},
    {.first=11,.count=1},
    {.first=12,.count=3},
};
static const XrXirInstruction library_range_array_ops[]={
    {XR_XIR_ARRAY_NEW,XR_XIR_UNIT,{0,0},{0,0},0,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_UNIT,{1,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_I64,{3,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{1,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{4,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LT_INT,XR_XIR_BOOL,{6,7},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{8,0},{2,3},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{4,0},{0,0},0,{0}},
    {XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,{2,10},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{4,0},{0,0},0,{0}},
    {XR_XIR_CONST_INT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ADD_INT,XR_XIR_I64,{12,13},{0,0},XR_XIR_WRITTEN_OPERATOR,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{4,14},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{1,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_BOOL,{0,0},{0,0},3,{0}},
    {XR_XIR_LOCAL_NEW,XR_XIR_BOOL,{17,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{17,0},{4,5},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_LE_INT,XR_XIR_BOOL,{20,21},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{18,22},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{5,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_BOOL,{18,0},{0,0},0,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{25,0},{6,7},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,{2,27},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{8,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{8,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_UNIT,{2,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{2,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{31,0},{0,0},0,{0}},
};
static const XrXirBlock library_range_array_blocks[]={
    {.count=5},
    {.first=5,.count=4},
    {.first=9,.count=7},
    {.first=16,.count=3},
    {.first=19,.count=5},
    {.first=24,.count=2},
    {.first=26,.count=3},
    {.first=29,.count=1},
    {.first=30,.count=3},
};
static const XrXirInstruction library_range_string_ops[]={
    {XR_XIR_CLASS_GET,XR_XIR_BOOL,{0,0},{0,0},3,{0}},
    {XR_XIR_BRANCH,XR_XIR_UNIT,{1,0},{1,2},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_TO_STRING,XR_XIR_STRING,{3,0},{0,0},0,{0}},
    {XR_XIR_CONST_STRING,XR_XIR_STRING,{0,0},{0,0},0,{0}},
    {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{4,5},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{4,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_TO_STRING,XR_XIR_STRING,{8,0},{0,0},0,{0}},
    {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{6,9},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{9,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{6,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{10,0},{0,0},0,{0}},
    {XR_XIR_JUMP,XR_XIR_UNIT,{0,0},{3,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},0,{0}},
    {XR_XIR_TO_STRING,XR_XIR_STRING,{15,0},{0,0},0,{0}},
    {XR_XIR_CONST_STRING,XR_XIR_STRING,{0,0},{0,0},0,{0}},
    {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{16,17},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{16,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_TO_STRING,XR_XIR_STRING,{20,0},{0,0},0,{0}},
    {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{18,21},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{21,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{18,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{22,0},{0,0},0,{0}},
};
static const XrXirBlock library_range_string_blocks[]={
    {.count=2},
    {.first=2,.count=11},
    {.first=13,.count=1},
    {.first=14,.count=11},
};

static const XrXirInstruction library_task_local_init_ops[]={
    {XR_XIR_LOCAL_NEW,XR_XIR_TYPE_PARAMETER_BASE,{0,0},{0,0},0,{0}},
    {XR_XIR_LOCAL_UNINIT,XR_XIR_TYPE_PARAMETER_BASE,{0,0},{0,0},1,{0}},
    {XR_XIR_PLACE_TAKE,XR_XIR_TYPE_PARAMETER_BASE,{1,0},{0,0},0,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{2,3},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{3,0},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_TYPE_PARAMETER_BASE,{2,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{2,0},{0,0},0,{0}},
    {XR_XIR_CLASS_NEW,XR_XIR_UNIT,{0,1},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{6,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{8,0},{0,0},0,{0}},
};
static const XrXirBlock library_task_local_init_blocks[]={{.count=10}};
static const XrXirInstruction library_task_local_get_ops[]={
    {XR_XIR_TASK_LOCAL_LOOKUP,XR_XIR_UNIT,{0,0},{0,0},0,{0}},
    {XR_XIR_CLASS_GET,XR_XIR_TYPE_PARAMETER_BASE,{1,0},{0,0},0,{0}},
    {XR_XIR_COPY,XR_XIR_TYPE_PARAMETER_BASE,{2,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{2,0},{0,0},0,{0}},
    {XR_XIR_RELEASE,XR_XIR_UNIT,{1,0},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{3,0},{0,0},0,{0}},
};
static const XrXirBlock library_task_local_get_blocks[]={{.count=6}};
static XrXirStatus library_prelude_body(const XrXirFunction *body,XrXirType owner,const XrXirInstruction *expected,uint32_t count,
    const XrXirBlock *blocks,uint32_t block_count,uint32_t first_operand,uint32_t operand_count) {
    if(body->instruction_count!=count || !body->instructions || body->block_count!=block_count ||
        !body->blocks || body->operand_count!=operand_count || (operand_count && !body->operands))
        return XR_XIR_BAD_STRUCTURE;
    for(uint32_t b=0;b<block_count;++b) {

        const XrXirBlock *actual=&body->blocks[b];
        if(actual->first!=blocks[b].first || actual->count!=blocks[b].count || actual->unwind)
            return XR_XIR_BAD_STRUCTURE;
    }
    for(uint32_t i=0;i<count;++i) {

        const XrXirInstruction *a=&body->instructions[i],*e=&expected[i];
        bool type=a->type==e->type;
        if(e->op==XR_XIR_CLASS_NEW || e->op==XR_XIR_TASK_LOCAL_LOOKUP) type=a->type==owner;
        if(a->op!=e->op || !type || a->args[0]!=e->args[0] || a->args[1]!=e->args[1] ||
            a->targets[0]!=e->targets[0] || a->targets[1]!=e->targets[1] || a->immediate!=e->immediate ||
            a->type_arguments[0] || a->type_arguments[1]) return XR_XIR_BAD_STRUCTURE;
    }
    for(uint32_t o=0;o<body->operand_count;++o) {

        if(body->operands[o]!=first_operand+o) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
typedef enum LibraryRangeRole {
    LIBRARY_RANGE_INIT = 1u,
    LIBRARY_RANGE_COUNT = 2u,
    LIBRARY_RANGE_CONTAINS = 4u,
    LIBRARY_RANGE_ARRAY = 8u,
    LIBRARY_RANGE_TEXT = 16u,
    LIBRARY_RANGE_ROLES = LIBRARY_RANGE_INIT | LIBRARY_RANGE_COUNT | LIBRARY_RANGE_CONTAINS |
        LIBRARY_RANGE_ARRAY | LIBRARY_RANGE_TEXT
} LibraryRangeRole;

static XrXirStatus library_range_array_body(
    const XrXirModule *module, const XrXirFunction *body, XrXirType owner) {
    XrXirInstruction expected[sizeof(library_range_array_ops) / sizeof(*library_range_array_ops)];
    if (body->instruction_count != sizeof(expected) / sizeof(*expected) || !body->instructions ||
        xr_xir_array_element(module->types, body->result) != XR_XIR_I64) return XR_XIR_BAD_STRUCTURE;
    memcpy(expected, library_range_array_ops, sizeof(expected));
    /* Packet type ordinals are local to the graph even for these fixed types. */
    expected[0].type = expected[1].type = expected[30].type = body->result;
    return library_prelude_body(body, owner, expected, sizeof(expected) / sizeof(*expected),
        library_range_array_blocks, sizeof(library_range_array_blocks) / sizeof(*library_range_array_blocks), 0, 0);
}

static XrXirStatus library_range_text_body(
    const XrXirModule *module, const XrXirFunction *body, XrXirType owner) {
    XrXirInstruction expected[sizeof(library_range_string_ops) / sizeof(*library_range_string_ops)];
    if (body->instruction_count != sizeof(expected) / sizeof(*expected) || !body->instructions ||
        !module->declarations->literals) return XR_XIR_BAD_STRUCTURE;
    memcpy(expected, library_range_string_ops, sizeof(expected));
    const struct { uint32_t instruction; const char *text; } separators[] = {{4, "..="}, {16, ".."}};
    for (size_t s = 0; s < sizeof(separators) / sizeof(*separators); ++s) {
        uint32_t i = separators[s].instruction;
        int64_t literal = body->instructions[i].immediate;
        if (literal < 0 || (uint64_t)literal >= module->declarations->literal_count)
            return XR_XIR_BAD_STRUCTURE;
        bool matches = false;
        XrXirStatus status = library_prelude_literal(module->declarations->literals[literal], separators[s].text, &matches);
        if (status != XR_XIR_OK) return status;
        if (!matches) return XR_XIR_BAD_STRUCTURE;
        expected[i].immediate = literal;
    }
    return library_prelude_body(body, owner, expected, sizeof(expected) / sizeof(*expected),
        library_range_string_blocks, sizeof(library_range_string_blocks) / sizeof(*library_range_string_blocks), 0, 0);
}

static XrXirStatus library_range_role(const XrXirFunction *body, LibraryRangeRole *selected) {
    static const struct { const char *name; LibraryRangeRole role; } methods[] = {
        {"init", LIBRARY_RANGE_INIT}, {"count", LIBRARY_RANGE_COUNT}, {"contains", LIBRARY_RANGE_CONTAINS},
        {"toArray", LIBRARY_RANGE_ARRAY}, {"toString", LIBRARY_RANGE_TEXT},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        bool same = false;
        XrXirStatus status = library_prelude_literal((XrXirLiteral){body->name, body->name_length}, methods[i].name, &same);
        if (status != XR_XIR_OK) return status;
        if (same) {
            *selected = methods[i].role;
            return XR_XIR_OK;
        }
    }
    return XR_XIR_BAD_STRUCTURE;
}

static XrXirStatus library_range_function(const XrXirModule *module,
    uint32_t function,uint32_t declaration,uint32_t *seen) {
    const XrXirFunctionIdentity *identity=&module->declarations->functions[function];
    const XrXirFunction *body=&module->functions[function];
    const XrXirGeneric *generic = module->generics ? &module->generics[function] : NULL;
    LibraryRangeRole role = 0;
    XrXirStatus status = library_range_role(body, &role);
    if (status != XR_XIR_OK) return status;
    bool init = role == LIBRARY_RANGE_INIT;
    uint32_t parameters = init ? 3u : role == LIBRARY_RANGE_CONTAINS ? 2u : 1u;
    if((*seen&role) || identity->nominal_owner!=declaration+1 ||
        identity->exported!=1 || identity->member_access ||
        identity->method_kind!=(uint32_t)(init?XR_XIR_CONSTRUCTOR:XR_XIR_READ_METHOD) ||
        identity->promises!=(init?XR_XIR_FUNCTION_NO_SUSPEND:0u) || 
        identity->test_role || identity->test_timeout_milliseconds || identity->test_panic_code || identity->capture_owner ||
        identity->capture_count || identity->native_callable || body->error_type!=XR_XIR_NEVER ||
        body->consume_parameter_count || body->escaping_parameter_count ||
        (generic && (generic->parameter_count || generic->argument_count)) ||
        body->parameter_count!=parameters || !body->parameters) return XR_XIR_BAD_STRUCTURE;
    XrXirType owner_type=init?body->result:body->parameters[0];
    const XrXirTypeNode *owner=xr_xir_type_node(module->types,owner_type);
    if(!owner || owner->kind!=XR_XIR_TYPE_NOMINAL || owner->parameter_span ||
        owner->nominal.declaration!=declaration || owner->nominal.argument_count || owner->nominal.field_count!=4)
        return XR_XIR_BAD_STRUCTURE;
    switch (role) {
    case LIBRARY_RANGE_INIT:
        if (body->parameters[0] != XR_XIR_I64 || body->parameters[1] != XR_XIR_I64 || body->parameters[2] != XR_XIR_BOOL)
            return XR_XIR_BAD_STRUCTURE;
        status=library_prelude_body(body,owner_type,library_range_init_ops,
            sizeof(library_range_init_ops)/sizeof(*library_range_init_ops),library_range_init_blocks,1,12,4);
        break;
    case LIBRARY_RANGE_COUNT:
        if (body->result != XR_XIR_I64) return XR_XIR_BAD_STRUCTURE;
        status=library_prelude_body(body,owner_type,library_range_count_ops,
            sizeof(library_range_count_ops)/sizeof(*library_range_count_ops),library_range_count_blocks,
            sizeof(library_range_count_blocks)/sizeof(*library_range_count_blocks),0,0);
        break;
    case LIBRARY_RANGE_CONTAINS:
        if (body->result != XR_XIR_BOOL || body->parameters[1] != XR_XIR_I64) return XR_XIR_BAD_STRUCTURE;
        status = library_prelude_body(body, owner_type, library_range_contains_ops,
            sizeof(library_range_contains_ops) / sizeof(*library_range_contains_ops), library_range_contains_blocks,
            sizeof(library_range_contains_blocks) / sizeof(*library_range_contains_blocks), 0, 0);
        break;
    case LIBRARY_RANGE_ARRAY:
        status = library_range_array_body(module, body, owner_type);
        break;
    case LIBRARY_RANGE_TEXT:
        if (body->result != XR_XIR_STRING) return XR_XIR_BAD_STRUCTURE;
        status = library_range_text_body(module, body, owner_type);
        break;
    default:
        return XR_XIR_BAD_STRUCTURE;
    }
    if(status==XR_XIR_OK) *seen|=role;
    return status;
}

static XrXirStatus xir_library_range_text_verify(const XrXirModule *module, uint32_t function) {
    if (!module || !module->declarations || !module->declarations->functions ||
        !module->declarations->modules || !module->functions || function >= module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    const XrXirNominalTable *nominals = module->types ? module->types->nominals : NULL;
    if (!identity->nominal_owner || identity->module >= module->declarations->module_count ||
        !nominals || !nominals->declarations || identity->nominal_owner > nominals->count)
        return XR_XIR_BAD_TYPE;
    uint32_t declaration = identity->nominal_owner - 1;
    const XrXirNominalDeclaration *record = &nominals->declarations[declaration];
    const XrXirSourceModule *scope = &module->declarations->modules[identity->module];
    bool canonical = false, owner = false, range = false;
    XrXirStatus status = library_prelude_literal((XrXirLiteral){scope->name, scope->name_length}, XIR_PRELUDE_CANONICAL, &canonical);
    if (status == XR_XIR_OK) status = library_prelude_literal(record->module, XIR_PRELUDE_CANONICAL, &owner);
    if (status == XR_XIR_OK) status = library_prelude_literal(record->name, "Range", &range);
    if (status != XR_XIR_OK) return status;
    if (!canonical || !owner || !range || scope->lexical_scope || scope->storage != XR_XIR_MODULE_FRESH_STORAGE)
        return XR_XIR_BAD_TYPE;
    LibraryRangeRole role = 0;
    status = library_range_role(&module->functions[function], &role);
    if (status != XR_XIR_OK) return status;
    if (role != LIBRARY_RANGE_TEXT) return XR_XIR_BAD_TYPE;
    status = library_range_record(record);
    uint32_t seen = 0;
    return status == XR_XIR_OK ? library_range_function(module, function, declaration, &seen) : status;
}
static XrXirStatus library_task_local_record(const XrXirNominalDeclaration *record) {
    if(record->kind!=XR_XIR_NOMINAL_CLASS || record->exported!=1 || record->native.native_id ||
        record->flags!=(XR_XIR_NOMINAL_FINAL|XR_XIR_NOMINAL_SENDABLE) || record->parent ||
        record->parameter_count!=1 || !record->constraints ||
        record->constraints[0].markers!=(XR_XIR_CONSTRAINT_SENDABLE|XR_XIR_CONSTRAINT_COPYABLE) || record->constraints[0].interface_count ||
        record->variant_count || record->field_count!=1 || !record->fields ||
        record->fields[0].type!=XR_XIR_TYPE_PARAMETER_BASE || record->fields[0].flags!=XR_XIR_FIELD_PRIVATE)
        return XR_XIR_BAD_STRUCTURE;
    bool named=false;
    XrXirStatus status=library_prelude_literal(record->fields[0].name,"_default",&named);
    return status==XR_XIR_OK && !named?XR_XIR_BAD_STRUCTURE:status;
}
static XrXirStatus library_task_local_method(const XrXirModule *module,uint32_t function,uint32_t declaration,uint32_t *seen) {
    const XrXirFunctionIdentity *id=&module->declarations->functions[function];
    const XrXirFunction *body=&module->functions[function];
    if(!module->generics) return XR_XIR_BAD_STRUCTURE;
    const XrXirGeneric *generic=&module->generics[function];
    if(generic->parameter_count!=1 || !generic->constraints || generic->argument_count ||
        xr_xir_binder_kind(generic,0)!=XR_XIR_BINDER_TYPE ||
        generic->constraints[0].markers!=(XR_XIR_CONSTRAINT_SENDABLE|XR_XIR_CONSTRAINT_COPYABLE) || generic->constraints[0].interface_count)
        return XR_XIR_BAD_STRUCTURE;
    bool init=id->method_kind==XR_XIR_CONSTRUCTOR,named=false;
    uint32_t role=init?1u:2u;
    XrXirStatus status=library_prelude_literal((XrXirLiteral){body->name,body->name_length},init?"init":"get",&named);
    if(status!=XR_XIR_OK) return status;
    if(!named || (*seen&role) || (!init && id->method_kind!=XR_XIR_READ_METHOD) ||
        id->exported!=1 || id->member_access || id->promises!=(init?XR_XIR_FUNCTION_NO_SUSPEND:0u) ||
        id->test_role || id->test_timeout_milliseconds || id->test_panic_code || id->capture_owner ||
        id->capture_count || id->native_callable || body->error_type!=XR_XIR_NEVER || body->parameter_count!=1 ||
        body->consume_parameter_count!=(init?1u:0u) ||
        (init?body->parameters[0]:body->result)!=XR_XIR_TYPE_PARAMETER_BASE) return XR_XIR_BAD_STRUCTURE;
    XrXirType key=init?body->result:body->parameters[0];
    const XrXirTypeNode *owner=xr_xir_type_node(module->types,key);
    if(!owner || owner->kind!=XR_XIR_TYPE_NOMINAL || owner->parameter_span!=1 || owner->nominal.declaration!=declaration ||
        owner->nominal.argument_count!=1 || owner->nominal.arguments[0]!=XR_XIR_TYPE_PARAMETER_BASE ||
        owner->nominal.field_count!=1 || owner->nominal.fields[0]!=XR_XIR_TYPE_PARAMETER_BASE)
        return XR_XIR_BAD_STRUCTURE;
    *seen|=role;
    if(!init) return library_prelude_body(body,key,library_task_local_get_ops,
        sizeof(library_task_local_get_ops)/sizeof(*library_task_local_get_ops),library_task_local_get_blocks,1,0,0);
    return library_prelude_body(body,body->result,library_task_local_init_ops,
        sizeof(library_task_local_init_ops)/sizeof(*library_task_local_init_ops),library_task_local_init_blocks,1,6,1);
}
static XrXirStatus library_context_record(const XrXirNominalDeclaration *record) {
    if(record->kind!=XR_XIR_NOMINAL_CLASS || record->exported!=1 || record->native.native_id ||
        record->flags!=(XR_XIR_NOMINAL_FINAL|XR_XIR_NOMINAL_SENDABLE) || record->parent ||
        record->parameter_count || record->variant_count || record->field_count!=1 || !record->fields ||
        record->fields[0].type!=XR_XIR_I64 || record->fields[0].flags!=XR_XIR_FIELD_PRIVATE)
        return XR_XIR_BAD_STRUCTURE;
    bool named=false;
    XrXirStatus status=library_prelude_literal(record->fields[0].name,"_chain",&named);
    return status==XR_XIR_OK && !named?XR_XIR_BAD_STRUCTURE:status;
}
static const XrXirInstruction library_context_init_ops[]={
    {XR_XIR_LOCAL_UNINIT,XR_XIR_I64,{0,0},{0,0},1,{0}},
    {XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{1,0},{0,0},0,{0}},
    {XR_XIR_PLACE_READ,XR_XIR_I64,{1,0},{0,0},0,{0}},
    {XR_XIR_CLASS_NEW,XR_XIR_UNIT,{0,1},{0,0},0,{0}},
    {XR_XIR_RETURN,XR_XIR_UNIT,{4,0},{0,0},0,{0}},
};
static const XrXirBlock library_context_init_blocks[]={{.count=5}};
/* The private constructor stores the borrowed chain; current() captures it
 * and calls that constructor. Nothing else may make a Context. */
static XrXirStatus library_context_method(const XrXirModule *module,uint32_t function,uint32_t declaration,
    uint32_t *init_function,uint32_t *seen) {
    const XrXirFunctionIdentity *id=&module->declarations->functions[function];
    const XrXirFunction *body=&module->functions[function];
    if(module->generics && module->generics[function].parameter_count) return XR_XIR_BAD_STRUCTURE;
    bool init=id->method_kind==XR_XIR_CONSTRUCTOR,named=false;
    uint32_t role=init?1u:2u;
    XrXirStatus status=library_prelude_literal((XrXirLiteral){body->name,body->name_length},init?"init":"current",&named);
    if(status!=XR_XIR_OK) return status;
    if(!named || (*seen&role) || (!init && id->method_kind!=XR_XIR_STATIC_METHOD) ||
        id->exported!=(init?0u:1u) || id->member_access!=(init?1u:0u) ||
        id->promises!=(init?XR_XIR_FUNCTION_NO_SUSPEND:0u) || id->test_role ||
        id->test_timeout_milliseconds || id->test_panic_code || id->capture_owner || id->capture_count || id->native_callable ||
        body->error_type!=XR_XIR_NEVER || body->parameter_count!=(init?1u:0u) ||
        (init && body->parameters[0]!=XR_XIR_I64)) return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *owner=xr_xir_type_node(module->types,body->result);
    if(!owner || owner->kind!=XR_XIR_TYPE_NOMINAL || owner->nominal.declaration!=declaration ||
        owner->nominal.argument_count || !xir_context_type(module->types,body->result)) return XR_XIR_BAD_STRUCTURE;
    *seen|=role;
    if(init) {
        *init_function=function;
        return library_prelude_body(body,body->result,library_context_init_ops,
            sizeof(library_context_init_ops)/sizeof(*library_context_init_ops),library_context_init_blocks,1,3,1);
    }
    const XrXirInstruction *ops=body->instructions;
    if(body->instruction_count!=3 || !ops || body->block_count!=1 || !body->blocks || body->blocks[0].first ||
        body->blocks[0].count!=3 || body->blocks[0].unwind ||
        body->operand_count!=1 || !body->operands || body->operands[0]) return XR_XIR_BAD_STRUCTURE;
    for(uint32_t i=0;i<3;++i)
        if(ops[i].targets[0] || ops[i].targets[1] || ops[i].type_arguments[0] || ops[i].type_arguments[1])
            return XR_XIR_BAD_STRUCTURE;
    /* The constructor is checked when the loop reaches it: here only its identity. */
    if(ops[0].op!=XR_XIR_CONTEXT_CAPTURE || ops[0].type!=XR_XIR_I64 || ops[0].args[0] || ops[0].args[1] || ops[0].immediate ||
        ops[1].op!=XR_XIR_CALL || ops[1].type!=body->result || ops[1].args[0] || ops[1].args[1]!=1 ||
        ops[1].immediate<0 || (uint64_t)ops[1].immediate>=module->function_count ||
        module->declarations->functions[ops[1].immediate].nominal_owner!=declaration+1 ||
        module->declarations->functions[ops[1].immediate].method_kind!=XR_XIR_CONSTRUCTOR ||
        ops[2].op!=XR_XIR_RETURN || ops[2].type!=XR_XIR_UNIT || ops[2].args[0]!=1 || ops[2].args[1] || ops[2].immediate)
        return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
static XrXirStatus library_prelude_module(
    const XrXirModule *module,uint32_t ordinal,bool *output,XrCompileRequestControl *control) {
    XirStringableRead read=xir_stringable_read(control);if (read.status!=XR_XIR_OK) return read.status;
    const XrXirDeclarations *d=module->declarations;
    if (!d || ordinal>=d->module_count || !output) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *view=&d->modules[ordinal]; bool canonical=false;
    XrXirStatus status=library_prelude_literal((XrXirLiteral){view->name,view->name_length},XIR_PRELUDE_CANONICAL,&canonical);
    if (status!=XR_XIR_OK) return status;
    if (!canonical) { *output=false; return XR_XIR_OK; }
    bool governed=false;
    status=library_governed_ordering_module(module,ordinal,&governed);
    if (status!=XR_XIR_OK) return status;
    if (!governed || view->dependency_count || !module->types || !module->types->nominals)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table=module->types->nominals; uint32_t owned=0;
    uint32_t seen[sizeof(xir_prelude_enums)/sizeof(*xir_prelude_enums)]={0},range=UINT32_MAX;
    uint32_t task_local=UINT32_MAX,context=UINT32_MAX,failures=0;
    if (xir_prelude_source.enum_count!=sizeof(seen)/sizeof(*seen)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i=0;i<table->count;++i) {

        const XrXirNominalDeclaration *record=&table->declarations[i]; bool owner=false;
        status=library_prelude_literal(record->module,XIR_PRELUDE_CANONICAL,&owner);
        if (status!=XR_XIR_OK) return status;
        if (!owner) continue;
        ++owned; uint32_t match=UINT32_MAX;
        bool is_range=false;status=library_prelude_literal(record->name,"Range",&is_range);
        if(status!=XR_XIR_OK) return status;
        if(is_range) {
            if(range!=UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
            status=library_range_record(record);if(status!=XR_XIR_OK) return status;
            range=i;continue;
        }
        bool is_context=false;status=library_prelude_literal(record->name,"Context",&is_context);
        if(status!=XR_XIR_OK) return status;
        if(is_context) {
            if(context!=UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
            status=library_context_record(record);if(status!=XR_XIR_OK) return status;
            context=i;continue;
        }
        bool is_key=false;status=library_prelude_literal(record->name,"ContextKey",&is_key);
        if(status!=XR_XIR_OK) return status;
        if(is_key) {
            if(task_local!=UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
            status=library_task_local_record(record);if(status!=XR_XIR_OK) return status;
            task_local=i;continue;
        }
        if(xir_task_failures_text(record->name,XIR_TASK_FAILURE_NAME)) {
            if((failures&1u) || !xir_task_failure_declaration(record)) return XR_XIR_BAD_STRUCTURE;
            failures|=1u;continue;
        }
        if(xir_task_failures_text(record->name,XIR_TASK_FAILURES_NAME)) {
            if((failures&2u) || !xir_task_failures_declaration(module->types,record)) return XR_XIR_BAD_STRUCTURE;
            failures|=2u;continue;
        }
        for (uint32_t e=0;e<xir_prelude_source.enum_count;++e) {
            bool equal=false; status=library_prelude_literal(record->name,xir_prelude_source.enums[e].name,&equal);
            if (status!=XR_XIR_OK) return status;
            if (equal) match=e;
        }
        if (match==UINT32_MAX || seen[match]++ || record->kind!=XR_XIR_NOMINAL_ENUM ||
            record->exported!=1 || record->flags)
            return XR_XIR_BAD_STRUCTURE;
        const XirPreludeEnum *expected=&xir_prelude_source.enums[match];
        if (record->parameter_count!=expected->parameter_count || record->field_count!=expected->field_count)
            return XR_XIR_BAD_STRUCTURE;
        if (!strcmp(expected->name, XIR_TEST_FAILURE_NAME)) {
            if (!xir_test_failure_declaration(record)) return XR_XIR_BAD_STRUCTURE;
        } else if (expected->native_id!=XR_NATIVE_DECLARATION_TASK_RESULT) {
            if (expected->field_count && (record->constraints[0].markers || record->constraints[0].interface_count))
                return XR_XIR_BAD_STRUCTURE;
            for (uint32_t f=0;f<expected->field_count;++f) {
                bool field_name=false;
                status=library_prelude_literal(record->fields[f].name,"value",&field_name);
                if (status!=XR_XIR_OK) return status;
                if (!field_name || record->fields[f].flags ||
                    record->fields[f].type!=(XrXirType)XR_XIR_TYPE_PARAMETER_BASE) return XR_XIR_BAD_STRUCTURE;
            }
        }
        if (record->native.native_id!=expected->native_id || record->variant_count!=expected->variant_count)
            return XR_XIR_BAD_STRUCTURE;

        for (size_t byte=0;byte<sizeof(record->native.source_fingerprint);++byte) {
            uint8_t wanted=expected->native_id ? xir_prelude_source.input_sha256[byte] : 0;
            if (record->native.source_fingerprint[byte]!=wanted) return XR_XIR_BAD_STRUCTURE;
        }
        /* Every caller supplies a completely verified Checked owner. Its common
         * native proof checks all TaskResult fields, bounds and variant payloads;
         * the ordinary prelude inventory below only models channel messages. */
        if (expected->native_id==XR_NATIVE_DECLARATION_TASK_RESULT) continue;
        uint32_t begin=0;
        for (uint32_t v=0;v<expected->variant_count;++v) {
            const XrXirNominalVariant *variant=&record->variants[v]; bool equal=false;
            status=library_prelude_literal(variant->name,expected->variants[v],&equal);
            if (status!=XR_XIR_OK) return status;
            uint32_t count=!strcmp(expected->name,XIR_TEST_FAILURE_NAME) ? (!v ? expected->field_count : 0u) :
                xr_native_channel_result(expected->native_id).carriers>>v&1u;
            if (!equal || variant->field_begin!=begin || variant->field_count!=count) return XR_XIR_BAD_STRUCTURE;
            begin+=count;
        }
    }
    if (owned!=xir_prelude_source.enum_count+5 || range==UINT32_MAX || task_local==UINT32_MAX || context==UINT32_MAX ||
        failures!=3u)
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t e=0;e<xir_prelude_source.enum_count;++e) if (!seen[e]) return XR_XIR_BAD_STRUCTURE;
    const XrXirImplementationTable *implementations=d->implementations;
    for (uint32_t i=0;implementations && i<implementations->count;++i) {
        bool owner=false;
        status=library_prelude_literal(
            table->declarations[implementations->records[i].nominal_declaration].module,XIR_PRELUDE_CANONICAL,&owner);
        if (status!=XR_XIR_OK) return status;
        if (owner) return XR_XIR_BAD_STRUCTURE;
    }
    const XrXirInterfaceTable *interfaces=module->types->interfaces;
    uint32_t stringable=UINT32_MAX;
    for (uint32_t i=0;interfaces && i<interfaces->count;++i) {
        if (!xir_stringable_step(&read)) return read.status;
        bool owner=false; status=library_prelude_literal(interfaces->declarations[i].module,XIR_PRELUDE_CANONICAL,&owner);
        if (status!=XR_XIR_OK) return status;
        if (owner) {
            if (stringable!=UINT32_MAX || !xir_stringable_schema(module->types,d,
                (XrXirInterfaceApplication){i,NULL,0},NULL,&read))
                return read.status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:read.status;
            stringable=i;
        }
    }
    uint32_t target=0;
    if (stringable==UINT32_MAX || xir_stringable_witness(module,
        (XrXirInterfaceApplication){stringable,NULL,0},0,XR_XIR_I64,&target,&read)!=XR_XIR_OK)
        return read.status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:read.status;
    for (uint32_t s=0;s<d->slot_count;++s) {

        if (d->slots[s].module==ordinal) return XR_XIR_BAD_STRUCTURE;
    }
    uint32_t range_methods=0,key_methods=0,context_methods=0,context_init=UINT32_MAX;
    for (uint32_t f=0;f<module->function_count;++f) {

        if (d->functions[f].module==ordinal && f!=view->initializer) {
            if (!d->functions[f].nominal_owner) continue;
            if(d->functions[f].nominal_owner==range+1)
                status=library_range_function(module,f,range,&range_methods);
            else if(d->functions[f].nominal_owner==task_local+1)
                status=library_task_local_method(module,f,task_local,&key_methods);
            else if(d->functions[f].nominal_owner==context+1)
                status=library_context_method(module,f,context,&context_init,&context_methods);
            else return XR_XIR_BAD_STRUCTURE;
            if(status!=XR_XIR_OK) return status;
        }
    }
    if(range_methods!=LIBRARY_RANGE_ROLES || key_methods!=3 || context_methods!=3 || context_init==UINT32_MAX)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *initializer=&module->functions[view->initializer];
    if (initializer->parameter_count || initializer->result!=XR_XIR_UNIT ||
        initializer->block_count!=1 || initializer->instruction_count!=1 || initializer->operand_count ||
        initializer->blocks[0].first || initializer->blocks[0].count!=1 ||
        initializer->instructions[0].op!=XR_XIR_RETURN || initializer->instructions[0].type!=XR_XIR_UNIT)
        return XR_XIR_BAD_STRUCTURE;
    *output=true; return XR_XIR_OK;
}
#endif
