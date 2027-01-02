"""Programs that the test of the language server opens."""

from __future__ import annotations

# Every name that these two files declare means one thing, so that a search for the word finds its places.
PARTS = '''export open class Shape {
    sides: i64 = 1
    grow(by: i64) -> i64 {
        this.sides += by
        return this.sides
    }
}
export struct Point {
    across: i64
    down: i64
}
export enum Problem { Missing, Broken { code: i64 } }
export fn origin() -> Point { return Point{across: 0, down: 0} }
export const limit = 5
'''
NAMES = '''import "./lib/parts" as parts
import { Problem, origin } from "./lib/parts"
interface Named { title() -> string }
struct Label<T: Copyable> implements Named {
    content: T
    mark: string
    title() -> string { return this.mark }
    static blank(filler: T) -> Label<T> { return Label<T>{content: copy filler, mark: ""} }
}
class Ring extends parts.Shape implements Named {
    place: parts.Point
    links: Array<i64>? = null
    init(centre: parts.Point) {
        super()
        this.place = centre
    }
    title() -> string { return "ring" }
}
enum Level { Low, High }
type Rings = Array<Ring>
fn name_of<N: Named>(thing: N) -> string { return thing.title() }
fn fail(how: Level) throws(Problem) -> i64 {
    if (how == Level.Low) { throw Problem.Missing }
    throw parts.Problem.Broken{code: 3}
}
fn sum(...numbers: i64) -> i64 {
    var total = 0
    for (each in numbers) { total += each }
    for (at, item in numbers) { total += at * item }
    for (step in 0..parts.limit) { total += step }
    return total
}
fn code_of(problem: Problem) -> i64 {
    return match (problem) {
        Problem.Missing => 0,
        Problem.Broken{code: reason} => reason
    }
}
fn width(held: (i64 | string, i64)) -> i64 {
    return match (held) {
        (is i64 whole, 1), (is i64 whole, 2) => whole,
        (is i64 rest, _) => rest + 1,
        (is string words, _) => len(words)
    }
}
const made = Ring(origin())
var rings: Rings = [made]
var chosen: Ring? = made
chosen?.links?.push(made.place.across)
print(chosen?.place.down, made.grow(1), name_of(made), len(rings))
var count = 0
count++
count += 1
var left = 1
var right = 2
(left, right) = (right, left)
var [head, tail] = [left, right]
const text = Label<i64>.blank(7)
print("${head} 中😀 ${tail} ${text.content}", count, sum(1, 2))
fn outer() -> i64 {
    const again = fn(depth: i64) -> i64 { return depth == 0 ? 0 : again(depth - 1) }
    return again(3)
}
fn run() {
    const (sender, slots) = Channel<i64>(1)
    _ = sender.send(1)
    select {
        got from slots => { print(got) }
        after 1 => { print(outer()) }
    }
    try {
        print(fail(Level.High))
    } catch (caught) { print(code_of(caught)) }
}
run()
'''
# The other words: those of the language, those of its built-in types, and a name that several things have
WORDS = set("""_ abstract after as break class catch comptime const copy else enum export extends fn for from if import is
    implements in init interface match null open print return select static struct super this throw throws true try type
    var Array Channel Copyable i64 string len push send title""".split())

# A mistake, written as a line of its own in front of a line of NAMES. All other names keep their meaning
TYPE, CALL, LOOP, END, FIELD, ARM = ("type Rings = Array<Ring>\n", "print(chosen?.place.down, made.grow(1)",
    "    for (step in 0..parts.limit) { total += step }\n", "}\nfn code_of", "    links: Array<i64>? = null\n", "        Problem.Broken{code: reason} => reason\n")
