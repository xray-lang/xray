#!/usr/bin/env python3
"""Pass random callbacks through random functions, and check the rules of waiting.

A function whose stored type is `fn` never waits, so nothing that waits may reach
it: not a callback that it calls, and not one that a closure captures and calls.
A callback parameter that no such type reads may wait, and then its caller does.
Each program is worked out here twice: which functions wait and what every
callback must keep to, and the numbers that the program prints. Every program is
legal, except that `--illegal` adds one call that passes a waiting function to a
parameter that must not wait; the compiler has to refuse exactly those.
"""
import argparse
import os
import pathlib
import random
import subprocess
import sys
import tempfile

PRELUDE = """fn worker(n: i64) -> i64 { return n }
fn size(text: string) -> i64 { return len(text) }
struct Holder {
    base: i64
"""


class Value:
    """A function value: how to write it, what it answers, and when it waits."""
    def __init__(self, text, kind, answer, waits=False, calls=(), captured=True, stored=False):
        self.text, self.kind, self.answer = text, kind, answer
        self.waits, self.calls = waits, frozenset(calls)  # CALLS: the parameters whose waiting decides
        self.captured = captured                          # a closure may capture it
        self.stored = stored                              # its type says that it never waits


class Function:
    def __init__(self, name, kinds, method):
        self.name, self.kinds, self.method = name, kinds, method
        self.waits, self.calls, self.requires = False, set(), set()
        self.defaults, self.answer, self.lines = {}, None, []


def result_type(kind):
    return "i64" if kind == "number" else "string"


def as_number(kind, call):
    return call if kind == "number" else f"size({call})"


