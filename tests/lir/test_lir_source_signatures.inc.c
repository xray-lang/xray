/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_source_signatures.inc.c - Declared signatures and the modules affected by their changes
 */
#include "../unit/xir/xir_overlay_fixture.h"
/* Compare caller-visible declarations, including changes that preserve
 * the representation of every value passed to the function. */
typedef struct SignatureProbe {
    enum { PROBE_NEVER, PROBE_FUNCTION, PROBE_CALLBACK, PROBE_ITERATOR, PROBE_REST, PROBE_LABEL, PROBE_ARRAY,
        PROBE_MAIN, PROBE_PINNED,
        ERROR_VALUE, ERROR_OPTIONAL, ERROR_RESULT, ERROR_RAISED, ERROR_CALLBACK, ERROR_STRING,
        POINTER_READ, POINTER_WRITE, POINTER_UNSAFE, POINTER_WRITE_FIRST, POINTER_WRITE_SECOND,
        WINDOW_READ, WINDOW_WRITE, WINDOW_U32, WINDOW_U64, WINDOW_PTR_READ, WINDOW_PTR_WRITE,
        SLICE_ONLY, SLICE_FIRST, SLICE_SECOND, SLICE_BYTES, SLICE_THROWING,
        CALLBACK_READ, CALLBACK_MOVE, CALLBACK_MOVE_ESCAPE, CALLBACK_MOVE_ESCAPE_WAITS,
        UNION_INPUT, UNION_NUMERIC, UNION_OPTIONAL_MEMBER, UNION_OPTIONAL, UNION_RESULT, UNION_RESULT_NUMERIC,
        UNION_ARRAYS, UNION_ARRAYS_CHANGED, UNION_CALLBACK,
        TAGS, TAGS_ORDER, TAGS_MORE, TAGS_LABEL, TAGS_MOVE, TAGS_NAME, TAGS_BOTH, TAGS_LEFT, TAGS_RIGHT,
        TAGS_VALUE, TAGS_NESTED, TAGS_THROWS, TAGS_CALLBACK, TAGS_ITERATOR, TAGS_TASK, TAGS_NEVER, TAGS_UNION,
        PAYLOAD, PAYLOAD_NAME, PAYLOAD_TYPE, PAYLOAD_ORDER, PAYLOAD_SWAP, PAYLOAD_SPLIT, PAYLOAD_SHIFT,
        PAYLOAD_ARRAY, PAYLOAD_ARRAY_CHANGED, PAYLOAD_CALLBACK, PAYLOAD_CALLBACK_WAITS, PAYLOAD_CALLBACK_MOVE,
        PAYLOAD_CALLBACK_SEND, PAYLOAD_CALLBACK_REF,
        PAYLOAD_DECLARATION, PAYLOAD_MEMBER, PAYLOAD_THROW, PAYLOAD_TASK, PAYLOAD_NESTED_CALLBACK,
        METHOD_READ, METHOD_STATIC, METHOD_REF, METHOD_RENAME, METHOD_MOVE, METHOD_PARAMETER, METHOD_LABEL,
        METHOD_THROWS, METHOD_SELF, METHOD_OWNER_A, METHOD_OWNER_B, METHOD_CALLBACK, METHOD_WAIT,
        METHOD_LOAN, METHOD_LENDER_A, METHOD_LENDER_B, METHOD_UNSAFE, METHOD_REST,
        METHOD_CALLBACK_LEFT, METHOD_CALLBACK_RIGHT, METHOD_INSTANCE_A, METHOD_INSTANCE_B,
        METHOD_CALLBACK_PAIR, METHOD_LOAN_PAIR,
        RECORD, RECORD_CONST, RECORD_PRIVATE, RECORD_PROTECTED, RECORD_MOVE, RECORD_ALIGN, RECORD_TYPE,
        RECORD_FIELDS, RECORD_ORDER, RECORD_LABEL, RECORD_READ, RECORD_REF, RECORD_STATIC, RECORD_WAIT,
        RECORD_INIT, RECORD_INIT_LABEL, RECORD_INIT_PRIVATE, RECORD_INIT_WAIT, RECORD_INIT_EMPTY,
        RECORD_INIT_THROW, RECORD_NESTED, RECORD_PAYLOAD, RECORD_UNION, RECORD_CALLBACK,
        RECORD_INIT_MOVE, RECORD_INIT_READ, RECORD_PRIVATE_ARRAY, RECORD_PROTECTED_ARRAY,
        RECORD_DERIVE, RECORD_DERIVE_PRIVATE, RECORD_DERIVE_PROTECTED,
        FIELD_DEFAULT, FIELD_WAIT, FIELD_ERROR, FIELD_BOTH, FIELD_FIRST, FIELD_SECOND, FIELD_BOTH_LEFT,
        FIELD_BOTH_RIGHT, FIELD_OWNER_A, FIELD_OWNER_B, FIELD_CONTAINER, FIELD_NOT_DEFAULTABLE,
        FIELD_ERROR_A, FIELD_ERROR_B, FIELD_WAIT_BOTH, FIELD_ZERO,
        GENERIC_NONE, GENERIC_ONE, GENERIC_TWO, GENERIC_ID, GENERIC_COPY, GENERIC_BOTH, GENERIC_LABEL,
        GENERIC_FIRST, GENERIC_SECOND, GENERIC_SWAP, GENERIC_BOUND_FIRST, GENERIC_BOUND_SECOND,
        LOAN, PATH_NONE, PATH_ITEMS, PATH_MORE, PATH_BOTH, PATH_SECOND } signature;
    const char *source;
} SignatureProbe;

