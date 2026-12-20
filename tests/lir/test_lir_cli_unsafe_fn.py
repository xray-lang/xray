"""Check who may call an unsafe function, and how, in both products."""
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc

ACCEPTED = (b"2\n42\n7\n3\n4\ncounted\n2\n0\n1\n5\ncaught\nderived\n2\n7\n10\n10\n"
            b"23\n11\n116\n71\nbody\n41\n")


def call(name):
    return f"call to unsafe function '{name}' requires an unsafe block"


def value(name):
    return f"unsafe function '{name}' cannot be used as a value; call it directly"


PLAIN = "unsafe fn plain(value: i64) -> i64 { return value }\n"
BOX = ("class Box {\n"
       "    unsafe fn read() -> i64 { return 1 }\n"
       "    static unsafe fn make() -> i64 { return 2 }\n"
       "}\n"
       "const box = Box()\n")
DERIVED = ("class Base { unsafe fn read() -> i64 { return 1 } }\n"
           "class Derived extends Base { override unsafe fn read() -> i64 { return 2 } }\n"
           "const base: Base = Derived()\n")
NAMED = "write an unsafe method as 'unsafe fn name(...)'"
LOCAL = "unsafe fn declares a module function or a method, not a local function or a function value"
OVERRIDE = "override 'read' must be unsafe exactly when the method it overrides is"

# Each program is rejected at the given place with the given message.
REJECTED = {
    # A call needs an unsafe block around the call itself.
    "call": (PLAIN + "print(plain(1))\n", "2:7", call("plain")),
    "argument": (PLAIN + "print(unsafe { plain(1) } + plain(2))\n", "2:29", call("plain")),
    "static": (BOX + "print(Box.make())\n", "6:11", call("make")),
    "method": (BOX + "print(box.read())\n", "6:11", call("read")),
    "virtual": (DERIVED + "print(base.read())\n", "4:12", call("read")),
    "struct": ("struct Point {\n    x: i64\n    unsafe fn read() -> i64 { return this.x }\n}\n"
               "const point = Point{x: 1}\nprint(point.read())\n", "6:13", call("read")),
    "enum": ("enum Level {\n    Low, High\n    unsafe fn rank() -> i64 { return 1 }\n}\n"
             "const level = Level.High\nprint(level.rank())\n", "6:13", call("rank")),
    "spawn": (PLAIN + "const task = go plain(1)\nprint(await task)\n", "2:17", call("plain")),
    "iterator": ("class Rows { unsafe fn iterator() -> Iterator<i64> { yield 1 } }\n"
                 "for (row in Rows()) { print(row) }\n", "2:1", call("iterator")),
    # Being inside an unsafe function, or inside a function that is written in
    # an unsafe block, is not enough.
    "unsafe-body": (PLAIN + "unsafe fn outer() -> i64 { return plain(1) }\n", "2:35", call("plain")),
    "closure-body": (PLAIN + "const f = unsafe { (fn() -> i64 { return plain(1) }) }\nprint(f())\n",
                     "2:42", call("plain")),
    "defer-body": (PLAIN + "fn run() { unsafe { defer { print(plain(1)) } } }\nrun()\n", "2:35", call("plain")),
    "default-argument": (PLAIN + "fn run(value: i64 = plain(1)) {}\nunsafe { run() }\n", "2:21", call("plain")),
    "field-initializer": (PLAIN + "class Holder { value: i64 = plain(1) }\nunsafe { Holder() }\n",
                          "2:29", call("plain")),
    # The call check needs the name, so no value of any function type exists.
    "value": (PLAIN + "const f = unsafe { plain }\n", "2:20", value("plain")),
    "typed-value": (PLAIN + "const f: fn(i64) -> i64 = unsafe { plain }\n", "2:36", value("plain")),
    "argument-value": (PLAIN + "fn run(f: fn(i64) -> i64) {}\nunsafe { run(plain) }\n", "3:14", value("plain")),
    "static-value": (BOX + "const f = unsafe { Box.make }\n", "6:24", value("make")),
    "method-value": (BOX + "const f = unsafe { box.read }\n", "6:24", value("read")),
    "virtual-value": (DERIVED + "const f = unsafe { base.read }\n", "4:25", value("read")),
    # Another module is no different.
    "imported-call": ('import { peek } from "./provider"\nprint(peek(1))\n', "2:7", call("peek")),
    "imported-alias": ('import { peek as look } from "./provider"\nprint(look(1))\n', "2:7", call("peek")),
    "qualified-call": ('import "./provider"\nprint(provider.peek(1))\n', "2:16", call("peek")),
    "imported-static": ('import { Counter } from "./provider"\nprint(Counter.origin())\n', "2:15", call("origin")),
    "imported-method": ('import { Counter } from "./provider"\nprint(Counter(1).advance(1))\n',
                        "2:18", call("advance")),
    "imported-value": ('import { peek } from "./provider"\nconst f = unsafe { peek }\n', "2:20", value("peek")),
    "memory-call": ("import mem\nfn run() {\n    var buffer = mem.Buffer(4)\n"
                    "    mem.set(buffer.borrowPtr(), 65, 1000000)\n}\nrun()\n", "4:9", call("set")),
    # A caller that only sees the interface or the base could not know.
    "implements": ("interface Readable { read() -> i64 }\n"
                   "class Box implements Readable { unsafe fn read() -> i64 { return 1 } }\n",
                   "2:43", "unsafe method 'read' cannot implement an interface requirement"),
    "interface-method": ("interface Readable { unsafe fn read() -> i64 }\n", "1:29",
                         "an interface method cannot be unsafe"),
    "override-adds": ("class Base { read() -> i64 { return 1 } }\n"
                      "class Derived extends Base { override unsafe fn read() -> i64 { return 2 } }\n",
                      "2:49", OVERRIDE),
    "override-drops": ("class Base { unsafe fn read() -> i64 { return 1 } }\n"
                       "class Derived extends Base { override read() -> i64 { return 2 } }\n", "2:39", OVERRIDE),
    # Places the marker cannot stand.
    "test-function": ("@test\nunsafe fn check() {}\n", "2:11", "test functions and hooks cannot be unsafe"),
    "local-function": ("fn run() {\n    unsafe fn inner() {}\n}\n", "2:5", LOCAL),
    "function-value": ("const f = unsafe fn() -> i64 { return 1 }\n", "1:11", LOCAL),
    "constructor": ("class Box { unsafe fn init() {} }\n", "1:23", "unsafe fn requires a named method"),
    "field": ("class Box { unsafe fn value: i64 = 1 }\n", "1:28", "unsafe fn requires a method parameter list"),
    "bare-class-method": ("class Box { unsafe read() -> i64 { return 1 } }\n", "1:13", NAMED),
    "bare-struct-method": ("struct Box { unsafe read() -> i64 { return 1 } }\n", "1:14", NAMED),
    "bare-enum-method": ("enum Level { Low, High\n unsafe rank() -> i64 { return 1 } }\n", "2:2", NAMED),
    "order": ("nosuspend unsafe fn run() {}\n", "1:11", "write 'unsafe' before 'nosuspend'"),
    "twice": ("unsafe unsafe fn run() {}\n", "1:8", "a function modifier may be written only once"),
}


