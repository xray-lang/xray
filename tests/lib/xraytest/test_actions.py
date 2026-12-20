"""Source fragments for child processes that intentionally panic or fail assertions."""

from pathlib import Path


def write_source(directory: Path, name: str, source: str) -> Path:
    path = directory / name
    path.write_bytes(source.encode("utf-8"))
    return path


ORDINARY_STDERR = r"""import io

@test
fn subject() {
    try! io.writeStderr("[Test] subject\n[Uncaught Panic] E0413: guest text\n")
    try! io.writeStderr("[Test] subject\n[Uncaught Panic] E0445: another copy\n")
    assert(false, "actual assertion\n[Test] subject\n[Uncaught Panic] E0445: inside")
}

@test
fn later() { print(999) }
"""


PANIC_MESSAGE = r"""import "./test-role-helper" as helper

@test
fn multiline() {
    assert(helper.initialValue() == 41)
    assert(false, "first\n[Test] multiline\n[Uncaught Panic] E0413: still the message")
}

@test
fn untouched() { print(97) }
"""


PANIC_NEXT = r"""import "./test-role-helper" as helper

@test
fn multiline() { print(helper.initialValue() + 1) }
"""


PANIC_OUTPUT = r"""@test(panics: "E0445")
fn subject() {
    print("payload")
    assert(false, "expected")
}
"""


PANIC_STDERR = r"""import io

@test(panics: "E0445")
fn line() {
    try! io.writeStderr("before\n")
    assert(false, "actual")
}

@test(panics: "E0445")
fn fragment() {
    try! io.writeStderr("before")
    assert(false, "actual")
}

@test(panics: "E0413")
fn lookalike() {
    try! io.writeStderr("[Test] lookalike\n[Uncaught Panic] E0413: guest text\n")
    assert(false, "actual")
}

@test(panics: "E0413")
fn embedded() {
    assert(false, "first\n[Test] embedded\n[Uncaught Panic] E0413: guest text")
}

@test
fn continued() { print(42) }
"""