static const SignatureProbe signature_probes[] = {
        /* A named type parameter has a position even if no value mentions it. */
        {GENERIC_NONE, "export fn keep()->i64{return 42}"},
        {GENERIC_ONE, "export fn keep<T>()->i64{return 42}"},
        {GENERIC_TWO, "export fn keep<T,U>()->i64{return 42}"},
        {GENERIC_ID, "export fn keep<T>(value:move T)->T{return value}"},
        {GENERIC_ID, "export fn keep<A>(value:move A)->A{return value}"},
        {GENERIC_ID, "fn relay<U>(value:move U)->U{return value}\n"
            "export fn keep<T>(value:move T)->T{return relay(move value)}"},
        {GENERIC_COPY, "export fn keep<T:Copyable>(value:move T)->T{return value}"},
        {GENERIC_BOTH, "export fn keep<T:Copyable & Sendable>(value:move T)->T{return value}"},
        {GENERIC_BOTH, "export fn keep<T:Sendable & Copyable>(value:move T)->T{return value}"},
        {GENERIC_LABEL, "export fn keep<T>(item:move T)->T{return item}"},
        {GENERIC_FIRST, "export fn keep<T,U>(x:move T,y:move U)->T{return x}"},
        {GENERIC_SECOND, "export fn keep<T,U>(x:move T,y:move U)->U{return y}"},
        {GENERIC_SWAP, "export fn keep<U,T>(x:move T,y:move U)->T{return x}"},
        {GENERIC_BOUND_FIRST, "export fn keep<T:Copyable,U>(x:move T,y:move U)->T{return x}"},
        {GENERIC_BOUND_SECOND, "export fn keep<T,U:Copyable>(x:move T,y:move U)->T{return x}"},
        /* A caller checks what it lends against every function that it passes
         * along, so which loan is in use at which call stays private. */
#define LOAN_PROBE(expr) "export fn probe(x:Slice<i64>,y:Slice<i64>,a:fn()->i64," \
                         "b:fn()->i64)->i64{return " expr "}"
        {LOAN, LOAN_PROBE("x[0]+y[0]+a()+b()")},
        {LOAN, LOAN_PROBE("y[0]+a()+b()+x[0]")},
        {LOAN, LOAN_PROBE("a()+x[0]+y[0]+b()")},
        {LOAN, LOAN_PROBE("b()+a()+y[0]+x[0]")},
        {LOAN, "fn relay(p:fn()->i64,q:fn()->i64,s:Slice<i64>)->i64{return p()+q()+s[0]}\n"
            LOAN_PROBE("y[0]+relay(a,b,x)")},
#undef LOAN_PROBE
        /* The fields that a callback has to leave alone are public, wherever
         * and how often the body lends them. */
#define PATH_PROBE(body) "class Box { items: Array<i64> = [1]; more: Array<i64> = [2] }\n" \
                         "fn lend(x:ref i64,f:fn()){f();x+=1}\n@strict(suspend)\n" \
                         "export fn probe(a:fn(),b:fn()){const box=Box();" body "}"
        {PATH_NONE, PATH_PROBE("a();b();lend(ref box.items[0],fn(){})")},
        {PATH_NONE, PATH_PROBE("lend(ref box.items[0],fn(){});b();a()")},
        {PATH_ITEMS, PATH_PROBE("lend(ref box.items[0],a);b()")},
        {PATH_ITEMS, PATH_PROBE("b();lend(ref box.items[0],a);lend(ref box.items[1],a)")},
        {PATH_MORE, PATH_PROBE("lend(ref box.more[0],a);b()")},
        {PATH_BOTH, PATH_PROBE("lend(ref box.more[0],a);lend(ref box.items[0],a);b()")},
        {PATH_BOTH, PATH_PROBE("lend(ref box.items[0],a);b();lend(ref box.more[0],a)")},
        {PATH_SECOND, PATH_PROBE("lend(ref box.items[0],b);a()")},
#undef PATH_PROBE
        /* Every public tag has an ordinal, even without a function mentioning the enum. */
        {TAGS, "export enum Failure { Bad, Empty }"},
        {TAGS, "enum Private { Empty }\nexport enum Failure { Bad, Empty }"},
        {TAGS_ORDER, "export enum Failure { Empty, Bad }"},
        {TAGS_MORE, "export enum Failure { Bad, Empty, Full }"},
        {TAGS_LABEL, "export enum Failure { Bad, Full }"},
        {TAGS_MOVE, "export move enum Failure { Bad, Empty }"},
        {TAGS_NAME, "export enum Other { Bad, Empty }"},
        {TAGS_BOTH, "export enum A { Bad }\nexport enum B { Bad }"},
        {TAGS_BOTH, "export enum B { Bad }\nexport enum A { Bad }"},
        {TAGS_LEFT, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(A){}"},
        {TAGS_LEFT, "export enum B { Bad }\nexport enum A { Bad }\nexport fn probe() throws(A|Never){throw A.Bad}"},
        {TAGS_RIGHT, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(B){}"},
        {TAGS_UNION, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(A|B){}"},
        {TAGS_UNION, "export enum B { Bad }\nexport enum A { Bad }\nexport fn probe() throws(B|A){}"},
        {TAGS_VALUE, "export enum Failure { Bad }\nexport fn probe(arg:Failure)->Failure{return arg}"},
        {TAGS_NESTED, "export enum Failure { Bad }\nexport fn probe(arg:Array<Failure>)->Failure{return arg[0]}"},
        {TAGS_THROWS, "export enum Failure { Bad }\nexport fn probe() throws(Failure){}"},
        {TAGS_CALLBACK, "export enum Failure { Bad }\nexport fn probe(arg:fn() throws(Failure)->i64){}"},
        {TAGS_ITERATOR, "export enum Failure { Bad }\nexport fn probe(arg:Iterator<i64,Failure>){}"},
        {TAGS_TASK, "export enum Failure { Bad }\nexport fn probe(arg:Task<i64,Failure>){}"},
        {TAGS_NEVER, "export enum Failure { Bad }\nexport fn probe(arg:Task<i64>){}"},
        {PAYLOAD, "export enum Failure { Bad { code:i64 } }"},
        {PAYLOAD, "enum Private { Empty }\nexport enum Failure { Bad { code:i64 } }"},
        {PAYLOAD_NAME, "export enum Failure { Bad { id:i64 } }"},
        {PAYLOAD_TYPE, "export enum Failure { Bad { code:string } }"},
        {PAYLOAD_ORDER, "export enum Failure { Bad { code:i64, note:string }, Empty }"},
        {PAYLOAD_SWAP, "export enum Failure { Bad { note:string, code:i64 }, Empty }"},
        {PAYLOAD_SPLIT, "export enum Failure { Bad { code:i64 }, Empty { note:string } }"},
        {PAYLOAD_SHIFT, "export enum Failure { Bad, Empty { code:i64, note:string } }"},
        {PAYLOAD_ARRAY, "export enum Failure { Bad { codes:Array<(i64,string)> } }"},
        {PAYLOAD_ARRAY, "fn local(data:Array<string>){}\nexport enum Failure { Bad { codes:Array<(i64,string)> } }"},
        {PAYLOAD_ARRAY_CHANGED, "export enum Failure { Bad { codes:Array<(i64,bool)> } }"},
        {PAYLOAD_CALLBACK, "export enum Failure { Bad { check:fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_WAITS, "export enum Failure { Bad { check:suspend fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_MOVE, "export enum Failure { Bad { check:fn(move string)->bool } }"},
        {PAYLOAD_CALLBACK_SEND, "export enum Failure { Bad { check:sendable fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_REF, "export enum Failure { Bad { check:fn(ref string)->bool } }"},
        {PAYLOAD_DECLARATION, "export enum Failure { Bad { kind:Kind } }\nexport enum Kind { Wrong }"},
        {PAYLOAD_DECLARATION, "export enum Kind { Wrong }\nexport enum Failure { Bad { kind:Kind } }"},
        {PAYLOAD_MEMBER, "export enum Kind { Wrong, Missing }\nexport enum Failure { Bad { kind:Kind } }"},
        {PAYLOAD_THROW, "export enum Failure { Bad { code:i64 } }\nexport fn probe() throws(Failure){}"},
        {PAYLOAD_THROW, "export enum Failure { Bad { code:i64 } }\nexport fn probe() throws(Failure){throw Failure.Bad{code:2}}"},
        {PAYLOAD_TASK, "export enum Failure { Bad { code:i64 } }\nexport fn probe(arg:Task<i64,Failure>){}"},
        {PAYLOAD_NESTED_CALLBACK, "export enum Failure { Bad { code:i64 } }\nexport fn probe(arg:fn() throws(Failure)->i64){}"},
        {METHOD_READ, "export enum Failure { Bad\ncode()->i64{return 1} }"},
        {METHOD_READ, "export enum Failure { Bad\ncode()->i64{return 2} }"},
        {METHOD_READ, "fn hidden()->i64{return 3}\nexport enum Failure { Bad\ncode()->i64{return hidden()} }"},
        {METHOD_STATIC, "export enum Failure { Bad\nstatic code()->i64{return 1} }"},
        {METHOD_REF, "export enum Failure { Bad\nref code()->i64{return 1} }"},
        {METHOD_UNSAFE, "export enum Failure { Bad\nunsafe fn code()->i64{return 1} }"},
        {METHOD_RENAME, "export enum Failure { Bad\nnumber()->i64{return 1} }"},
        {METHOD_PARAMETER, "export enum Failure { Bad\ncode(text:string)->i64{return len(text)} }"},
        {METHOD_LABEL, "export enum Failure { Bad\ncode(name:string)->i64{return len(name)} }"},
        {METHOD_MOVE, "export enum Failure { Bad\ncode(text:move string)->i64{return len(text)} }"},
        {METHOD_REST, "export enum Failure { Bad\ncode(...text:string)->i64{return len(text)} }"},
        {METHOD_REST, "export enum Failure { Bad\ncode(...other:string)->i64{return len(other)} }"},
        {METHOD_THROWS, "export enum Failure { Bad\ncode() throws(Failure)->i64{throw Failure.Bad} }"},
        {METHOD_SELF, "export enum Failure { Bad\nstatic make()->Failure{return Failure.Bad}\ncode()->i64{return 1} }"},
        {METHOD_SELF, "export enum Failure { Bad\ncode()->i64{return 2}\nstatic make()->Failure{return Failure.Bad} }"},
        {METHOD_OWNER_A, "export enum A { Empty\nstatic code()->i64{return 1} }\nexport enum B { Empty }"},
        {METHOD_OWNER_B, "export enum A { Empty }\nexport enum B { Empty\nstatic code()->i64{return 1} }"},
        {METHOD_INSTANCE_A, "export enum A { Empty\ncode()->i64{return 1} }\nexport enum B { Empty }"},
        {METHOD_INSTANCE_B, "export enum A { Empty }\nexport enum B { Empty\ncode()->i64{return 1} }"},
        {METHOD_CALLBACK, "export enum A { Empty\ncall(cb:fn()->i64)->i64{return cb()} }"},
        {METHOD_CALLBACK_LEFT, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return x()} }"},
        {METHOD_CALLBACK_RIGHT, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return y()} }"},
        {METHOD_CALLBACK_PAIR, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return x()+y()} }"},
        {METHOD_CALLBACK_PAIR, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return y()+x()} }"},
        {METHOD_WAIT, "export enum A { Empty\ncall(cb:fn()->i64)->i64{Task.yieldNow()\nreturn cb()} }"},
        {METHOD_LOAN, "export enum A { Empty\nuse(x:Slice<i64>,cb:fn()->i64)->i64{return cb()+x[0]} }"},
        {METHOD_LOAN, "export enum A { Empty\nuse(x:Slice<i64>,cb:fn()->i64)->i64{return x[0]+cb()} }"},
        {METHOD_LOAN_PAIR, "export enum A { Empty\nuse(x:Slice<i64>,a:fn()->i64,b:fn()->i64)"
            "->i64{return a()+x[0]+b()} }"},
        {METHOD_LOAN_PAIR, "export enum A { Empty\nuse(x:Slice<i64>,a:fn()->i64,b:fn()->i64)"
            "->i64{return b()+x[0]+a()} }"},
        {METHOD_LENDER_A, "export enum A { Empty\ntail(x:Slice<i64>)->Slice<i64>{return x[1:]} }"},
        {METHOD_LENDER_B, "export enum A { Empty\nstatic tail(x:Slice<i64>)->Slice<i64>{return x[1:]} }"},
        {RECORD, "export struct Box { value:i64 }"},
        {RECORD, "export struct Box { value:i64\nprivate helper()->i64{return this.value} }"},
        {RECORD_CONST, "export struct Box { const value:i64 }"},
        {RECORD_PRIVATE, "export struct Box { private value:i64 }"},
        {RECORD_PROTECTED, "export struct Box { protected value:i64 }"},
        {RECORD_PRIVATE, "export struct Box { private value:i64=3 }"},
        {RECORD_PROTECTED, "export struct Box { protected value:i64=3 }"},
        {RECORD_DERIVE, "@derive(JSON)\nexport struct Box { value:i64 }"},
        {RECORD_DERIVE_PRIVATE, "@derive(JSON)\nexport struct Box { private value:i64 }"},
        {RECORD_DERIVE_PRIVATE, "@derive(JSON)\nexport struct Box { private value:i64=3 }"},
        {RECORD_DERIVE_PROTECTED, "@derive(JSON)\nexport struct Box { protected value:i64 }"},
        {RECORD_MOVE, "export move struct Box { value:i64 }"},
        {RECORD_ALIGN, "export struct Box align(16) { value:i64 }"},
        {RECORD_TYPE, "export struct Box { value:string }"},
        {RECORD_FIELDS, "export struct Box { value:i64; other:i64 }"},
        {RECORD_ORDER, "export struct Box { other:i64; value:i64 }"},
        {RECORD_LABEL, "export struct Box { count:i64 }"},
        {RECORD_READ, "export struct Box { value:i64\nread()->i64{return this.value} }"},
        {RECORD_READ, "export struct Box { value:i64\nprivate inner()->i64{return 7}\nread()->i64{return this.inner()} }"},
        {RECORD_REF, "export struct Box { value:i64\nref read()->i64{return this.value} }"},
        {RECORD_STATIC, "export struct Box { value:i64\nstatic read()->i64{return 7} }"},
        {RECORD_WAIT, "export struct Box { value:i64\nread()->i64{Task.yieldNow()\nreturn this.value} }"},
        {RECORD_INIT, "export struct Box { value:i64\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT, "export struct Box { value:i64\ninit(n:i64){this.value=n+1} }"},
        {RECORD_INIT, "export struct Box { value:i64=3\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT_LABEL, "export struct Box { value:i64\ninit(value:i64){this.value=value} }"},
        {RECORD_INIT_LABEL, "export struct Box { value:i64\ninit(value){this.value=value} }"},
        {RECORD_INIT_READ, "export struct Box { value:i64\ninit(text:string){this.value=len(text)} }"},
        {RECORD_INIT_MOVE, "export struct Box { value:i64\ninit(text:move string){this.value=len(text)} }"},
        {RECORD_INIT_PRIVATE, "export struct Box { value:i64\nprivate init(n:i64){this.value=n} }"},
        {RECORD_INIT_PRIVATE, "fn pause()->i64{Task.yieldNow()\nreturn 3}\n"
            "export struct Box { value:i64=pause()\nprivate init(n:i64){this.value=n} }"},
        {RECORD_INIT_WAIT, "export struct Box { value:i64\ninit(n:i64){Task.yieldNow()\nthis.value=n} }"},
        {RECORD_INIT_WAIT, "fn pause()->i64{Task.yieldNow()\nreturn 3}\n"
            "export struct Box { value:i64=pause()\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT_EMPTY, "export struct Box { value:i64\ninit(){this.value=0} }"},
        {RECORD_INIT_THROW, "export struct Box { value:i64\ninit(n:i64) throws(Error){this.value=n} }"},
        {RECORD_INIT_THROW, "enum Failure { Bad }\nfn fail() throws(Failure)->i64{throw Failure.Bad}\n"
            "export struct Box { value:i64=fail()\ninit(n:i64) throws(Error){this.value=n} }"},
        {RECORD_NESTED, "export struct Box { item:Item }\nexport struct Item { value:i64 }"},
        {RECORD_NESTED, "export struct Item { value:i64 }\nexport struct Box { item:Item }"},
        {RECORD_PAYLOAD, "export enum Failure { Bad { item:Item } }\nexport struct Item { value:i64 }"},
        {RECORD_UNION, "export struct Item { value:i64 }\nexport fn f(arg:Array<Item>|i64){}"},
        {RECORD_CALLBACK, "export struct Item { value:i64 }\nexport fn f(arg:fn(Item)->Item){}"},
        {RECORD_PRIVATE_ARRAY, "export struct Item { private value:Array<i64> }"},
        {RECORD_PROTECTED_ARRAY, "export struct Item { protected value:Array<i64> }"},
        {FIELD_DEFAULT, "export struct Box { value:i64=3 }"},
        {FIELD_DEFAULT, "export struct Box { value:i64=4 }"},
        {FIELD_DEFAULT, "fn other()->i64{return 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_WAIT, "fn other()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_ERROR, "fn other() throws(Error)->i64{return 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_BOTH, "export struct Box { x:i64=1; y:i64=2 }"},
        {FIELD_BOTH, "export struct Box { x:i64=2; y:i64=1 }"},
        {FIELD_FIRST, "export struct Box { x:i64=1; y:i64 }"},
        {FIELD_SECOND, "export struct Box { x:i64; y:i64=2 }"},
        {FIELD_BOTH_LEFT, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=pause(); y:i64=1 }"},
        {FIELD_BOTH_RIGHT, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=1; y:i64=pause() }"},
        {FIELD_OWNER_A, "export struct A { x:i64=1 }\nexport struct B { x:i64 }"},
        {FIELD_OWNER_A, "export struct B { x:i64 }\nexport struct A { x:i64=9 }"},
        {FIELD_OWNER_B, "export struct A { x:i64 }\nexport struct B { x:i64=1 }"},
        {FIELD_CONTAINER, "export struct Item { values:Array<i64>=[1] }"},
        {FIELD_NOT_DEFAULTABLE, "export struct Item { value:i64=1; data:Mode }\nexport enum Mode { Ready }"},
        {FIELD_ERROR_A, "export enum A { Bad }\nexport enum B { Bad }\nfn fail() throws(A)->i64{throw A.Bad}\n"
            "export struct Box { value:i64=fail() }"},
        {FIELD_ERROR_B, "export enum A { Bad }\nexport enum B { Bad }\nfn fail() throws(B)->i64{throw B.Bad}\n"
            "export struct Box { value:i64=fail() }"},
        {FIELD_WAIT_BOTH, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=pause(); y:i64=pause() }"},
        {FIELD_ZERO, "export struct Box { value:i64=0; other:i64 }"},
        {CALLBACK_READ, "export fn consume(input:fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE, "export fn consume(input:move fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE_ESCAPE, "export fn consume(input:move escaping fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE_ESCAPE_WAITS, "export fn consume(input:move escaping suspend fn()->i64)->i64{return input()}"},
        /* Moving the error to a callback or iterator changes the interface even if the body never throws. */
        {PROBE_NEVER, "export fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_NEVER, "export fn probe(cb:fn() throws(Never)->i64,it:Iterator<i64,Never>) throws(Never)->i64{return 1}"},
        {PROBE_FUNCTION, "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Error)->i64{return 1}"},
        {PROBE_FUNCTION, "enum Failure { Bad }\n"
            "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Error)->i64{throw Failure.Bad}"},
        {PROBE_FUNCTION, "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Never | Error)->i64{return 1}"},
        /* A private function may need the main thread. Only what the exported declaration says is public. */
        {PROBE_NEVER, "var bias:i64=1\nmain fn read()->i64{return bias}\n"
            "export fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{const local:main fn()->i64=read\nreturn 1}"},
        {PROBE_MAIN, "export main fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_MAIN, "var bias:i64=1\nexport main fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{return bias}"},
        {PROBE_PINNED, "export pinned fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_CALLBACK, "export fn probe(cb:fn() throws(Error)->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_ITERATOR, "export fn probe(cb:fn()->i64,it:Iterator<i64,Error>)->i64{return 1}"},
        /* Which payload an implementation erases is private. The value type,
         * callback signature and thrown bound are independent declarations. */
        {ERROR_VALUE, "export fn probe(input:Error)->Error{return input}"},
        {ERROR_VALUE, "enum Local { Bad }\nexport fn probe(input:Error)->Error{return Local.Bad}"},
        {ERROR_OPTIONAL, "export fn probe(input:Error?)->Error?{return input}"},
        {ERROR_RESULT, "export fn probe(input:Error)->Error?{return input}"},
        {ERROR_RAISED, "export fn probe(input:Error) throws(Error)->Error{throw input}"},
        {ERROR_CALLBACK, "export fn probe(input:fn(Error)->Error)->bool{return true}"},
        {ERROR_STRING, "export fn probe(input:string)->string{return input}"},
        /* Only the fixed prefix accepts argument labels. */
        {PROBE_REST, "export fn probe(head:i64,...tail:i64)->i64{return head}"},
        {PROBE_REST, "export fn probe(head:i64,...items:i64)->i64{return head}"},
        {PROBE_LABEL, "export fn probe(first:i64,...tail:i64)->i64{return first}"},
        {PROBE_ARRAY, "export fn probe(head:i64,tail:Array<i64>)->i64{return head}"},
        /* The byte pointer's access and the exported function's unsafe promise are independent. */
        {POINTER_READ, "export fn probe(input:Ptr<u8>)->bool{return true}"},
        {POINTER_READ, "fn local(input:MutPtr<u8>)->bool{return true}\n"
            "export fn probe(input:Ptr<u8>)->bool{return false}"},
        {POINTER_WRITE, "export fn probe(input:MutPtr<u8>)->bool{return true}"},
        {POINTER_WRITE, "export fn probe(input:MutPtr<u8>)->bool{unsafe{input[0]=1}\nreturn true}"},
        {POINTER_UNSAFE, "export unsafe fn probe(input:Ptr<u8>)->bool{return true}"},
        {POINTER_WRITE_FIRST, "export unsafe fn probe(a:MutPtr<u8>,b:Ptr<u8>){unsafe{a[0]=b[0]}}"},
        {POINTER_WRITE_SECOND, "export unsafe fn probe(a:Ptr<u8>,b:MutPtr<u8>){unsafe{b[0]=a[0]}}"},
        /* Access and element width belong to the signature, actual stores do not. */
        {WINDOW_READ, "export fn probe(part:Slice<u8>)->bool{return true}"},
        {WINDOW_WRITE, "export fn probe(part:MutSlice<u8>)->bool{return true}"},
        {WINDOW_WRITE, "fn local(part:MutSlice<u32>){}\n"
            "export fn probe(part:MutSlice<u8>)->bool{part[0]=42\nreturn true}"},
        {WINDOW_U32, "export fn probe(part:MutSlice<u32>)->bool{return true}"},
        {WINDOW_U64, "export fn probe(part:MutSlice<u64>)->bool{return true}"},
        {WINDOW_PTR_READ, "export fn probe(input:Ptr<u8>,part:Slice<u8>)->bool{return true}"},
        {WINDOW_PTR_WRITE, "export fn probe(input:Ptr<u8>,part:MutSlice<u8>)->bool{return true}"},
        /* Bounds and private helpers can vary with the same lending parameter. */
        {SLICE_ONLY, "export fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_ONLY, "export fn tail(part:Slice<i64>)->Slice<i64>{return part[1:]}"},
        {SLICE_ONLY, "fn helper(part:Slice<i64>)->Slice<i64>{return part[2:]}\n"
            "export fn tail(part:Slice<i64>)->Slice<i64>{return helper(part)}"},
        {SLICE_ONLY, "fn privateValue()->i64{return 1}\nexport fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_ONLY, "fn privateValue()->i64{return 2}\nexport fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_FIRST, "export fn tail(part:Slice<i64>,n:i64)->Slice<i64>{return part[n:]}"},
        {SLICE_SECOND, "export fn tail(n:i64,part:Slice<i64>)->Slice<i64>{return part[n:]}"},
        {SLICE_BYTES, "export fn tail(part:Slice<u8>)->Slice<u8>{return part}"},
        {SLICE_THROWING, "export fn tail(part:Slice<i64>) throws(Error)->Slice<i64>{return part}"},
        {SLICE_THROWING, "enum Failure { Empty }\n"
            "export fn tail(part:Slice<i64>) throws(Error)->Slice<i64>{"
            "if(len(part)==0){throw Failure.Empty}\nreturn part[1:]}"},
        {UNION_INPUT, "export fn probe(arg:i64 | string)->bool{return true}"},
        {UNION_INPUT, "export fn probe(arg:string | i64)->bool{return true}"},
        {UNION_INPUT, "export fn probe(arg:i64 | string | i64)->bool{return false}"},
        {UNION_NUMERIC, "export fn probe(arg:i32 | string)->bool{return true}"},
        {UNION_OPTIONAL_MEMBER, "export fn probe(arg:i64? | string)->bool{return true}"},
        {UNION_OPTIONAL, "export fn probe(arg:(i64 | string)?)->bool{return true}"},
        {UNION_RESULT, "export fn probe()->i64 | string{return 1}"},
        {UNION_RESULT, "export fn probe()->string | i64{return \"ok\"}"},
        {UNION_RESULT_NUMERIC, "export fn probe()->i32 | string{return 1}"},
        {UNION_ARRAYS, "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS, "export fn probe(arg:Array<string> | Array<i64>)->bool{return true}"},
        {UNION_ARRAYS, "fn unused(arg:Array<string>)->bool{return false}\n"
            "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS, "struct Box { n: i64 }\nfn unused(arg:i64 | Box)->bool{return true}\n"
            "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS_CHANGED, "export fn probe(arg:Array<bool> | Array<string>)->bool{return true}"},
        {UNION_CALLBACK, "export fn probe(arg:fn(i64 | string)->bool)->bool{return true}"},
        {UNION_CALLBACK, "export fn probe(arg:fn(string | i64)->bool)->bool{return false}"},
};

static void module_generic_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *const *order) {
    enum { BASE, RENAMED, CONSTRAINED, SUSPENDING, COUNT };
    const char *providers[] = {
        "export fn combine<T>(left:move T,right:i64)->T{return left}\n",
        "export fn combine<U>(left:move U,right:i64)->U{return left}\n",
        "export fn combine<T:Integer>(left:move T,right:i64)->T{return left}\n",
        "import time\nexport fn combine<T>(left:move T,right:i64)->T{time.sleep(1)\nreturn left}\n",
    };
    XirModuleInputs seen[COUNT][3], out[3];
    for (size_t i = 0; i < COUNT; ++i) {
        leaf.text = providers[i];
        leaf.length = strlen(leaf.text);
        XIR_OK(xir_source_module_inputs(request, &leaf, 1, order, 3, seen[i], NULL));
        if (i == BASE) continue;
        CHECK(memcmp(&seen[i][1].input, &seen[BASE][1].input, sizeof(XrFingerprint)));
        CHECK((!memcmp(&seen[i][1].surface, &seen[BASE][1].surface, sizeof(XrFingerprint))) == (i == RENAMED));
        CHECK((!memcmp(&seen[i][2].input, &seen[BASE][2].input, sizeof(XrFingerprint))) == (i == RENAMED));
        CHECK((!memcmp(&seen[i][2].surface, &seen[BASE][2].surface, sizeof(XrFingerprint))) == (i != SUSPENDING));
        CHECK((!memcmp(&seen[i][0].input, &seen[BASE][0].input, sizeof(XrFingerprint))) == (i != SUSPENDING));
    }
    module_input_cancellation(*request, order, seen[SUSPENDING], &leaf);
    const char *incomplete[] = {
        "interface Read { get()->i64 }\nexport fn extra<T:Read>(v:move T)->T{return v}\n",
        "export fn extra<T>(v:ref T)->i64{return 0}\n",
        "export fn extra<T>(v:T)->i64{return 0}\n",
        "export fn extra<T>(v:move Array<T>)->Array<T>{return v}\n",
        "export fn extra<T>(v:move T,n:i64=0)->T{return v}\n",
    };
    for (size_t i = 0; i < sizeof(incomplete) / sizeof(*incomplete); ++i) {
        char source[256];
        int n = snprintf(source, sizeof(source), "%s%s", providers[BASE], incomplete[i]);
        CHECK(n > 0 && (size_t)n < sizeof(source));
        leaf.text = source;
        leaf.length = (size_t)n;
        XrXirSourceResult accepted = {0};
        XIR_OK(xir_fixture_overlay_check(request, &leaf, 1, &accepted, NULL));
        xr_xir_compile_source_result_free(&accepted);
        memcpy(out, seen[BASE], sizeof(out));
        CHECK(xir_source_module_inputs(request, &leaf, 1, order, 3, out, NULL) == XR_XIR_UNSUPPORTED);
        CHECK(xir_source_module_interface(request, &leaf, 1, order[1], &out[1].surface, NULL) == XR_XIR_UNSUPPORTED);
        CHECK(!memcmp(out, seen[BASE], sizeof(out)));
    }
}

static void module_signature_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *const *order) {
    module_generic_inputs(request, leaf, order);
    enum { COUNT = sizeof(signature_probes) / sizeof(*signature_probes) };
    const SignatureProbe *probes = signature_probes;
    XirModuleInputs seen[COUNT][3];
    for (size_t i = 0; i < COUNT; ++i) {
        char source[512];
        int n = snprintf(source, sizeof(source),
            "export fn combine(left:i64,right:i64)->i64{return left+right}\n%s\n", probes[i].source);
        CHECK(n > 0 && (size_t)n < sizeof(source));
        leaf.text = source;
        leaf.length = (size_t)n;
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "signature interface %zu: %u: %s\n%s\n", i, status, diagnostic.message, source);
        XIR_OK(status);
        XrFingerprint direct = {0};
        XIR_OK(xir_source_module_interface(request, &leaf, 1, order[1], &direct, NULL));
        CHECK(!memcmp(&seen[i][1].surface, &direct, sizeof(direct)));
        if (probes[i].signature == UNION_ARRAYS_CHANGED || probes[i].signature == TAGS_UNION ||
            probes[i].signature == PAYLOAD_ARRAY || probes[i].signature == PAYLOAD_DECLARATION ||
            probes[i].signature == METHOD_LOAN || probes[i].signature == METHOD_SELF ||
            probes[i].signature == RECORD_NESTED || probes[i].signature == RECORD_INIT ||
            probes[i].signature == RECORD_INIT_WAIT || probes[i].signature == RECORD_DERIVE_PRIVATE ||
            probes[i].signature == RECORD_PRIVATE ||
            probes[i].signature == FIELD_WAIT_BOTH || probes[i].signature == FIELD_ERROR_A ||
            probes[i].signature == PATH_BOTH)
            module_input_cancellation(*request, order, seen[i], &leaf);
        for (size_t j = 0; j < i; ++j) {
            bool same = probes[i].signature == probes[j].signature;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)));
            CHECK(!memcmp(&seen[i][0], &seen[j][0], sizeof(XirModuleInputs)));
        }
    }
}

/* A checked importer must still respect pointer access and unsafe calls.
 * A rejected edit preserves the last published inputs. */
static void module_pointer_inputs(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char client[] = "import {probe} from \"./leaf\"\nfn read(input:Ptr<u8>)->bool{return probe(input)}\n";
    const char provider[] = "export fn probe(input:Ptr<u8>)->bool{return true}\n";
    const struct { const char *source; int line; const char *message; } rejected[] = {
        {"export fn probe(input:MutPtr<u8>)->bool{return true}\n", 2,
            "E0352: this value has another type than this place needs: `Ptr<u8>` instead of `MutPtr<u8>`"},
        {"export unsafe fn probe(input:Ptr<u8>)->bool{return true}\n", 2,
            "call to unsafe function 'probe' requires an unsafe block"},
        {"export fn probe(input:Ptr<u8>)->bool{unsafe{input[0]=1}\nreturn true}\n", 1,
            "readonly pointer cannot write memory"},
        {"export fn probe(input:Ptr<u8>)->bool{return input[0]==1}\n", 1,
            "raw pointer access requires unsafe"},
    };
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].source;
        edits[0].length = strlen(rejected[i].source);
        XirModuleInputs unchanged = original;
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
        CHECK(diagnostic.line == rejected[i].line && !strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(&original, &unchanged, sizeof(original)));
    }
}

static void module_mutable_slice_inputs(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char provider[] = "export fn probe(part:MutSlice<u8>)->bool{part[0]=42\nreturn true}\n";
    const char valid[] = "import {probe} from \"./leaf\"\nfn test(){\nvar data:Array<u8>=[3,7]\n"
        "var window:MutSlice<u8>=data[:]\nprint(probe(window))\nprint(data[0])\n}\ntest()\n";
    const char readonly[] = "import {probe} from \"./leaf\"\nfn test(){\nvar data:Array<u8>=[3,7]\n"
        "var window:Slice<u8>=data[:]\nprint(probe(window))\nprint(data[0])\n}\ntest()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    edits[1].text = readonly;
    edits[1].length = sizeof(readonly) - 1;
    XirModuleInputs unchanged = original;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 5 && diagnostic.column == 13 && !strcmp(diagnostic.message,
        "E0352: this value has another type than this place needs: `Slice<u8>` instead of `MutSlice<u8>`"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));
}

/* A direct importer can name a fixed parameter or supply the tail by
 * position. Spelling out the tail's local name must fail before publication. */
static void module_rest_labels(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char source[] = "export fn probe(head:i64,...tail:i64)->i64{return head+len(tail)}\n";
    const char valid[] = "import {probe} from \"./leaf\"\nprint(probe(head:1))\nprint(probe(1,2))\n";
    const char invalid[] = "import {probe} from \"./leaf\"\nprint(probe(head:1,tail:2))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, source, sizeof(source) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    edits[1].text = invalid;
    edits[1].length = sizeof(invalid) - 1;
    XirModuleInputs unchanged = original;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && !strcmp(diagnostic.message, "E0327: rest arguments must be positional"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));

    /* A successful import can keep its inputs across this rename. An
     * invalid call still needs the current declaration for its diagnostic. */
    const char renamed[] = "export fn probe(head:i64,...items:i64)->i64{return head+len(items)}\n";
    edits[0].text = renamed;
    edits[0].length = sizeof(renamed) - 1;
    diagnostic = (XrXirSourceDiagnostic){0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && !strcmp(diagnostic.message, "E0327: unknown named argument: `tail`"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));
    edits[1].text = valid;
    edits[1].length = sizeof(valid) - 1;
    XirModuleInputs revised;
    XIR_OK(one_module_input(request, edits, 2, main_id, &revised, NULL));
    CHECK(!memcmp(&original, &revised, sizeof(original)));
}

/* A private callback can introduce a borrowed result into the type pool
 * without changing what the module's clients see. */
static void module_parameter_revisions(XrXirSourceRequest request, XrModuleOverlayInput leaf,
    const char *const *order) {
    const char aggregate[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn inspect(input:(Map<string,Array<i64>>,Map<string,Array<i64>>))->bool{return true}\n"
        "export fn count(part:Slice<u8>,next:move string,out:ref i64)->bool{return true}\n";
    const char private_edit[] =
        "fn helper(input:fn(Slice<i64>)->Slice<i64>)->bool{return true}\n"
        "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn inspect(input:(Map<string,Array<i64>>,Map<string,Array<i64>>))->bool{return true}\n"
        "export fn count(part:Slice<u8>,next:move string,out:ref i64)->bool{return false}\n";
    XirModuleInputs original[3], revised[3];
    leaf.text = aggregate;
    leaf.length = sizeof(aggregate) - 1;
    XIR_OK(xir_source_module_inputs(&request, &leaf, 1, order, 3, original, NULL));
    module_input_cancellation(request, order, original, &leaf);
    leaf.text = private_edit;
    leaf.length = sizeof(private_edit) - 1;
    XIR_OK(xir_source_module_inputs(&request, &leaf, 1, order, 3, revised, NULL));
    CHECK(memcmp(&original[1].input, &revised[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&original[1].surface, &revised[1].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&original[2], &revised[2], sizeof(XirModuleInputs)));
}

/* Evaluating an imported function needs its implementation. The adapter's
 * direct interface inputs stay equal, but its exported array length changes
 * and the next importer must observe that new signature. */
static void module_comptime_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char two[] = "export fn width()->i64{return 2}\n";
    const char three[] = "export fn width()->i64{return 3}\n";
    const char library[] = "import {width} from \"./leaf\"\n"
        "export fn pack()->[u8; comptime width()]{return [7; comptime width()]}\n"
        "export fn head(bytes:[u8; comptime width()])->u8{return bytes[0]}\n";
    const char valid[] = "import {pack, head} from \"./adapter\"\nprint(len(pack()))\nprint(head(pack()))\n";
    const char fixed[] = "import {head} from \"./adapter\"\nprint(head([7, 8]))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, two, sizeof(two) - 1},
        {*request->authority, "adapter.xr", adapter, library, sizeof(library) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    edits[0].text = three;
    edits[0].length = sizeof(three) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));

    edits[2].text = fixed;
    edits[2].length = sizeof(fixed) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    memcpy(after, before, sizeof(before));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && diagnostic.column == 12 &&
        !strcmp(diagnostic.message, "fixed array literal element count does not match its length"));
    CHECK(!memcmp(after, before, sizeof(before)));
    edits[0].text = two;
    edits[0].length = sizeof(two) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(!memcmp(&before[2], &after[2], sizeof(XirModuleInputs)));
}

/* A publicly named result carries the provider's actual enum across
 * another module. A private edit stops at the provider. */
static void module_enum_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter, const char *other, const char *other_id) {
    const char base[] = "export enum State { Ready, Empty }\n";
    const char private_edit[] = "enum Local { Idle }\nexport enum State { Ready, Empty }\n";
    const char reorder[] = "export enum State { Empty, Ready }\n";
    const char forward[] = "import {State} from \"./leaf\"\nexport fn get()->State{return State.Ready}\n";
    const char replace[] = "import {State} from \"./unsupported\"\nexport fn get()->State{return State.Ready}\n";
    const char client[] = "import {get} from \"./adapter\"\nconst state=get()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, base, sizeof(base) - 1},
        {*request->authority, "adapter.xr", adapter, forward, sizeof(forward) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    edits[0].text = private_edit;
    edits[0].length = sizeof(private_edit) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[2], &after[2], sizeof(XirModuleInputs)));
    CHECK(!memcmp(&before[0], &after[0], sizeof(XirModuleInputs)));
    edits[0].text = reorder;
    edits[0].length = sizeof(reorder) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint)));
    XrFingerprint direct;
    XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
    CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));

    const char *switched[] = {order[0], other_id, order[2]};
    edits[0] = (XrModuleOverlayInput){*request->authority, "unsupported.xr", other, base, sizeof(base) - 1};
    edits[1].text = replace;
    edits[1].length = sizeof(replace) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, switched, 3, after, NULL));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));
}

