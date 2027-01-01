"""Run every program that states its own result.

A folder below tests/fixtures, tests/diff/cases or demos with a cases.json holds one program for each case, or names the program of
a case in `source`. A case states what the program does, and each backend has to do
exactly that: the register VM through `xray run`, and native code. Native code is
built the way `xray build` builds it, many programs to one executable.

  exit, stdout, stderr      The result; 0 and no output unless stated. In stderr
                            {source} stands for the path of the program and {folder}
                            for the path of its folder with a separator, in stdout
                            {work} for the directory that it runs in.
  source_error              The checker refuses the program with exactly this text, in
                            which {source} and {folder} mean the same as in stderr.
                            The path of the program goes before a text that starts
                            with a place.
  lowering_error            No backend can compile the program yet, with this error.
                            {stdlib}/MODULE/FILE is a place in the standard library.
  set_env, unset_env        Environment variables to set and to remove.
  stdout_pattern            A regular expression for the whole output, where the order
                            of tasks shows in it.
  stderr_pattern            The same for the error output, where a place in the library
                            would change with every edit there.
  arguments                 Arguments of the program.
  stdin                     Its input; empty unless stated.
  stdin_hex, stdout_hex     Input and output that are no text.
  posix                     Windows has no such commands or signals.
  stdlib_module             The program is appended to this library module and runs through its
                            exported function `probe`. {source} means its own part.
  library_copy              The program runs beside a copy of this library folder, whose
                            private files it imports.
  c_count                   Exact number of occurrences in the C of a release build.
  trace                     The frames of the VM stack trace, on request.
  record_times              A time in the output stands for any time.
  files, final              Texts of files before the run and after it, where a name that
                            ends with / is a directory. `final` need not name them all.
  seed_hex, final_hex       The same in hexadecimal, and `final_hex` is the whole list;
                            `absent` lists paths that must not appear.
  directory                 Run in a directory of this name; "deleted" is gone by then.
  directory_link            [target, link]: a directory and a link to it.
  temp_directories          The number of empty temporary directories it leaves.
  udp_peer                  Variable that names the port of a peer for datagrams.

A program that starts tasks or waits also runs with a single worker, which shows a wait
that only another worker could end. The programs of CONCURRENCY run --rounds more times
on each backend, or for --minutes, each time with another worker count and another
scheduler seed. The language promises no order for the start or the end of tasks, so
what such a program states has to hold for every schedule. A case that pins the worker
count keeps it: it occupies one worker until another makes progress, or relies on one
task running at a time. A failure prints the environment that reproduces it, and --seed
repeats all draws of a run.
"""

from __future__ import annotations

import argparse
import itertools
import json
import os
import random
import re
import shutil
import socketserver
import stat
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.diagnostics import fixture_stderr, stdlib_site
from xraytest.images import build_images
from xraytest.library_probe import LibraryProbe
from xraytest.lir_refusal import paranoid_build, read_catalogue, valid_lowering_refusal
from xraytest.overflow import overflow_checks

ROOT = Path(__file__).resolve().parents[2]
STDLIB = ROOT / "stdlib"
ROOTS = {"diff/": Path("tests/diff/cases"), "demos/": Path("demos"), "": Path("tests/fixtures")}
CONCURRENCY = tuple(f"diff/{folder}" for folder in (
    "liveness", "native/coroutines", "semantics/concurrency", "semantics/coro", "semantics/generator",
    "semantics/stream",
)) + tuple(f"lir_cli/{folder}" for folder in (
    "await_cancel", "channel_blocking", "channel_local", "channel_select", "channel_timeout",
    "declared_threads", "invoke_defer/suspending", "invoke_defer/task_exit", "invoke_try_assert", "litmus",
    "main_affinity", "parallel_callback_state", "parallel_lanes", "streams", "task_await",
    "task_background", "task_checkpoint", "task_errors", "task_handles", "task_pinned", "task_scope",
    "thread_spawn", "time_sleep"))
