/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_decimal_rounding.c - Independent exact decimal boundary expectations
 */
#include "shared/xr_string_parse_core.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c);exit(1);}}while(0)
typedef struct DecimalVector {const char *text;uint64_t expected;} DecimalVector;
#define DECIMAL_CASE(text,bits) {text,bits},
static const DecimalVector vectors[]={
#include "decimal_rounding_vectors.def"
};
#undef DECIMAL_CASE
static void text_and_literal_grammar(void) {
    const char text[]=" \t-0.5\r";uint64_t bits=0;
    CHECK(xr_decimal_float_text(text,sizeof(text)-1,64,&bits) && bits==UINT64_C(0xbfe0000000000000));
    bits=42;
    CHECK(!xr_decimal_float_text("1_0",3,64,&bits) && bits==42);
    CHECK(xr_decimal_float_parse("1_0",3,64,&bits) && bits==UINT64_C(0x4024000000000000));
}
static void decimal_syntax(void) {
    static const char *const invalid[]={""," ","+","-",".","1e","1e+","1e-","1e999999999999999999999x",
        "0e-999999999999999999999x","nan","inf","Infinity","0x1p0","1.0.0","1 2","1e 2","1\v","1\f","1_0","1e1_0"};
    for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i)
        CHECK(xr_string_parse_float64(invalid[i],strlen(invalid[i])).failure==XR_NUMBER_PARSE_INVALID_SYNTAX);
    CHECK(xr_string_parse_float64(NULL,0).failure==XR_NUMBER_PARSE_INVALID_SYNTAX);
    const char bounded[]={'1','.','2','5','x'};
    XrStringParseFloatResult parsed=xr_string_parse_float64(bounded,4);uint64_t bits=0;
    memcpy(&bits,&parsed.value,sizeof(bits));CHECK(parsed.failure==XR_NUMBER_PARSE_OK && bits==UINT64_C(0x3ff4000000000000));
    const char zero[]={'1','\0','2'};
    CHECK(xr_string_parse_float64(zero,sizeof(zero)).failure==XR_NUMBER_PARSE_INVALID_SYNTAX);
    CHECK(xr_string_parse_int64("9223372036854775807",19).value==INT64_MAX);
    CHECK(xr_string_parse_int64("-9223372036854775808",20).value==INT64_MIN);
    CHECK(xr_string_parse_int64("9223372036854775808",19).failure==XR_NUMBER_PARSE_OUT_OF_RANGE);
}
int main(void) {
    /* An exponent one larger than the maximum mantissa offset still cancels
     * to a single decimal position in either direction. */
    CHECK(xr_decimal_point(SIZE_MAX,0,(int64_t)(SIZE_MAX/10),(int)(SIZE_MAX%10)+1,true)==-1);
    CHECK(xr_decimal_point(0,SIZE_MAX,(int64_t)(SIZE_MAX/10),(int)(SIZE_MAX%10)+1,false)==1);
    decimal_syntax();text_and_literal_grammar();size_t count=sizeof(vectors)/sizeof(vectors[0]);CHECK(count>8000);
    for(size_t i=0;i<count;++i) {
        XrStringParseFloatResult parsed=xr_string_parse_float64(vectors[i].text,strlen(vectors[i].text));uint64_t bits=0;
        memcpy(&bits,&parsed.value,sizeof(bits));
        if(parsed.failure!=XR_NUMBER_PARSE_OK || bits!=vectors[i].expected)
            fprintf(stderr,"Decimal case%zu status%u actual%016" PRIx64 " expected%016" PRIx64 "\n%s\n",
                i,(unsigned)parsed.failure,bits,vectors[i].expected,vectors[i].text);
        CHECK(parsed.failure==XR_NUMBER_PARSE_OK && bits==vectors[i].expected);
    }
    printf("Exact decimal rounding: %zu rational vectors, whole syntax, bounded spans, original integer extremes and long exponent cancellation PASS\n",count);return 0;
}