/* Only Failure appears in the relay's signature. Changes in a nested payload
 * still reach its client, independently of local type pool indices. */
static void module_payload_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char *providers[] = {
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { value:i64 } }\n",
        "enum Local { Idle }\nexport enum Code { Id { value:i64 } }\nexport enum Failure { Bad { codes:Array<Code> } }\n",
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { value:string } }\n",
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { id:i64 } }\n",
    };
    const char relay[] = "import {Failure} from \"./leaf\"\nexport fn relay() throws(Failure){}\n";
    const char client[] = "import {relay} from \"./adapter\"\ntry! relay()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "payload interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            bool same = i == 1;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)));
        }
    }
    const struct { const char *provider, *message; } rejected[] = {
        {"export enum Failure { Bad { check:suspend fn(i64)->bool } }\n"
         "export fn wrap(input:Task<i64,Failure>)->bool{return true}\n",
         "E0358: a Task error must be Sendable: in field `check` of `Failure`, "
         "`suspend fn(i64) -> bool` is a function value, which is not Sendable"},
        {"export enum Failure { Bad { codes:Array<i64> } }\n"
         "export fn get(f:Failure)->Failure{return f}\n",
         "E0383: `f` is only borrowed here, so it cannot be returned; return a `copy`, "
         "or take the parameter over with `move`"},
    };
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].provider;
        edits[0].length = strlen(rejected[i].provider);
        XirModuleInputs preserved[3];
        memcpy(preserved, seen[0], sizeof(preserved));
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xir_source_module_inputs(request, edits, 3, order, 3, preserved, &diagnostic) == XR_XIR_BAD_TYPE);
        CHECK(!strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(preserved, seen[0], sizeof(preserved)));
    }
    puts("Enum payload changes reach the declared error of a relay and its client");
}