def main():
    cli, repo = (Path(arg).resolve() for arg in sys.argv[1:])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(repo / "stdlib"), NO_COLOR="1")
    fixtures = repo / "tests/fixtures/lir_cli/unsafe_fn"
    failures = []

    with TemporaryDirectory(prefix="xray-unsafe-fn-") as temp:
        work = Path(temp).resolve()

        def checked(command):
            result = proc.run(command, cwd=work, env=env, timeout=60)
            assert result.ok, (result.argv, result.returncode, result.stdout, result.stderr)
            return result

        def accepted(source, name):
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            checked([cli, "check", source])
            checked([cli, "build", source, "-o", executable])
            for command in ([cli, "run", source], [executable]):
                assert checked(command).stdout == ACCEPTED, command

        for name in ("provider.xr", "accepted.xr"):
            shutil.copyfile(fixtures / name, work / name)
        accepted(work / "accepted.xr", "accepted")
        # Formatting keeps the marker, so the formatted program means the same.
        formatted = work / "formatted"
        formatted.mkdir()
        for name in ("provider.xr", "accepted.xr"):
            shutil.copyfile(fixtures / name, formatted / name)
            checked([cli, "fmt", formatted / name])
            checked([cli, "fmt", "--check", formatted / name])
        accepted(formatted / "accepted.xr", "formatted-program")

        for name, (text, place, message) in REJECTED.items():
            source = work / f"{name}.xr"
            source.write_text(text, encoding="utf-8", newline="\n")
            result = proc.run([cli, "check", source], cwd=work, env=env, timeout=60)
            expected = f":{place}: error: {message}"
            first = result.stderr.decode("utf-8", "replace").splitlines()[:1]
            if result.timed_out or result.ok or not first or not first[0].endswith(f"{name}.xr{expected}"):
                failures.append((name, expected, result.returncode, result.stdout, result.stderr))
    for failure in failures:
        print(*failure, sep="\n  ", file=sys.stderr)
    assert not failures, f"{len(failures)} of {len(REJECTED)} rejections differ"


if __name__ == "__main__":
    main()
