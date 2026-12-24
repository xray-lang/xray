/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef BODY_FIXTURE_H
#define BODY_FIXTURE_H
static const char body_control[]="interface Sum { sum(first:i64,last:i64)->i64 }\nstruct Calc implements Sum {\n    base:i64\n    init(base){this.base=base}\n    sum(first:i64,last:i64)->i64{return this.base+first+last}\n}\nstruct Box<T> {first:T;last:T;init(first,last){this.first=first;this.last=last}}\nfn via<T:Sum>(value:T,pair:(i64,i64))->i64{return value.sum(...pair)}\nfn product(first:i64,last:i64)->i64{return first*10+last}\nfn bump(value:ref i64,amount:i64)->i64{value=value+amount;return value}\nfn calc(a:i64,b:i64=2,c:i64=3)->i64{return a*100+b*10+c}\nfn dispatch()->i64{\n    const box=Box<i64>(...(3,7));const calc=Calc(5);const callback=product;const method=calc.sum\n    return box.first*10000+box.last*1000+via(calc,(11,13))*100+callback(...(17,19))+method(...(1,2))\n}\nfn references()->i64{\n    var value:i64=3;const first=bump(ref value,...(7,));const callback=bump\n    const second=callback(ref value,...(11,));return first*100+second\n}\nclass Counter {\n    value:i64\n    init(value:i64){this.value=value}\n    change(){bump(ref this.value,2)}\n}\nfn local()->i64{\n    var data=[3,5];data[1]=7;data[0]=data[0]+2\n    var count:i64=1;count+=data[0]+data[1]\n    const pair=(count,2);const (a,b)=pair\n    {const count=40;print(count)}\n    return a+b\n}\nvar state=Counter(4)\nprint(dispatch())\nprint(references())\nprint(calc(...(1,4))+calc(2,...())+calc(...(3,4,5)))\nstate.change()\nprint(state.value)\nprint(local())\nvar text=\"owned\";const retained=text;text=\"next\";print(retained);print(text)\n";
static const char body_expected[]="40097\n1021\n711\n6\n40\n15\nowned\nnext\n";
static const char body_original_expected[]="literal!\nnamed!\nnamed\nbuilt!!\nbuilt!\nsecond/\nchain!!\nloop!\n";
static const char body_handlers[]=
    "enum E{Bad{value:i64},Other}\n"
    "fn possible() throws(E){}\n"
    "fn named(n:i64)->i64{var outer:i64=11;try{print(10/n)}catch panic(outer){print(outer.code)};outer=outer+1;return outer}\n"
    "fn anonymous(n:i64)->i64{var outer:i64=22;try{print(10/n)}catch panic{const outer=31;print(outer)};outer=outer+1;return outer}\n"
    "fn live()->i64{var outer:i64=4;try{throw E.Bad{value:7}}catch(E.Bad{value:outer}){print(outer)}catch(e){print(998)};outer=outer+1;return outer}\n"
    "fn dead()->i64{var outer:i64=40;try{possible()}catch(E.Bad{value:outer}){const checked:i64=outer;print(999)}catch(outer:E){const checked:E=outer;print(998)};outer=outer+1;return outer}\n"
    "fn consumed()->i64{var outer:i64=50;try{throw E.Other}catch(outer){print(2)}catch(E.Bad{value:outer}){print(997)};outer=outer+1;return outer}\n"
    "fn quiet()->i64{var outer:i64=61;try{}catch panic{const outer=999;print(outer)};outer=outer+1;return outer}\n"
    "print(named(0));print(anonymous(0));print(named(2));print(live());print(dead());print(consumed());print(quiet())\n";