static void module_method_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char *providers[] = {
        "export enum State { Ready\ncode(n:i64)->i64{return n} }\n",
        "export enum State { Ready\ncode(n:i64)->i64{return n+1} }\n",
        "export enum State { Ready\ncode(other:i64)->i64{return other} }\n",
        "export enum State { Ready\ncode(n:i64)->i64{Task.yieldNow()\nreturn n} }\n",
    };
    const char relay[] = "import {State} from \"./leaf\"\nexport fn get()->State{return State.Ready}\n"
        "export fn read()->i64{return State.Ready.code(7)}\n";
    const char client[] = "import {get,read} from \"./adapter\"\nconst state=get()\nprint(read())\n";
    const char value_only[] = "import {get} from \"./adapter\"\nconst state=get()\n";
    const char invalid[] = "import {get} from \"./adapter\"\nprint(get().code(7))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3], value_before[3], value_after[3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "method interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));
        edits[2].text = value_only;
        edits[2].length = sizeof(value_only) - 1;
        XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, value_after, NULL));
        edits[2].text = client;
        edits[2].length = sizeof(client) - 1;
        if (!i) {
            memcpy(before, after, sizeof(before));
            memcpy(value_before, value_after, sizeof(value_before));
            continue;
        }
        /* A label change reaches importers of State, but a module that
         * receives only the value may not call its methods. A wait reaches
         * the client's initializer only when it actually calls read. */
        CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
        CHECK((!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint))) == (i == 1));
        CHECK((!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint))) == (i == 1));
        CHECK((!memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&value_before[0].input, &value_after[0].input, sizeof(XrFingerprint))) == (i != 3));
        CHECK(!memcmp(&value_before[0].surface, &value_after[0].surface, sizeof(XrFingerprint)));
    }
    edits[2].text = invalid;
    edits[2].length = sizeof(invalid) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    memcpy(after, before, sizeof(before));
    XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
    CHECK(status == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message, "method requires importing the module that declares its receiver type"));
    CHECK(!memcmp(before, after, sizeof(before)));
    puts("Enum method labels and suspension contracts reach exactly their importers");
}