WORKERS = (1, 2, 4, 8)
WAITS = re.compile(r"\b(?:go|await|select|Task|yield|produce|merge|parallel|spawn|yieldNow|sleep\w*|wait|acquire|lock"
                   r"|send\w*|recv\w*|cluster|http2?|net|os|sync|time|ws)\b")
KEYS = {"exit", "stdout", "stderr", "stdout_utf8", "stderr_utf8", "stdout_posix_utf8", "stdout_windows_utf8",
        "source", "source_error", "lowering_error", "set_env", "unset_env", "arguments", "stdlib_module", "library_copy",
        "c_count", "trace", "record_times", "files", "final", "seed_hex", "final_hex", "absent", "directory",
        "directory_link", "temp_directories", "udp_peer", "stdin", "stdin_hex", "stdout_hex", "posix", "stdout_pattern",
        "stderr_pattern"}
RECORD_TIME = re.compile(rb"\b\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z")
# The runtime warns when a step still runs 100 ms after its cancellation. More threads
# than processors run here, so even a short step can take that long. It is advice to
# the author and no output of the program.
CANCEL_ADVICE = re.compile(
    rb"^\[Warning\] task #\d+(?: \(.*?\))? still runs \d+ ms after its cancellation\b.*\n", re.M)


class DatagramReply(socketserver.BaseRequestHandler):
    """The peer of the programs that send a datagram: 73 is answered with 74."""

    def handle(self):
        data, sock = self.request
        if data == bytes([73]):
            sock.sendto(bytes([74]), self.client_address)


@dataclass(frozen=True)
class Case:
    folder: str
    name: str
    source: Path
    spec: dict

    @property
    def label(self) -> str:
        return f"{self.folder}/{self.name}"

    @property
    def runs(self) -> bool:
        return "source_error" not in self.spec and "lowering_error" not in self.spec

    def text(self, stream: str) -> str:
        host = f"{stream}_windows_utf8" if os.name == "nt" else f"{stream}_posix_utf8"
        return next((self.spec[key] for key in (stream, f"{stream}_utf8", host) if key in self.spec), "")


def in_folder(text: str, source: Path) -> str:
    """TEXT with the paths behind {folder} spelled as the host spells them."""
    return re.sub(r"\{folder\}([^:\s]*)", lambda match: f"{source.parent}{os.sep}" + match[1].replace("/", os.sep), text)


def place(root: Path, folder: str) -> Path:
    prefix = next(prefix for prefix in ROOTS if folder.startswith(prefix))
    return root / ROOTS[prefix] / folder.removeprefix(prefix)


def every_folder(root: Path) -> list[str]:
    return sorted(prefix + path.parent.relative_to(root / base).as_posix()
                  for prefix, base in ROOTS.items() for path in (root / base).rglob("cases.json"))


def load(root: Path, folder: str) -> list[Case]:
    """The cases of one folder. Every program of the folder belongs to a case, except
    one that another imports. A name with a leading `_` always means such a module."""
    directory = place(root, folder)
    cases = []
    for name, spec in read_catalogue(directory / "cases.json").items():
        source = directory / spec.get("source", f"{name}.xr")
        if spec.keys() - KEYS or source.parent != directory or not source.is_file():
            raise ValueError(f"{folder}/{name}: unknown keys {sorted(spec.keys() - KEYS)} or no program {source.name}")
        cases.append(Case(folder, name, source, spec))
    used = {case.source.name for case in cases}
    programs = {path.name: path.read_bytes().decode("utf-8", "replace") for path in directory.glob("*.xr")}
    for name in sorted(programs.keys() - used):
        if not name.startswith("_") and not any(f'"./{name[:-3]}"' in text for other, text in programs.items() if other != name):
            raise ValueError(f"{folder}/{name}: no case runs this program")
    if not cases:
        raise ValueError(f"{folder}: no cases")
    return cases