static const char body_handlers_expected[]="420\n12\n31\n23\n5\n12\n7\n5\n41\n2\n51\n62\n";
static const char body_handler_bad_type[]="fn bad(){try{}catch panic(p){const value:i64=p}}\nbad()\n";
static const char body_handler_bad_name[]="enum E{Bad{value:i64}}\nfn bad(){try{}catch(E.Bad{value}){print(missing)}}\nbad()\n";
static const char body_handler_bad_type_expected[]="9 1 46 E0352: this value has another type than this place needs\n";
static const char body_handler_bad_name_expected[]="9 2 41 E0351: there is no value with this name here\n";
static const char body_generic_comptime[]=
    "fn make<T>()->i64{return comptime {const v:Array<T>=[];len(v)+42}}\nexport fn run()->i64{return make<i8>()+make<string>()-42}\n"
    "print(run())\n";
static const char body_generic_comptime_expected[]="42\n";
static const char body_core_calls[]="assert(true)\nassertEqual(6*7,42)\nassertPanics(fn(){assert(false)})\nprint(42)\n";
static const char body_core_calls_expected[]="42\n";
static const char body_inferred_callables[]=
    "fn answerValue()->i64{return 21}\n"
    "fn savedValue(f:fn()->i64)->i64{var target=f;return target()}\n"
    "fn destructureValue(f:fn()->i64)->i64{var (left,right)=(f,f);return left()+right()}\n"
    "fn annotatedValue(f:fn()->i64)->i64{const saved=f;var target:fn()->i64=saved;return target()}\n"
    "print(savedValue(answerValue))\nprint(destructureValue(answerValue))\nprint(annotatedValue(answerValue))\n";