static void module_struct_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, REORDER, LABEL, WAIT, FIELD };
    const char *providers[] = {
        "export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { value:i64 }\n",
        "export struct Item { value:i64 }\nexport struct Box { item:Item\ninit(v:Item){this.item=v} }\n",
        "export struct Box { item:Item\ninit(n:Item){this.item=n} }\nexport struct Item { value:i64 }\n",
        "export struct Box { item:Item\ninit(v:Item){Task.yieldNow()\nthis.item=v} }\nexport struct Item { value:i64 }\n",
        "export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { const value:i64 }\n",
    };
    const char relay[] = "import {Box,Item} from \"./leaf\"\nexport fn make()->Box{return Box(Item())}\n";
    const char client[] = "import {make} from \"./adapter\"\nconst p=make()\nprint(p.item.value)\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "struct interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));
        if (i == BASE) { memcpy(before, after, sizeof(before)); continue; }
        /* The client sees the nested field and the wait in make, but cannot
         * call the constructor by obtaining a value from the relay. */
        CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
        CHECK((!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint))) == (i == REORDER));
        CHECK((!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint))) == (i == REORDER));
        CHECK((!memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint))) == (i != WAIT && i != FIELD));
        CHECK((!memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint))) == (i == REORDER || i == LABEL));
        CHECK((!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint))) == (i != WAIT));
    }
    const struct { const char *provider, *relay, *message; } rejected[] = {
        {"export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { private value:i64 }\n",
            relay, "E0377: field 'value' is private: only 'Item' itself can use it"},
        {"export struct Box { item:Item\nprivate init(v:Item){this.item=v} }\nexport struct Item { value:i64 }\n",
            relay, "E0377: this constructor is private to its struct"},
        {providers[BASE], "import {Box,Item} from \"./leaf\"\nexport fn make()->Box{return Box{item:Item()}}\n",
            "a struct with `init` can only be written as a literal in its own module"},
    };
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].provider;
        edits[0].length = strlen(rejected[i].provider);
        edits[1].text = rejected[i].relay;
        edits[1].length = strlen(rejected[i].relay);
        XrXirSourceDiagnostic diagnostic = {0};
        memcpy(after, before, sizeof(before));
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_BAD_TYPE || strcmp(diagnostic.message, rejected[i].message))
            fprintf(stderr, "struct access %zu: %u: %s\n", i, status, diagnostic.message);
        CHECK(status == XR_XIR_BAD_TYPE && !strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(before, after, sizeof(before)));
    }
    puts("Struct fields, constructors and receiver authority follow checked declarations");
}