class Body:
    """Writes one function. ANSWER functions take the list of callback answers."""
    def __init__(self, rng, functions, function):
        self.rng, self.functions, self.function = rng, functions, function
        self.scope = [Value(f"p{i}", kind, lambda args, i=i: args[i]() if callable(args[i]) else args[i], calls=[i])
                      for i, kind in enumerate(function.kinds)]
        self.names = 0

    def require(self, value):
        """VALUE reaches a place that never waits."""
        self.function.requires |= value.calls

    def term(self, depth, never, inside):
        """One summand: its text, its answer, whether it waits, and the parameters that decide."""
        rng = self.rng
        choice = rng.random()
        values = [v for v in self.scope if (v.captured or not inside) and not (never and v.waits)]
        if choice < 0.4 and values:
            value = rng.choice(values)
            return as_number(value.kind, f"{value.text}()"), self.number(value), value.waits, set(value.calls)
        if choice < 0.8 and self.functions and depth:
            callee = rng.choice(self.functions)
            return self.call(callee, depth - 1, never, inside)
        if choice < 0.88 and not never:
            n = rng.randrange(1, 9)
            return f"await go worker({n})", lambda args: n, True, set()
        n = rng.randrange(1, 9)
        return str(n), lambda args: n, False, set()

    @staticmethod
    def number(value):
        return (lambda args: value.answer(args)) if value.kind == "number" else (lambda args: len(str(value.answer(args))))

    def call(self, callee, depth, never, inside):
        texts, answers, waits, calls = [], [], callee.waits, set()
        if never and callee.waits:
            return "1", lambda args: 1, False, set()
        for p, kind in enumerate(callee.kinds):
            if p in callee.defaults and p == len(callee.kinds) - 1 and self.rng.random() < 0.3:
                default = callee.defaults[p]
                if p in callee.calls:
                    if never and default.waits:
                        return "1", lambda args: 1, False, set()
                    waits |= default.waits
                answers.append(default.answer)
                continue
            sync = p in callee.requires or (never and p in callee.calls)
            value = self.value(kind, depth, sync, inside)
            if p in callee.requires:
                self.require(value)
            elif p in callee.calls:
                waits |= value.waits
                calls |= value.calls
            texts.append(value.text)
            answers.append(value.answer)
        prefix = f"Holder{{ base: 3 }}.{callee.name}" if callee.method else callee.name
        answer = callee.answer
        return (f"{prefix}({', '.join(texts)})", lambda args: answer([lambda a=a: a(args) for a in answers]), waits, calls)

    def value(self, kind, depth, sync, inside):
        """A function value for a parameter or a variable. SYNC: it must not wait."""
        known = [v for v in self.scope if v.kind == kind and (v.captured or not inside) and not (sync and v.waits)]
        if known and self.rng.random() < 0.5:
            return self.rng.choice(known)
        return self.closure(kind, depth, sync)

    def closure(self, kind, depth, sync):
        terms = [self.term(depth, sync, True) for _ in range(self.rng.randrange(1, 3))]
        total = " + ".join(t[0] for t in terms)
        answers = [t[1] for t in terms]

        def answer(args):
            number = sum(a(args) for a in answers)
            return number if kind == "number" else number * 1111
        body = total if kind == "number" else f"string(({total}) * 1111)"
        calls = set().union(*(t[3] for t in terms))
        return Value(f"fn() -> {result_type(kind)} {{ return {body} }}", kind, answer, any(t[2] for t in terms), calls)

    def local(self):
        """A variable that holds a function."""
        rng, lines = self.rng, self.function.lines
        kind, name = rng.choice(["number", "number", "text"]), f"v{self.names}"
        self.names += 1
        form = rng.choice(["open", "stored", "stored", "declared", "changed"])
        value = self.value(kind, 2, form == "stored", False)
        written = f"fn() -> {result_type(kind)}"
        if form == "stored":
            self.require(value)
            lines.append(f"const {name}: {written} = {value.text}")
            made = Value(name, kind, value.answer, stored=True)
        elif form == "declared":
            lines.append(f"const {name}: suspend {written} = {value.text}")
            made = Value(name, kind, value.answer, True)
        elif form == "open":
            lines.append(f"const {name} = {value.text}")
            made = Value(name, kind, value.answer, value.waits, value.calls, stored=value.stored)
        else:
            other, first = self.value(kind, 2, value.stored, False), rng.random() < 0.5
            if value.stored:
                self.require(other)
            lines.append(f"var {name} = {value.text}")
            lines.append(f"if ({'true' if first else 'total < -1'}) {{ {name} = {other.text} }}")
            made = Value(name, kind, other.answer if first else value.answer, value.waits or other.waits,
                         frozenset() if value.stored else value.calls | other.calls, captured=False, stored=value.stored)
        self.scope.append(made)

    def adder(self):
        """A stored closure that also changes a variable of the function."""
        name, value = f"v{self.names}", self.closure("number", 2, True)
        self.names += 1
        self.require(value)
        body = value.text[len("fn() -> i64 { return "):-2]
        self.function.lines += [f"const {name}: fn() -> i64 = fn() -> i64 {{ total += {body}; return total }}",
                                f"_ = {name}() + {name}()"]
        return lambda args, total: total + 2 * value.answer(args)

    def write(self):
        function, steps = self.function, []
        function.lines.append("var total = 0")
        for _ in range(self.rng.randrange(2, 6)):
            choice = self.rng.random()
            if choice < 0.45:
                self.local()
            elif choice < 0.55:
                steps.append(self.adder())
            else:
                text, answer, waits, calls = self.term(2, False, False)
                function.waits |= waits
                function.calls |= calls
                function.lines.append(f"total += {text}")
                steps.append(lambda args, total, answer=answer: total + answer(args))
        function.lines.append("return total")

        def run(args):
            total = 0
            for step in steps:
                total = step(args, total)
            return total
        function.answer = run
        function.strict = not function.waits and self.rng.random() < 0.2
        if function.strict:
            function.requires |= function.calls
        function.calls -= function.requires


def random_function(rng, functions, name):
    method = rng.random() < 0.25
    function = Function(name, [rng.choice(["number", "number", "text"]) for _ in range(rng.randrange(1, 4))], method)
    Body(rng, functions, function).write()
    last = len(function.kinds) - 1
    if rng.random() < 0.3:
        outer = Body(rng, functions, Function("", [], False))
        function.defaults[last] = outer.closure(function.kinds[last], 1, last in function.requires)
    return function