METHOD = '    title() -> string { return "ring" }\n'
SLIPS = [
    *((TYPE, line) for line in ("fn half(", "fn half() {", "class Half {", "class Half extends", "var half: Array<", "export",
                                "enum Half { One, ", "}", 'import { half } from "./nowhere"',
                                'import { half } from "./lib/parts"', 'const half = """', "/* half", "@half", "made.",
                                "var half: parts.")),
    *((CALL, line) for line in ("made.", "made.grow(1).", "chosen?.", "var half:", "var half = made.", "print(made.")),
    *((LOOP, "    " + line) for line in ('var half: i64 = "text"', "var half =", "total.", "name_of(", "total.half()",
                                         'print("half', 'print("${total.")', "if (total", "if (total > 1) {", "half(total)",
                                         "for (half in", 'return "text"', "total = = 1", "const half = fn(x: i64) {", "[total")),
    *((END, "    " + line) for line in ("total.", "total +", "name_of(", "return match (total) {")),
    *((FIELD, "    " + line) for line in ("half: ", "half", "half: Half", "half(", "half() -> i64 {", "half() -> i64 { return }",
                                          "half: i64 = (")),
    *((ARM, "        " + line) for line in ("Problem.Missing =>", "Problem.Half => 1,", "(", "Problem.Broken{code: ")),
]

# What can stand at the `|` of such a line: all of it where a member, a field or nothing is asked for
RING, SCALAR, TEXT = "grow links place sides title", "abs checkedAdd max min toString wrappingMul", "bytes contains runes split toUpper trim"
OFFERS = [
    *((CALL, line, RING) for line in ("made.|", "made.gr|", "made.|grow(1)", "print(made.|)", "if (made.|", "chosen?.|", "rings[0].|",
                                      'print("${made.|}")', "const half = [made.|]", "const half = made.grow(made.|")),
    (CALL, "chosen?.place.|", "across down"), (CALL, "parts.|", "Point Problem Shape limit origin"),
    (CALL, "const half: parts.|", "Point Problem Shape"), (CALL, "Level.|", "High Low"), (CALL, "Level.Low.|", "name ordinal toString"),
    (CALL, "Label<i64>.|", "blank"), (CALL, "const half = parts.Point{|", "across down"), (CALL, "const half = Problem.Broken{|}", "code"),
    (CALL, "const half = parts.Point{across: 1, |}", "down"), (CALL, "match (Level.Low) { Level.| }", "High Low"),
    *((METHOD, line, RING + " half") for line in ("    half() -> i64 { return this.| }", "    half() -> i64 { this.|")),
    (METHOD, "    half() -> i64 { return super.| }", "grow sides"), (ARM, "        Problem.|", "Broken Missing"),
    (ARM, "        Problem.Broken{|} => 1,", "code"), (TYPE, "fn half<N: Named>(a: N) { a.| }", "title"),
    (TYPE, "class Half extends parts.| {}", "Point Problem Shape"), (TYPE, 'import { | } from "./lib/parts"', "Point Problem Shape limit origin"),
    (TYPE, "@|", "after_all after_each before_all before_each deprecated entry inline noinline strict test"),
    (TYPE, "@derive(|)", "Clone Eq Hash Inspect JSON Ord"), (TYPE, 'import { half } | "./lib/parts"', "from"),
    *((CALL, line, "") for line in ("1|", '"made.|"', "// made.|", "const |", "var half|: i64 = 1", "const half = fn(|")),
    *((TYPE, line, "") for line in ("fn half(|", "fn half(|a: i64) {}", "class | {}", "struct Half<|", 'import "./lib/|"', "import |")),
]
# Some of it, and some words that cannot stand there, where a name of the scope is asked for
VALUES, TYPES_ONLY = "made rings Ring Level sum origin parts Problem print len Array JSON match fn", "Named Copyable Hashable"
STATEMENTS = VALUES + " const var for if while try defer return"
SCOPES = [
    *((CALL, line, VALUES, TYPES_ONLY + " const class return grow total") for line in (
        "print(|", "const half = |", "made.grow(|)", "if (|) {}", "for (half in |", "go |", "rings[|]", "parts.Point{across: |")),
    (CALL, 'print("${1 + |}")', "made rings len", "Named total"),
    (CALL, "|", STATEMENTS + " import class enum export", "Named this super grow total init private"),
    (CALL, "await |", VALUES + " all any anySuccess", "after Named"), (CALL, "for (half |", "in", "made from of"),
    (CALL, "made.grow(1).|", SCALAR, "grow split"), (CALL, "made.title().|", TEXT, "title abs"), (CALL, '"half".|', TEXT, "abs"),
    (CALL, "JSON.|", "Value ParseError parse stringify kindOf", "jsonParse made"), (CALL, "chosen?.links?.|", "push map capacity", "jsonParse"),
    (CALL, "const half = made |", "as is", "made print"),
    *((CALL, line, "Ring Named Level Rings parts Problem Array i64 string JSON fn", "made sum print len const match") for line in (
        "const half: |", "var half: Array<|", "const half: Ring | |", "chosen = made as |")),
    *((LOOP, line, STATEMENTS + " total numbers", "step item at each thing this class import half") for line in (
        "    |", "    if (total > 1) { | }", "    if (total > 1) { total = 2 } else { |")),
    (LOOP, "    for (half in numbers) { | }", STATEMENTS + " half break continue", "step item this"),
    (END, "    |", STATEMENTS + " total numbers", "step item at each"), (METHOD, "    half(depth: i64) { | }", STATEMENTS + " this super depth", "grow links"),
    (FIELD, "    |", "init static private protected operator", "made const fn class return links"), (FIELD, "    half: |", "Ring i64 Named", "made links"),
    (ARM, "        |", "Problem Level is null", "return var reason"), (TYPE, "fn half<T>(a: |) {}", "T Ring i64 ref move", "made"),
    (TYPE, "if (limit > 1) { print(1) }\n|", "else var fn class made", "catch grow"), (TYPE, "if (true) { print(1) } else |", "if", "made"),
    (TYPE, "fn half() {\n    try { print(1) }\n    |\n}", "catch", "var return"),
    (TYPE, "fn half() {\n    var bad = = 1\n    |\n}", STATEMENTS, "catch else"),
    (TYPE, "fn half() {\n    var bad = = 1\n    var good = 1\n    return |\n}", VALUES + " good", "return var"),
    (TYPE, "fn main() { | }", "main made return", "grow"), (TYPE, "fn half<T: |>(a: T) {}", "Copyable Hashable Named", "made"), (TYPE, "fn half() |{}", "throws where", "made i64 return"),
    (TYPE, "class Half extends | {}", "Ring parts", "made fn"), (TYPE, "class Half implements | {}", "Named", "made"),
    (TYPE, "export |", "fn const class struct enum interface type open", "made Ring return if"),
    (TYPE, "enum Half { One, | }", "static init", "made const private"), (TYPE, "struct Half { a: i64; | }", "private static", "made const"),
]