static void module_field_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, BODY, SUPPLIED, OMITTED };
    const char *providers[] = {
        "export struct Box { x:i64=1; y:i64=2 }\n",
        "fn body()->i64{return 3}\nexport struct Box { x:i64=body(); y:i64=2 }\n",
        "fn body()->i64{Task.yieldNow()\nreturn 3}\nexport struct Box { x:i64=1; y:i64=body() }\n",
        "fn body()->i64{Task.yieldNow()\nreturn 3}\nexport struct Box { x:i64=body(); y:i64=2 }\n",
    };
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->Box{return Box{y:7}}\n";
    const char client[] = "import {make} from \"./adapter\"\nconst p=make()\nprint(p.x)\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "field interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        /* Both waits change the provider's contract. Only x is omitted
         * by make, so the default for y cannot suspend this client. */
        for (size_t j = 0; j < i; ++j) {
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == (i == BODY));
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == (i == BODY));
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == (i != OMITTED));
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == (i != OMITTED));
            CHECK((!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint))) == (i != OMITTED));
        }
    }
    const char supplied_error[] = "enum Failure { Bad }\nfn fail() throws(Error)->i64{throw Failure.Bad}\n"
        "export struct Box { x:i64=1; y:i64=fail() }\n";
    const struct { const char *text, *message; } rejected[] = {
        {"enum Failure { Bad }\nfn fail() throws(Error)->i64{throw Failure.Bad}\n"
            "export struct Box { x:i64=fail(); y:i64=2 }\n",
            "E0331: escaping error exceeds the declared throws type; catch it or declare throws (uncovered: `Error`)"},
        {"export struct Box { x:i64; y:i64=2 }\n",
            "E0381: this literal must also give the fields that have no default value"},
    };
    edits[0].text = supplied_error;
    edits[0].length = sizeof(supplied_error) - 1;
    XirModuleInputs out[3], saved[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, out, NULL));
    CHECK(memcmp(&seen[BASE][2].input, &out[2].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&seen[BASE][2].surface, &out[2].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&seen[SUPPLIED][0], &out[0], sizeof(XirModuleInputs)));
    memcpy(saved, out, sizeof(saved));
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].text;
        edits[0].length = strlen(rejected[i].text);
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == XR_XIR_BAD_TYPE);
        if (strcmp(diagnostic.message, rejected[i].message))
            fprintf(stderr, "field error %zu: %s\n", i, diagnostic.message);
        CHECK(!strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(saved, out, sizeof(out)));
    }
    puts("Only omitted field defaults pass their suspension and error obligations to the caller");
}

/* A hidden field prevents a foreign literal, even when another field is
 * public. The implicit constructor can still run both initializers. */
static void module_restricted_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const struct { bool waits; const char *source; } providers[] = {
        {false, "export struct Box { x:i64; private y:i64 }\n"},
        {false, "export struct Box { x:i64=3; private y:i64=4 }\n"},
        {true, "fn pause()->i64{Task.yieldNow()\nreturn 1}\nexport struct Box { x:i64=pause(); private y:i64 }\n"},
        {true, "fn pause()->i64{Task.yieldNow()\nreturn 2}\nexport struct Box { x:i64; private y:i64=pause() }\n"},
    };
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->i64{return Box().x}\n";
    const char client[] = "import {make} from \"./adapter\"\nprint(make())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i].source;
        edits[0].length = strlen(edits[0].text);
        XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, seen[i], NULL));
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[1], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            bool same = providers[i].waits == providers[j].waits;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
        }
    }
    const char invalid[] = "import {Box} from \"./leaf\"\nexport fn make()->i64{return Box{x:1}.x}\n";
    edits[1].text = invalid;
    edits[1].length = sizeof(invalid) - 1;
    XirModuleInputs output[3];
    memcpy(output, seen[0], sizeof(output));
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, output, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message, "E0381: this literal must also give the fields that have no default value"));
    CHECK(!memcmp(output, seen[0], sizeof(output)));
    puts("Restricted literals expose only the effects of accessible constructors");
}

/* A caller can encode the result without importing its type. The relay
 * must therefore carry the declaration's JSON policy in its signature. */