static const char body_inferred_callables_expected[]="21\n42\n21\n";
static const char body_uses[]="fn nothing() {}\r\nfn sample()->i64 {\r\n    var total:i64=2\r\n    const add=fn(amount:i64)->i64 {total=total+amount;return total}\r\n    const alias=add\r\n    print(add(3));print(alias(4))\r\n    const unit=nothing();const retained=unit;var state:()=retained;state=nothing()\r\n    const another=state\r\n    var data=[1,2,3]\r\n    const mapped=data.map(fn(x:i64)->i64{return x*2})\r\n    var sum:i64=0\r\n    for (item in mapped) {sum=sum+item}\r\n    const pair=(sum,4)\r\n    return match (pair) {(first,last)=>first+last,}\r\n}\r\nprint(sample())\r\n";
static const char body_uses_expected[]="5\n9\n16\n";
static const char body_places[]="struct Pair {first:i64;last:i64;init(first,last){this.first=first;this.last=last}}\r\nclass Counter {first:i64;last:i64;init(first:i64,last:i64){this.first=first;this.last=last}}\r\nfn bump(value:ref i64,amount:i64)->i64 {value=value+amount;return value}\r\nfn exercise() {\r\n    var pair=Pair(2,5);pair.last+=3;pair.first=pair.last+1\r\n    const changed=bump(ref pair.last,4)\r\n    var data=[10,20,30];var index:i64=0\r\n    const next=fn()->i64 {const selected=index;index=index+1;return selected}\r\n    bump(ref data[next()],3);data[next()]=7;data.set(2,5)\r\n    const read=data.get(2);const object=Counter(1,4)\r\n    object.last+=2;bump(ref object.last,3)\r\n    print(pair.first);print(changed);print(data[0]);print(data[1]);print(read);print(index);print(object.first);print(object.last)\r\n}\r\nexercise()\r\n";
static const char body_places_expected[]="9\n12\n13\n7\n5\n2\n1\n9\n";
static const char body_callback[]="var count:i64=0\nfn mark()->i64{count=count+1;return count}\nfn identity<T>(value:T,marker:i64)->T{print(marker);return value}\nconst values=[1,2,3]\nconst mapped=values.map(identity(fn(value:i64)->i64{return value+10},mark()))\nprint(mapped[0])\nprint(mapped[2])\nprint(count)\n";
static const char body_callback_expected[]="1\n11\n13\n1\n";
static const char body_callback_family[]="var calls:i64=0\nfn mark()->i64{calls=calls+1;return calls}\nfn choose<T>(value:T,order:i64)->T{print(order);return value}\nconst values=[1,2,3]\nconst mapped=values.map(choose(fn(x:i64)->i64{return x*2},mark()))\nprint(mapped[2])\nconst filtered=values.filter(choose(fn(x:i64)->bool{return x>1},mark()))\nprint(filtered[0])\nprint(values.reduce(choose(fn(a:move i64,x:i64)->i64{return a+x},mark()),10))\nvalues.forEach(choose(fn(x:i64){print(x+10)},mark()))\nprint(values.find(choose(fn(x:i64)->bool{return x==2},mark()))??0)\nprint(values.findIndex(choose(fn(x:i64)->bool{return x==3},mark())))\nprint(values.every(choose(fn(x:i64)->bool{return x>0},mark())))\nprint(values.some(choose(fn(x:i64)->bool{return x==3},mark())))\nprint(calls)\n";
static const char body_callback_family_expected[]="1\n6\n2\n2\n3\n16\n4\n11\n12\n13\n5\n2\n6\n2\n7\ntrue\n8\ntrue\n8\n";
typedef struct BodyRefusal {const char *name,*source,*output;} BodyRefusal;
static const BodyRefusal body_refusals[]={
{"annotation","var value:i64=\"bad\"\n","9 1 15 E0352: this value has another type than this place needs\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"assignment","var value=1\nvalue=\"bad\"\n","9 2 1 E0352: this value has another type than this place needs\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"immutable","const value=1\nvalue=2\n","9 2 1 E0353: only a `var` can be assigned to\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"index-compound","var data=[1,2]\ndata[0]+=2\n","3 2 10 compound assignment only for variables or member access\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"index-key","var values=[1,2]\nvalues[\"bad\"]=3\n","9 2 8 E0352: this value has another type than this place needs\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"index-value","var values=[1,2]\nvalues[0]=\"bad\"\n","9 2 11 E0352: this value has another type than this place needs\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"read-access","fn take(value:i64){}\nvar value=1\ntake(ref value)\n","9 3 1 E0356: this parameter only reads its argument: pass it without `ref` or `move`\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"ref-access","fn bump(value:ref i64){value=2}\nvar value=1\nbump(value)\n","9 3 6 E0356: a ref parameter requires a ref argument\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"ref-alias","fn both(a:ref i64,b:ref i64){}\nvar value=1\nboth(ref value,ref value)\n","9 3 20 E0382: ref arguments of one call must not alias\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"ref-const","fn bump(value:ref i64){}\nconst value=1\nbump(ref value)\n","9 3 10 E0356: a ref argument must be a `var`, or a field or element of one\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"callback-parameter","fn identity<T>(x:T)->T{return x}\nconst values=[1,2]\nconst result=values.map(identity(fn(x:string)->i64{return 1}))\n","9 3 25 E0352: a parameter of the function has another type than this place gives it\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"callback-mode","fn add(acc:i64,x:i64)->i64{return acc+x}\nconst values=[1,2]\nconst result=values.reduce(add,0)\n","9 3 28 a parameter of the function must be declared 'move': this place hands the value over\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"callback-result","fn identity<T>(x:T)->T{return x}\nconst values=[1,2]\nconst result=values.filter(identity(fn(x:i64)->i64{return x}))\n","9 3 37 E0352: the function returns another type than this place needs\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"callback-arity","fn identity<T>(x:T)->T{return x}\nconst values=[1,2]\nconst result=values.map(identity(fn()->i64{return 1}))\n","9 3 21 E0352: the function takes a different number of parameters than this place gives it\r\nComplete body original Source and producer/result retirement PASS\r\n"},
{"callback-noncallable","fn identity<T>(x:T)->T{return x}\nconst values=[1,2]\nconst result=values.map(identity(3))\n","9 3 21 a function is required here\r\nComplete body original Source and producer/result retirement PASS\r\n"}
};
#endif // BODY_FIXTURE_H