# A line with a comment declares or calls something, and the comment is what the editor shows for its name
TYPES = '''enum Problem { Broken }  // enum Problem
interface Named { title() -> string }  // interface Named
class Box<T: Copyable> { it: T; init(it: T) { this.it = copy it } }  // class Box<T: Copyable>
struct Pair<A, B> { first: A }
fn same<T: Copyable & Hashable>(x: T) -> T { return copy x }  // fn same<T: Copyable & Hashable>(x: T) -> T
fn fails(x: i64) throws(Problem) -> i64 { throw Problem.Broken }  // fn fails(x: i64) throws(Problem) -> i64
fn many(a: i64, ...rest: string) -> i64 { return a }  // fn many(a: i64, ...rest: string) -> i64
fn change(a: ref i64, b: move Array<i64>) { a = len(b) }  // fn change(a: ref i64, b: move Array<i64>) -> ()
fn view(part: Slice<i64>) -> i64 { return part[0] }  // fn view(part: Slice<i64>) -> i64
fn use_named<N: Named>(x: N) -> string { return x.title() }  // fn use_named<N: Named>(x: N) -> string
const limit = 10  // const limit: i64
var mixed: i64 | string | bool = 1  // var mixed: bool | i64 | string
var nested: Map<string, Array<Set<i64>>> = {}  // var nested: Map<string, Array<Set<i64>>>
var call: fn(i64, ...string) -> i64 = many  // var call: fn(i64, ...string) -> i64
var risky: fn(i64) throws(Problem) -> i64 = fails  // var risky: fn(i64) throws(Problem) -> i64
var ends = Channel<i64>(1)  // var ends: (Sender<i64>, Receiver<i64>)
var maybe: Pair<i64, string>? = null  // var maybe: Pair<i64, string>?
var list = [1]  // var list: Array<i64>
print(list.map(fn(x) -> i64 { return x }))  // fn map(callback: fn(T) -> U) -> Array<U>
print(list.find(fn(x) -> bool { return x > 1 }))  // fn find(callback: fn(T) -> bool) -> T?
print("a,b".split(","))  // fn split(by: string, limit: i64?) -> Array<string>
print(list.contains(1))  // fn contains(value: T) -> bool
print(JSON.kindOf(try! JSON.parseValue("1")))  // fn kindOf(value: JSON.Value) -> string
'''
# The hints that an editor shows stand between « and »; without them this is the program
HINTS = '''import "./lib/shapes" as shapes
enum Problem { Broken { code: i64 } }
class Box<T> {
    it: T
    init(it: move T) { this.it = move it }
    static of(n: i64) -> Box<i64> { return Box<i64>(n) }
}
fn pair(a: i64, b: bool) throws(Problem) -> (i64, string) { return (a, "中") }
fn sum(first: i64, ...rest: i64) -> i64 { return first }
fn plain() -> Array<i64> {
    const one = 1
    const text = "中😀 ${one}"
    const sure = one > 0
    return [one]
}
const shown = Box<i64>(1)
const made«: Box<i64>» = Box(1)
const other = Box<i64>.of(1)
const square = shapes.Square{side: 2.0}
const list = [1, 2]
const squares«: Array<Square>» = [square]
const told: i64 = len(list)
var 数«: i64» = len(list) + 1  // 😀
const (number«: i64», name«: string») = try! pair(«a: »1, «b: »true)
const (_, again«: string») = try! pair(a: 1, b: true)
for (at«: i64», item«: i64» in list) { print(at + item) }
for (i in 0..3) { print(i) }
const more«: Array<i64>» = list.map((x«: i64») => x + number)
print(sum(1), sum(«first: »1, «rest: »-2, 3), sum(number, told), sum(...(1, 2)))
const found«: i64?» = list.find(fn(x: i64) -> bool { return x > 1 })
if (found != null) { const real«: i64» = found; print(real) }
try { const got«: (i64, string)» = pair(«a: »2, «b: »false); print(got) } catch (e«: Problem») {
    match (e) { Problem.Broken{code: why} => { print(why) } }
}
'''