static void module_json_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char record[] = "@derive(JSON)\nexport struct Box { value:i64=42; private hidden:i64=13 }\n";
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->Box{return Box()}\n";
    const char client[] = "import {make} from \"./adapter\"\nprint(make().value)\n";
    const char encode[] = "import {make} from \"./adapter\"\nprint(try! JSON.stringify(make()))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, record, sizeof(record) - 1},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs derived[3], plain[3], out[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, derived, NULL));
    edits[2].text = encode;
    edits[2].length = sizeof(encode) - 1;
    /* JSON.stringify imports the standard library's encoder. The script
     * interface is available, but its complete dependencies are not. */
    for (size_t i = 0; i < 3; ++i) {
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[i], &direct, NULL));
        if (i) CHECK(!memcmp(&direct, &derived[i].surface, sizeof(direct)));
    }
    XIR_OK(xir_source_module_inputs(request, edits, 3, order + 1, 2, out + 1, NULL));
    CHECK(!memcmp(&derived[1], &out[1], 2 * sizeof(XirModuleInputs)));
    memcpy(out, derived, sizeof(out));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(out, derived, sizeof(out)));
    edits[0].text = strchr(record, '\n') + 1;
    edits[0].length = strlen(edits[0].text);
    XrXirSourceDiagnostic checked = {0}, diagnostic = {0};
    XrXirSourceResult result = {0};
    CHECK(xir_fixture_overlay_check(request, edits, 3, &result, &checked) == XR_XIR_UNSUPPORTED);
    xr_xir_compile_source_result_free(&result);
    CHECK(!strcmp(checked.message, "E0358: this type argument does not satisfy the constraint of its parameter: "
        "JSON encoding of private fields requires @derive(JSON)"));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == checked.status);
    CHECK(diagnostic.line == checked.line && !strcmp(diagnostic.message, checked.message));
    CHECK(!memcmp(out, derived, sizeof(out)));
    edits[2].text = client;
    edits[2].length = sizeof(client) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, plain, NULL));
    CHECK(memcmp(&derived[1].surface, &plain[1].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[2].input, &plain[2].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[2].surface, &plain[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[0].input, &plain[0].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&derived[0].surface, &plain[0].surface, sizeof(XrFingerprint)));
}

/* The relay starts at an array in the middle of the recursive group.
 * Reordering definitions cannot pick a different root for a fingerprint. */
static void module_recursive_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    static const struct { const char *source; unsigned shape, reachable; } cases[] = {
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node> }\n", 0, 0},
        {"struct Local { n:i64 }\nexport struct Link { prev:Array<Node> }\n"
            "export struct Node { next:Array<Link> }\n", 0, 0},
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node>; n:i64 }\n", 1, 1},
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node?> }\n", 2, 2},
        {"export struct Node { next:Array<Node> }\nexport struct Link { prev:Array<Link> }\n", 3, 3},
        {"export struct Link { prev:Array<Link>; n:i64 }\nexport struct Node { next:Array<Node> }\n", 4, 3},
        {"export struct Node { next:Array<Link> }\n"
            "export struct Link { prev:Array<Array<Link>>; child:Array<Node> }\n", 5, 4},
        {"export struct Link { prev:Array<Array<Link>>; child:Array<Node> }\n"
            "export struct Node { next:Array<Link> }\n", 5, 4},
        /* Node reuses the nested array in Link's cycle. Another user of
         * that array cannot make its own fields reachable from Node. */
        {"export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>> }\n", 6, 5},
        {"export struct Link { prev:Array<Array<Link?>> }\n"
            "export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n", 6, 5},
        {"export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>>; n:i64 }\n", 7, 6},
        {"export struct Other { via:Array<Array<Link?>> }\n"
            "export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>> }\n", 8, 5},
        {"export struct Node { next:Array<Link> }\n@derive(JSON)\nexport struct Link { prev:Array<Node> }\n", 9, 7},
        {"export struct Node { next:Array<Node> }\n@derive(JSON)\nexport struct Link { prev:Array<Link> }\n", 10, 3},
    };
    const char relay[] = "import {Node} from \"./leaf\"\n"
        "export fn echo(t:Array<Node>)->Array<Node>{return copy t}\n";
    const char client[] = "import {echo} from \"./adapter\"\nprint(len(echo([])))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    enum { COUNT = sizeof(cases) / sizeof(*cases) };
    XirModuleInputs seen[COUNT][3];
    for (size_t i = 0; i < COUNT; ++i) {
        edits[0].text = cases[i].source;
        edits[0].length = strlen(edits[0].text);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "recursive %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            const bool same = cases[i].shape == cases[j].shape;
            const bool reachable = cases[i].reachable == cases[j].reachable;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == reachable);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == reachable);
            CHECK(!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)));
        }
    }
    puts("Only reachable recursive declarations contribute to a signature");
}

static void module_argument_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, BODY, REQUIRED, SUPPLIED, OMITTED, OMITTED_BODY, THROWS };
    const char *providers[] = {
        "export fn add(x:i64=1,y:i64=2)->i64{return x+y}\n",
        "fn f(a:i64=3)->i64{return a}\nexport fn add(x:i64=f(),y:i64=4)->i64{return x+y}\n",
        "export fn add(x:i64,y:i64=2)->i64{return x+y}\n",
        "fn f()->i64{Task.yieldNow()\nreturn 1}\nexport fn add(x:i64=f(),y:i64=2)->i64{return x+y}\n",
        "fn f()->i64{Task.yieldNow()\nreturn 2}\nexport fn add(x:i64=1,y:i64=f())->i64{return x+y}\n",
        "fn wait(n:i64=5)->i64{Task.yieldNow()\nreturn n}\nexport fn add(x:i64=5,y:i64=wait())->i64{return x+y}\n",
        ("enum Failure { Bad }\nfn f() throws(Error)->i64{throw Failure.Bad}\n"
         "export fn add(x:i64=f(),y:i64=2)->i64{return x+y}\n"),
    };
    const char relay[] = "import {add} from \"./leaf\"\nexport fn call()->i64{return add(7)}\n";
    const char client[] = "import {call} from \"./adapter\"\nprint(call())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers) / sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers) / sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "parameter defaults %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[1], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            /* The first argument is always supplied. Only the second
             * default's wait can change the relay's suspension contract. */
            const bool same = (i == BODY && j == BASE) || (i == OMITTED_BODY && j == OMITTED);
            const bool propagates = (i == OMITTED || i == OMITTED_BODY) != (j == OMITTED || j == OMITTED_BODY);
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)) != 0) == propagates);
            CHECK((memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint)) != 0) == propagates);
            CHECK((memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)) != 0) == propagates);
        }
    }
    const char omitted_error[] = "import {add} from \"./leaf\"\nexport fn call()->i64{return add()}\n";
    edits[0].text = providers[THROWS];
    edits[0].length = strlen(providers[THROWS]);
    edits[1].text = omitted_error;
    edits[1].length = sizeof(omitted_error) - 1;
    XirModuleInputs out[3];
    memcpy(out, seen[THROWS], sizeof(out));
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message,
        "E0331: escaping error exceeds the declared throws type; catch it or declare throws (uncovered: `Error`)"));
    CHECK(!memcmp(out, seen[THROWS], sizeof(out)));
    puts("Default argument effects belong to the omitted parameter and its callers");
}

/* Choosing a callback and invoking it are separate operations. An opaque
 * function result keeps the suspension bound of its declared signature. */
static void module_default_callback_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { CHOOSE = 1, INVOKE = 2 };
    static const struct { const char *code, *expression; unsigned waits; } cases[] = {
        {"fn f()->i64{return 1}", "f", 0},
        {"fn answer()->i64{return 2}", "answer", 0},
        {"fn f()->i64{Task.yieldNow();return 3}", "f", INVOKE},
        {"fn f()->i64{return 4}\nfn pick()->bool{Task.yieldNow();return true}", "pick() ? f : other", CHOOSE},
        {"fn f()->i64{Task.yieldNow();return 5}\nfn pick()->bool{Task.yieldNow();return true}",
            "pick() ? f : other", CHOOSE | INVOKE},
        {"fn f()->i64{return 6}\nfn fixed()->fn()->i64{return f}", "fixed()", 0},
        {"fn f()->i64{return 6}\nfn fixed()->suspend fn()->i64{return f}", "fixed()", INVOKE},
        {"fn f()->i64{return 7}", "true ? f : other", 0},
        {"fn f()->i64{Task.yieldNow();return 8}", "true ? other : f", INVOKE},
        {"fn f()->i64{return 1}\nfn pick()->bool{return true}", "(comptime pick()) ? f : other", 0},
        {"fn f()->i64{Task.yieldNow();return 3}\nfn pick()->bool{return true}",
            "(comptime pick()) ? other : f", INVOKE},
    };
    const char *relay[] = {
        "import {value} from \"./leaf\"\nexport fn call()->i64{return value()}\n",
        "import {value} from \"./leaf\"\nfn given()->i64{return 42}\nexport fn call()->i64{return value(given)}\n",
    };
    const char client[] = "import {call} from \"./adapter\"\nprint(call())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, NULL, 0},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    enum { COUNT = sizeof(cases) / sizeof(*cases) };
    XirModuleInputs seen[COUNT][3];
    for (unsigned supplied = 0; supplied < 2; ++supplied) {
        edits[1].text = relay[supplied];
        edits[1].length = strlen(edits[1].text);
        for (unsigned i = 0; i < COUNT; ++i) {
            char source[512];
            int length = snprintf(source, sizeof(source), "fn other()->i64{return 9}\n%s\n"
                "export fn value(cb:fn()->i64=%s)->i64{return cb()}\n", cases[i].code, cases[i].expression);
            CHECK(length > 0 && (size_t)length < sizeof(source));
            edits[0].text = source;
            edits[0].length = (size_t)length;
            XrXirSourceDiagnostic diagnostic = {0};
            XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
            if (status != XR_XIR_OK)
                fprintf(stderr, "callback default %u: %u: %s\n", i, status, diagnostic.message);
            XIR_OK(status);
            for (unsigned j = 0; j < i; ++j) {
                bool same = cases[i].waits == cases[j].waits;
                bool propagates = !supplied && (!cases[i].waits != !cases[j].waits);
                CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
                CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
                CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
                CHECK((memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)) != 0) == propagates);
                CHECK((memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint)) != 0) == propagates);
            }
        }
    }
    /* A fixed argument uses the written bound even for a synchronous
     * function reference. Its implementation cannot narrow that bound. */
    static const char *const qualifiers[] = {"escaping suspend", "suspend sendable"};
    edits[1].text = relay[0];
    edits[1].length = strlen(edits[1].text);
    for (size_t q = 0; q < sizeof(qualifiers) / sizeof(*qualifiers); ++q) {
        for (unsigned wait = 0; wait < 2; ++wait) {
            char source[256];
            int length = snprintf(source, sizeof(source), "fn f()->i64{%sreturn 1}\n"
                "export fn value(cb:%s fn()->i64=f)->i64{return cb()}\n",
                wait ? "Task.yieldNow();" : "", qualifiers[q]);
            CHECK(length > 0 && (size_t)length < sizeof(source));
            edits[0].text = source;
            edits[0].length = (size_t)length;
            XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, seen[wait], NULL));
        }
        CHECK(memcmp(&seen[0][1].input, &seen[1][1].input, sizeof(XrFingerprint)));
        CHECK(!memcmp(&seen[0][1].surface, &seen[1][1].surface, sizeof(XrFingerprint)));
        CHECK(!memcmp(&seen[0][2], &seen[1][2], sizeof(XirModuleInputs)));
        CHECK(!memcmp(&seen[0][0], &seen[1][0], sizeof(XirModuleInputs)));
    }
    puts("A default callback carries separate evaluation and invocation contracts");
}