def written_function(function):
    formals = [f"p{i}: fn() -> {result_type(kind)}" + (f" = {function.defaults[i].text}" if i in function.defaults else "")
               for i, kind in enumerate(function.kinds)]
    head = "" if function.method else "fn "
    lines = [f"{head}{function.name}({', '.join(formals)}) -> i64 {{"] + ["    " + line for line in function.lines] + ["}"]
    if function.strict:
        lines.insert(0, "@strict(suspend)")
    return "\n".join("    " + line for line in lines) if function.method else "\n".join(lines)


def random_program(rng, illegal):
    functions = []
    for i in range(rng.randrange(2, 6)):
        functions.append(random_function(rng, functions, f"f{i}"))
    text = [PRELUDE + "\n".join(written_function(f) for f in functions if f.method) + "\n}"]
    text += [written_function(f) for f in functions if not f.method]
    expected = []
    top = Body(rng, functions, Function("", [], False))
    for function in functions + functions:
        call, answer, _, _ = top.call(function, 2, False, True)
        text.append(f"print({call})")
        expected.append(str(answer([])))
    if illegal:
        strict = [f for f in functions if f.requires]
        if not strict:
            return None
        function = rng.choice(strict)
        broken = rng.choice(sorted(function.requires))
        arguments = [f"fn() -> {result_type(kind)} {{ return {'await go worker(1)' if p == broken else '1'} }}"
                     if kind == "number" else
                     f"fn() -> string {{ return {'string(await go worker(1))' if p == broken else 'string(1)'} }}"
                     for p, kind in enumerate(function.kinds)]
        prefix = f"Holder{{ base: 3 }}.{function.name}" if function.method else function.name
        text.append(f"print({prefix}({', '.join(arguments)}))")
    return "\n".join(text) + "\n", "\n".join(expected) + "\n"


def run(command):
    try:
        return subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=300)
    except subprocess.TimeoutExpired as late:
        return subprocess.CompletedProcess(command, -999, late.stdout or b"", late.stderr or b"")


def judge(done, expected, illegal):
    """What is wrong with one result, or None."""
    said = done.stderr.decode("utf-8", "replace")
    if illegal:
        return None if done.returncode == 1 and "error: E0385" in said else "a program that breaks a promise is not refused"
    if done.returncode == 0 and done.stdout.decode("utf-8", "replace").replace("\r\n", "\n") == expected:
        return None
    return f"exit {done.returncode}: {said.strip()[-400:] or done.stdout[-200:]!r}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", required=True)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--count", type=int, default=10)
    parser.add_argument("--native", type=int, default=0, metavar="N", help="also build every N-th program")
    parser.add_argument("--illegal", type=int, default=0, metavar="N", help="break a promise in every N-th program")
    parser.add_argument("--keep", type=pathlib.Path, help="directory for the programs that disagree")
    options = parser.parse_args()
    xray, wrong = os.path.abspath(options.xray), 0
    with tempfile.TemporaryDirectory(prefix="xray-callbacks-") as directory:
        source, product = pathlib.Path(directory, "program.xr"), pathlib.Path(directory, "program.exe")
        for seed in range(options.seed, options.seed + options.count):
            illegal = bool(options.illegal) and seed % options.illegal == 0
            made = random_program(random.Random(seed), illegal)
            if made is None:
                continue
            text, expected = made
            source.write_text(text, encoding="utf-8")
            if illegal:
                results = [("check", run([xray, "check", str(source)]))]
            else:
                results = [("vm", run([xray, "run", str(source)]))]
            if not illegal and options.native and seed % options.native == 0:
                built = run([xray, "build", "--native", str(source), "-o", str(product)])
                results.append(("native", run([str(product)]) if built.returncode == 0 else built))
            for backend, done in results:
                reason = judge(done, expected, illegal)
                if reason is None:
                    continue
                wrong += 1
                print(f"seed {seed} {backend}: {reason}", flush=True)
                if options.keep:
                    options.keep.mkdir(parents=True, exist_ok=True)
                    (options.keep / f"seed{seed}.xr").write_text(text, encoding="utf-8")
                    (options.keep / f"seed{seed}.expected").write_text(expected, encoding="utf-8")
    print(f"{options.count} programs, {wrong} wrong answers")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
