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
'''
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