static void module_callback_loan_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char provider[] = "export fn invoke(part:Slice<i64>,cb:fn()->i64)->i64{return cb()+part[0]}\n";
    const char relay[] = "import {invoke} from \"./leaf\"\n"
        "export fn relay(cb:fn()->i64,part:Slice<i64>)->i64{return invoke(part,cb)}\n";
    const char client[] = "import {relay} from \"./adapter\"\nvar values=[1,2,3]\nvar other=[4,5,6]\n"
        "fn change()->i64{values[0]=9;return 30}\nprint(relay(change,other[0:2]))\n";
    const char conflict[] = "import {relay} from \"./adapter\"\nvar values=[1,2,3]\nvar other=[4,5,6]\n"
        "fn change()->i64{values[0]=9;return 30}\nprint(relay(change,values[0:2]))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    memcpy(after, before, sizeof(before));
    edits[2].text = conflict;
    edits[2].length = sizeof(conflict) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 5 && diagnostic.column == 1 &&
        !strcmp(diagnostic.message, "E0382: the Slice of the module variable `values` conflicts with the call of "
            "`relay`, which changes it in `change`"));
    CHECK(!memcmp(before, after, sizeof(before)));
}

/* Calling a library function in an omitted field default propagates
 * the suspension to the constructor and to the module that invokes it. */
static void module_standard_default(const XrXirSourceRequest *request, const char *const *order,
    const char *adapter) {
    const XrModuleIdentityAuthority library = {XR_MODULE_IDENTITY_STDLIB, "time", NULL};
    char *clock = NULL;
    CHECK(xr_compile_module_identity_from_logical(request->context->resources, &library, "time/time.xr",
        &clock) == XR_MODULE_OK);
    const char *names[] = {order[0], clock, order[2]};
    const char client[] = "import {Box} from \"./adapter\"\nprint(Box().value)\n";
    const char *providers[] = {
        "import time\nfn value()->i64{time.now()\nreturn 42}\nexport struct Box { value:i64=value() }\n",
        "import time\nfn value()->i64{time.sleep(1)\nreturn 42}\nexport struct Box { value:i64=value() }\n",
    };
    XrModuleOverlayInput edits[] = {
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
        {*request->authority, "adapter.xr", adapter, NULL, 0},
    };
    XirModuleInputs seen[2][3];
    for (size_t i = 0; i < 2; ++i) {
        edits[1].text = providers[i];
        edits[1].length = strlen(providers[i]);
        XIR_OK(xir_source_module_inputs(request, edits, 2, names, 3, seen[i], NULL));
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 2, clock, &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
    }
    CHECK(!memcmp(&seen[0][1], &seen[1][1], sizeof(XirModuleInputs)));
    CHECK(memcmp(&seen[0][2].surface, &seen[1][2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&seen[0][0].input, &seen[1][0].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&seen[0][0].surface, &seen[1][0].surface, sizeof(XrFingerprint)));
    xr_compile_resources_free(clock);
}

/* The declared ordering of ByteOrder reaches a client through a result
 * type. An unrelated function signature stops at the module importing it. */
static void module_standard_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *adapter) {
    XrCompileResources *resources = request->context->resources;
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    char *root = NULL, *path = NULL, *encoding = NULL;
    CHECK(xr_realpath_owned(&policy, request->stdlib_path, &root) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, root, "encoding/encoding.xr", &path) == XR_OS_IO_OK);
    const XrModuleIdentityAuthority library = {XR_MODULE_IDENTITY_STDLIB, "encoding", root};
    CHECK(xr_compile_module_identity_from_logical(resources, &library, "encoding/encoding.xr", &encoding) == XR_MODULE_OK);
    const char *names[] = {order[0], encoding, order[2]};
    const char client[] = "import {mode} from \"./adapter\"\nconst value=mode()\n";
    const char relay[] = "import {ByteOrder} from encoding\nexport fn mode()->ByteOrder{return ByteOrder.BigEndian}\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {library, "encoding/encoding.xr", path, NULL, 0},
    };
    XirModuleInputs actual[3], single;
    XrFingerprint direct;
    XIR_OK(xir_source_module_interface(request, edits, 2, encoding, &direct, NULL));
    const char *scripts[] = {order[0], order[2]};
    XirModuleInputs imported[2];
    XIR_OK(xir_source_module_inputs(request, edits, 2, scripts, 2, imported, NULL));
    XIR_OK(one_module_input(request, edits, 2, order[2], &single, NULL));
    CHECK(!memcmp(&single, &imported[1], sizeof(single)));
    /* The generated prelude is a direct dependency of encoding. */
    XIR_OK(xir_source_module_inputs(request, edits, 2, names, 3, actual, NULL));
    CHECK(!memcmp(&actual[1].surface, &direct, sizeof(direct)));
    XIR_OK(one_module_input(request, edits, 2, encoding, &single, NULL));
    CHECK(!memcmp(&actual[1], &single, sizeof(single)));
    CHECK(!memcmp(&actual[0], &imported[0], sizeof(actual[0])));
    CHECK(!memcmp(&actual[2], &imported[1], sizeof(actual[2])));
    XirModuleInputs saved[3];
    memcpy(saved, actual, sizeof(saved));
    const struct { const char *source; unsigned surface, result; } revisions[] = {
        {"export enum ByteOrder { BigEndian, LittleEndian }\nexport fn size(n:i64=1)->i64{return n}\n", 0, 0},
        {"export enum ByteOrder { BigEndian, LittleEndian }\nexport fn size(n:i64=2)->i64{return n+1}\n", 0, 0},
        {"export enum ByteOrder { BigEndian, LittleEndian }\nexport fn size(n:i64)->i64{return n}\n", 1, 0},
        {"export enum ByteOrder { LittleEndian, BigEndian }\nexport fn size(n:i64=1)->i64{return n}\n", 2, 1},
    };
    XirModuleInputs seen[sizeof(revisions) / sizeof(*revisions)][3];
    for (size_t i = 0; i < sizeof(revisions) / sizeof(*revisions); ++i) {
        edits[2].text = revisions[i].source;
        edits[2].length = strlen(edits[2].text);
        XIR_OK(xir_source_module_inputs(request, edits, 3, names, 3, seen[i], NULL));
        XIR_OK(one_module_input(request, edits, 3, order[2], &single, NULL));
        CHECK(!memcmp(&single, &seen[i][2], sizeof(single)));
        CHECK(memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
        CHECK(memcmp(&imported[1].input, &seen[i][2].input, sizeof(XrFingerprint)));
        for (size_t j = 0; j < i; ++j) {
            bool same = revisions[i].surface == revisions[j].surface;
            bool result = revisions[i].result == revisions[j].result;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == result);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == result);
            CHECK(!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)));
        }
    }
    const char generic[] = "export enum ByteOrder { BigEndian }\nexport fn keep<T:Copyable>(v:T)->T{return copy v}\n";
    edits[2].text = generic;
    edits[2].length = sizeof(generic) - 1;
    CHECK(xir_source_module_inputs(request, edits, 3, names, 3, actual, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(saved, actual, sizeof(saved)));
    CHECK(one_module_input(request, edits, 3, order[2], &actual[2], NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(saved, actual, sizeof(saved)));
    xr_compile_resources_free(encoding);
    xr_compile_resources_free(path);
    xr_compile_resources_free(root);
}