def shard(folders: dict[str, list[Case]], index: int, total: int) -> list[Case]:
    """Every TOTAL-th case. Neighbours cost about the same, so the parts do too."""
    return [case for folder in sorted(folders) for case in folders[folder]][index::total]


def is_directory(path: Path) -> bool:
    """Whether this is a directory itself and no link to one."""
    info = path.lstat()
    return stat.S_ISDIR(info.st_mode) and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT


class Suite:
    def __init__(self, args):
        self.root, self.binary = args.root.resolve(), args.binary.resolve()
        self.compiler, self.jobs, self.vm_only = args.compiler, args.jobs, args.vm_only
        self.work = attempt_folder("programs-", args.output.resolve())
        self.environment = dict(os.environ, XRAY_STDLIB_PATH=str(STDLIB), NO_COLOR="1",
                                XRAY_BACKTRACE="0")
        for name in ("XRAY_WORKERS", "XRAY_SCHEDULER_SEED"):
            self.environment.pop(name, None)
        if os.name == "nt":
            self.environment["PATH"] = str(self.binary.parent) + os.pathsep + self.environment.get("PATH", "")
        self.failures: list[tuple[str, str]] = []
        self.skipped: set[str] = set()
        self.lock, self.directories = threading.Lock(), 0

    def fail(self, case: Case, what: str, *details) -> None:
        with self.lock:
            self.failures.append((case.label, "\n".join([what, *map(str, details)])))

    def directory(self) -> Path:
        with self.lock:
            self.directories += 1
            number = self.directories
        path = self.work / f"run{number}"
        path.mkdir()
        return path

    def compile(self, command: list, seconds: float = proc.RUN_SECONDS, probe: LibraryProbe | None = None):
        environment = self.environment | (probe.environment if probe else {})
        result = proc.run([self.binary, *command], cwd=self.work, env=environment, timeout=seconds)
        errors = probe.own_places(result.stderr) if probe else result.stderr
        return None if result.timed_out else result.returncode, result.stdout, errors

    def program(self, case: Case) -> tuple[Path, LibraryProbe | None]:
        """The file to compile. A program that belongs to a library module becomes a part
        of a copy of the library, because it uses names that the module keeps to itself."""
        if "stdlib_module" in case.spec:
            probe = LibraryProbe(self.directory(), STDLIB, case.spec["stdlib_module"], case.source)
            return probe.script, probe
        if "library_copy" in case.spec:
            folder, name = self.directory(), case.spec["library_copy"]
            shutil.copytree(STDLIB / name, folder / name)
            return Path(shutil.copy(case.source, folder)), None
        return case.source, None

    def refused(self, case: Case) -> None:
        """Each command stops at the refusal with the same words, and writes nothing."""
        generated = self.directory() / "program.c"
        source, probe = self.program(case)
        checked = self.compile(["check", source], probe=probe)
        others = {"xray run": self.compile(["run", source], probe=probe),
                  "xray build": self.compile(["build", "-c", source, "-o", generated], probe=probe)}
        if "source_error" in case.spec:
            stated = in_folder(case.spec["source_error"], case.source).replace("{source}", str(case.source)) + "\n"
            expected = 1, b"", ((str(case.source) if stated[0] == ":" else "") + stated).encode("utf-8")
            if checked != expected:
                self.fail(case, "xray check does not report the stated error", f"got:  {checked}", f"want: {expected}")
            others = {name: result for name, result in others.items() if result != checked}
        else:
            if checked != (0, b"", b""):
                self.fail(case, "xray check does not accept the program", f"got: {checked}")
            others = {name: result for name, result in others.items() if not valid_lowering_refusal(
                case.source, case.spec["lowering_error"], result, paranoid=self.paranoid)}
        for name, result in others.items():
            self.fail(case, f"{name} reports something else than the stated refusal", f"got: {result}")
        if generated.exists():
            self.fail(case, "xray build wrote C for a refused program")

    def emit(self, position: int, case: Case):
        """The C of a program with the overflow checks that it is run with."""
        spec = case.spec
        source, probe = self.program(case)
        generated = self.work / f"program{position}.c"
        result = self.compile(["build", "-c", overflow_checks(source), source, "-o", generated], proc.BUILD_SECONDS, probe)
        if result[0] != 0 or result[2] or not generated.is_file():
            self.fail(case, "xray build -c", f"got: {result}")
            return source, probe, None
        if "c_count" in spec:
            released = self.work / f"program{position}-release.c"
            result = self.compile(["build", "-c", source, "-o", released], proc.BUILD_SECONDS, probe)
            text = released.read_bytes().decode("utf-8", "replace") if released.is_file() else ""
            wrong = {needle: text.count(needle) for needle, count in spec["c_count"].items()
                     if text.count(needle) != count}
            if result[0] != 0 or result[2] or wrong:
                self.fail(case, "the generated C has another shape", f"got: {result[0]}, {result[2]!r}, {wrong}")
        return source, probe, generated

    def unavailable(self, case: Case) -> str:
        """Only POSIX runs a program in a directory that is gone or has no text name."""
        if case.spec.get("posix") and os.name == "nt":
            return "it needs POSIX commands or signals"
        name = case.spec.get("directory")
        if name is None:
            return ""
        if os.name == "nt":
            return "Windows keeps the working directory open and its name is text"
        try:
            (self.directory() / name).mkdir()
        except OSError as error:
            return f"the file system refuses the name: {error.strerror}"
        return ""

    def run(self, case: Case, source: Path, probe: LibraryProbe | None, backend: str, command: list, program: dict,
            draw: dict) -> None:
        spec, directory = case.spec, self.directory()
        environment = {name: value for name, value in self.environment.items() if name not in spec.get("unset_env", ())}
        environment |= (probe.environment if probe else {}) | spec.get("set_env", {}) | draw | program
        if "udp_peer" in spec:
            environment[spec["udp_peer"]] = str(self.peer.server_address[1])
        command = [*command, *spec.get("arguments", [])]
        problems = []

        seeds = {name: bytes.fromhex(data) for name, data in spec.get("seed_hex", {}).items()}
        for name, data in (seeds | {name: text.encode("utf-8") for name, text in spec.get("files", {}).items()}).items():
            path = directory / name
            (path if name.endswith("/") else path.parent).mkdir(parents=True, exist_ok=True)
            if not name.endswith("/"):
                path.write_bytes(data)
        if "directory_link" in spec:
            target, link = spec["directory_link"]
            (directory / target).mkdir(exist_ok=True)
            if os.name == "nt":
                proc.run(["cmd", "/c", "mklink", "/J", link, target], cwd=directory, timeout=proc.RUN_SECONDS, check=True)
            else:
                (directory / link).symlink_to(target, target_is_directory=True)
        temporary = self.directory()
        roots = ("TMPDIR", "TMP", "TEMP")
        if not any(name in spec.get("set_env", {}) or name in spec.get("unset_env", ()) for name in roots):
            environment |= dict.fromkeys(roots, str(temporary))
        place = directory / spec.get("directory", "")
        place.mkdir(exist_ok=True)
        if spec.get("directory") == "deleted":
            command = ["/bin/sh", "-c", 'rmdir "$0" && exec "$@"', place, *command]

        data = bytes.fromhex(spec["stdin_hex"]) if "stdin_hex" in spec else spec.get("stdin", "").encode("utf-8")
        result = proc.run(command, stdin=data, cwd=place, env=environment, timeout=proc.RUN_SECONDS)
        stdout, stderr = result.stdout, stdlib_site(probe.own_places(result.stderr) if probe else result.stderr)
        if spec.get("record_times"):
            stdout, stderr = RECORD_TIME.sub(b"TIME", stdout), RECORD_TIME.sub(b"TIME", stderr)
        stderr = CANCEL_ADVICE.sub(b"", stderr)
        got = ("timeout" if result.timed_out else result.returncode, stdout, stderr)
        errors = fixture_stderr(in_folder(case.text("stderr"), source),
                                case.source if probe else source)
        if "XRAY_BACKTRACE" in draw:
            errors += "".join(["Stack trace:\n", *(f"    at {source}:{line}:{column}\n"
                                                   for line, column in spec["trace"])]).encode("utf-8")
        output = case.text("stdout").replace("{work}", str(directory)).encode("utf-8")
        if "stdout_hex" in spec:
            output = bytes.fromhex(spec["stdout_hex"])
        if "stdout_pattern" in spec:
            pattern = spec["stdout_pattern"].encode("utf-8")
            output = stdout if re.fullmatch(pattern, stdout) else b"a match of " + pattern
        if "stderr_pattern" in spec:
            pattern = spec["stderr_pattern"].encode("utf-8")
            errors = got[2] if re.fullmatch(pattern, got[2], re.S) else b"a match of " + pattern
        want = (spec.get("exit", 0), output, errors)
        problems += [f"{name}\n  got  {actual!r}\n  want {stated!r}"
                     for name, actual, stated in zip(("exit", "stdout", "stderr"), got, want) if actual != stated]

        if "final_hex" in spec:
            files = {path.relative_to(directory).as_posix(): path.read_bytes().hex() if path.is_file() else "not a file"
                     for path in directory.rglob("*")}
            if files != spec["final_hex"]:
                problems.append(f"files\n  got  {files}\n  want {spec['final_hex']}")
        for name, text in spec.get("final", {}).items():
            path = directory / name
            left = path.is_dir() if name.endswith("/") else path.is_file() and path.read_bytes() == text.encode("utf-8")
            if not left:
                problems.append(f"{name} is not as stated after the run")
        problems += [f"{name} exists" for name in spec.get("absent", ()) if os.path.lexists(directory / name)]
        if "temp_directories" in spec:
            left = list(temporary.iterdir())
            real = [path for path in left if is_directory(path) and not any(path.iterdir())]
            if len(left) != spec["temp_directories"] or real != left:
                problems.append(f"temporary directories: {sorted(path.name for path in left)}")
        if problems:
            settings = " ".join(f"{name}={value}" for name, value in sorted((spec.get("set_env", {}) | draw).items()))
            self.fail(case, f"{backend} {settings}".rstrip(), *problems)
        else:
            shutil.rmtree(directory, ignore_errors=True)
            shutil.rmtree(temporary, ignore_errors=True)

    def execute(self, cases: list[Case], rounds: int, minutes: float | None, seed: int) -> int:
        self.paranoid = any("lowering_error" in case.spec for case in cases) and paranoid_build(self.binary)
        with ThreadPoolExecutor(self.jobs) as pool:
            list(pool.map(self.refused, (case for case in cases if not case.runs)))
            # Cases that share a program share its C. A program that states something
            # about its C, or that belongs to a library module, says so in its first case.
            programs = list({case.source: case for case in reversed(cases) if case.runs}.values())[::-1]
            emitted = [(*self.program(case), None) for case in programs] if self.vm_only else \
                list(pool.map(self.emit, range(len(programs)), programs))
        built = [index for index, (*_, generated) in enumerate(emitted) if generated]
        natives = self.vm_only or dict(zip(built, build_images(self.binary, [emitted[index][2] for index in built],
                                               self.work / "images", jobs=self.jobs, compiler=self.compiler,
                                               environment=self.environment)))
        inputs = {}
        for index, case in enumerate(programs):
            native = None if self.vm_only else natives.get(index)
            inputs[case.source] = *emitted[index][:2], native
            if native and native.failure:
                self.fail(case, "native build", native.failure)

        def runs_of(case: Case, draw: dict):
            source, probe, native = inputs[case.source]
            yield case, source, probe, "vm", [self.binary, "run", overflow_checks(source), source], {}, draw
            if native and native.command:
                yield case, source, probe, "native", list(native.command), dict(native.environment), draw

        tasks, concurrent = [], []
        for case in cases:
            if not case.runs:
                continue
            if reason := self.unavailable(case):
                print(f"skipped {case.label}: {reason}")
                continue
            tasks += runs_of(case, {})
            pinned = case.spec.get("set_env", {}).get("XRAY_WORKERS")
            if not pinned and WAITS.search(inputs[case.source][0].read_text(encoding="utf-8")):
                tasks += runs_of(case, {"XRAY_WORKERS": "1"})
            if "trace" in case.spec:
                tasks += [run for run in runs_of(case, {"XRAY_BACKTRACE": "1"}) if run[3] == "vm"]
            if case.folder in CONCURRENCY:
                concurrent.append((case, pinned))

        def drawn():
            draws = random.Random(seed)
            for _ in range(rounds) if minutes is None else itertools.count() if concurrent else ():
                for case, pinned in concurrent:
                    yield from runs_of(case, {"XRAY_WORKERS": pinned or str(draws.choice(WORKERS)),
                                              "XRAY_SCHEDULER_SEED": str(draws.randrange(1, 1 << 31))})

        every, lock, count = itertools.chain(tasks, drawn()), threading.Lock(), 0
        end = None if minutes is None else time.monotonic() + minutes * 60

        def work(_) -> None:
            nonlocal count
            while True:
                with lock:
                    late = end is not None and count >= len(tasks) and time.monotonic() >= end
                    task = None if late else next(every, None)
                    count += task is not None
                if task is None:
                    return
                self.run(*task)

        with socketserver.UDPServer(("127.0.0.1", 0), DatagramReply) as self.peer, \
                ThreadPoolExecutor(self.jobs) as pool:
            threading.Thread(target=self.peer.serve_forever, daemon=True).start()
            list(pool.map(work, range(self.jobs)))
            self.peer.shutdown()
        return count


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", help="use this C compiler")
    parser.add_argument("--case", action="append", default=[], help="NAME, FOLDER/NAME or FOLDER; repeatable")
    parser.add_argument("--concurrency", action="store_true", help="only the programs that run more rounds")
    parser.add_argument("--vm-only", action="store_true", help="build no native code; for an instrumented xray")
    parser.add_argument("--shard", default="1/1", metavar="I/N")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--minutes", type=float, help="run rounds for this time in the place of --rounds")
    parser.add_argument("--seed", type=int, default=int.from_bytes(os.urandom(4), "little"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    args = parser.parse_args()
    root = args.root.resolve()
    try:
        index, total = map(int, args.shard.split("/"))
        if not 1 <= index <= total or min(args.rounds, args.minutes or 0) < 0 or args.jobs < 1:
            raise ValueError("--shard, --rounds, --minutes or --jobs is out of range")
        folders = CONCURRENCY if args.concurrency else every_folder(root)
        catalogues = {folder: load(root, folder) for folder in folders}
        cases = shard(catalogues, index - 1, total)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if args.case:
        def named(case: Case, name: str) -> bool:
            return name in (case.name, case.label) or case.label.startswith(name.rstrip("/") + "/")

        missing = [name for name in args.case if not any(named(case, name) for case in cases)]
        cases = [case for case in cases if any(named(case, name) for name in args.case)]
        if missing:
            parser.error(f"unknown cases: {', '.join(missing)}")

    args.output.mkdir(parents=True, exist_ok=True)
    suite = Suite(args)
    runs = suite.execute(cases, args.rounds, args.minutes, args.seed)
    for label, text in sorted(suite.failures):
        print(f"FAIL {label}: {text}\n", file=sys.stderr)
    failed = sorted({label for label, _ in suite.failures})
    print(f"{len(cases)} cases, {runs} runs, {len(failed)} failed, seed {args.seed}")
    if failed:
        print("repeat with: " + " ".join(f"--case {label}" for label in failed[:20]), file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