# What is wrong, how the mistake begins, and the fix: its title, the file unless it is the same one, the text that changes and the new one
GARDEN = '''export class Plant {
    height: i64 = 0
}
export class Pot<T> {
    size: i64 = 0
}
interface Scent {}
fn water(amount: i64) -> i64 { return amount }
@derive(Eq) struct Seed { size: i64 }
enum Soil { Clay, Sand }
const depth = 3
var level = 4
export fn grow(by: ref i64) { by += 1 }
export fn look(at: i64) { print(at) }
'''
USED = 'import "./lib/garden" as garden\n'
GARDEN_FILE = "lib/garden.xr"
FIXES = [
    (USED + "class Rose extends garden.Plant {}\n", "E0350: class 'Plant' can only be extended in", "Add `open` to class `Plant`",
     GARDEN_FILE, "export class Plant", "export open class Plant"),
    (USED + "print(garden.water(1))\n", "E0503", "Export `water`", GARDEN_FILE, "fn water", "export fn water"),
    ('import { Seed } from "./lib/garden"\nprint(Seed{size: 1}.size)\n', "E0503", "Export `Seed`", GARDEN_FILE,
     "@derive(Eq) struct", "@derive(Eq) export struct"),
    (USED + "class Rose implements garden.Scent {}\n", "E0503", "Export `Scent`", GARDEN_FILE, "interface", "export interface"),
    (USED + "print(garden.depth)\n", "E0503", "Export `depth`", GARDEN_FILE, "const depth", "export const depth"),
    ("// 中😀\n\nfn f() {\n    /* 😀 */ const 数 = 1\n    数 += 1\n}\n", "E0353", "Declare `数` with `var`", None, "const 数", "var 数"),
    ("const list = [1]\nlist.push(2)\n", "E0353", "Declare `list` with `var`", None, "const list", "var list"),
    ("const count = 1\ncount++\n", "E0353", "Declare `count` with `var`", None, "const count", "var count"),
    (USED + "const size = 1\ngarden.grow(ref size)\n", "E0356", "Declare `size` with `var`", None, "const size", "var size"),
    (USED + "var size = 1\ngarden.grow(size)\n", "E0356", "Pass `size` with `ref`", None, "(size", "(ref size"),
    ("fn one(n: ref i64) { n += 1 }\nfn two(n: ref i64) { one(n) }\n", "E0356", "Pass `n` with `ref`", None, "one(n) ", "one(ref n) "),
    (USED + "var size = 1\ngarden.look(ref size)\n", "E0356", "Pass the argument without `ref`", None, "(ref size", "(size"),
    ("fn f() -> Array<i64> {\n    const list = [1]\n    return move list\n}\n", "E0356", "Return the value without `move`", None,
     "return move list", "return list"),
    ("fn f() -> i64 { return 1 }\nprint(try? f())\n", "E0336", "Remove `try?`", None, "try? f", "f"),
    ("struct Count {\n    n: i64\n    up() { this.n += 1 }\n}\n", "E0353", "Add `ref` to `up`", None, "up()", "ref up()"),
    ("// About this file\n\n// Prints\nprint(math.max(1, 2))\n", "E0351", "Import `math`", None,
     "// Prints", "import math\n\n// Prints"),
    ("@entry(main)\n\n// Runs\nfn main() { print(pass([])) }\nfn pass(all: Array<path.Path>) -> i64 { return len(all) }\n", "E0351",
     "Import `path`", None, "// Runs", "import path\n\n// Runs"),
    ("struct Mine implements toml.Writable { n: i64 }\nprint(Mine{n: 1}.n)\n", "E0351", "Import `toml`", None, "struct",
     "import toml\n\nstruct"),
    ("/* About\n   this file */\n\nconst plain = base64.Base64Options{}\n", "E0351",
     "Import `base64`", None, "const", "import base64\n\nconst"),
    ("// About this file\n" + USED + "garden.look(time.monotonic())\n", "E0351", "Import `time`", None, "import", "import time\nimport"),
    ("print（1)\n", "`（` (U+FF08) can stand only in a string or a comment", "Replace `（` with `(`", None, "（", "("),
    ('const text = "中😀"; const size：i64 = 1\n', "`：` (U+FF1A) can stand only in", "Replace `：` with `:`", None, "：", ":"),
    ("const a\u00a0= 1\n", "a space of another kind (U+00A0) can", "Replace U+00A0 with a space", None, "\u00a0", " "),
    ("const se\u200bcond = 1\n", "a character that nobody can see (U+200B) can", "Remove U+200B", None, "\u200b", ""),
    ("// 中😀\nconst 数量 = 1; print(数量 + cuonter(1))\nfn counter(n: i64) -> i64 { return n }\n", "E0351",
     "Change `cuonter` to `counter`", None, "cuonter", "counter"),
    ("fn f(list: ref Array<i64>) { list.psuh(1) }\n", "E0380", "Change `psuh` to `push`", None, "psuh", "push"),
    (USED + "garden.loko(1)\n", "E0503", "Change `loko` to `look`", None, "loko", "look"),
    ("fn grow(by: i64, times: i64) -> i64 { return by * times }\nprint(grow(1, tiems: 2))\n", "E0327", "Change `tiems` to `times`",
     None, "tiems", "times"),
    ("import maht\nprint(1)\n", "E0501", "Change `maht` to `math`", None, "maht", "math"),
    ("fn f() => i64 { return 1 }\nprint(f())\n", "use `->` before a return type", "Replace `=>` with `->`", None, "=>", "->"),
    ("fn f() -> void { }\nf()\n", "E0804", "Replace `void` with `()`", None, "void", "()"),
    ("fn f(n: i64) -> i64 {\n    return match (n) {\n        1 => 2\n        _ => 3\n    }\n}\nprint(f(1))\n",
     "expected ',' between match arms", "Add `,` after this arm", None, "1 => 2", "1 => 2,"),
]
# Nothing of this can be put right with one certain change
UNFIXED = [
    (USED + "class Big extends garden.Pot {}\n", "E0350: class 'Pot' cannot be extended here because a generic class"),
    ('import log\nclass Mine extends log.Logger {}\n', "E0350: the library does not open class"),
    (USED + "print(garden.level)\n", "E0503"), (USED + "garden.nothing()\n", "E0503"),
    ("for (i in [1]) { i = 2 }\n", "E0353"), ("export const size = 1\nsize = 2\n", "E0353"), ("fn f(a: i64) { a = 2 }\n", "E0353"),
    ("const (a, b) = (1, 2)\na = b\n", "E0353"), ("const time = 1\nprint(math)\n", "E0351"), ("nothing.at(1)\n", "E0351"),
    ("const path = 1\nfn f(a: path.Path) {}\n", "E0351"), ("fn f(a: nothing.Path) {}\n", "E0351"),
    (USED + "const size = 1\ngarden.grow(size)\n", "E0356"), (USED + "garden.grow(1)\n", "E0356"),
    ("print(“a”)\n", "`“` (U+201C) can stand only in a string or a comment"), ("const a = 1—2\n", "`—` (U+2014) can stand only in"),
]

# Each program with its mistakes: the text where one begins, what of it the mistake covers as far as the
# checker says it, and how its message begins. The names become files, so none may be a device of
# Windows, such as `nul` or `con`
PROGRAMS = {
    "optional_chain": ("var some: Array<i64>? = [1]\nsome?.push(2)\nprint(some?.reverse() == [2, 1])\n", []),
    "task_of_a_closure": ("fn work() {\n    const task = go fn() { return 1 }()\n    print(await task)\n}\nwork()\n", []),
    "open_text": ('const text = """\n    first\n    second\n', [
        ('"""\n    first\n    second\n', '"""\n    first\n    second\n', "unterminated block quoted literal")]),
    "zero_byte": ("var a = 1 // \0 {\nvar b = (\n", [("\0", "\0", "source text contains an embedded NUL")]),
    "open_quotes_in_calls": ('print("\nprint(a[r"', [
        ('"\n', '"', "a quoted string must end on the line where it starts"),
        ('r"', 'r"', "unterminated quoted literal")]),
    "native_without_a_name": ("@native fn", [("fn", "fn", "expected '(' after @native")]),
    "first_mistake_of_each_statement": ("fn one() {\n    var a = ;\n    var b = ;\n}\nfn two() -> i64 { return ) }\n", [
        (";\n    var b", ";", "expected expression"), (") }", ")", "expected expression")]),
    "two_mistakes": ('fn one() -> i64 { return "中" }\nfn two() -> i64 { return other }\n', [
        ('"中"', "", "E0352: this value has another type than this place needs: `string` instead of `i64`"),
        ("other", "", "E0351: there is no value with this name here: `other`")]),
}
