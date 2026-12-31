"""Compile the C that the compiler generates into clients of the native runtime.

A run of the C compiler costs far more than a run of what it builds. So a test
hands over all of its programs at once: `Image` joins them into one source file and
links one executable, in which each program keeps its own name.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from . import proc
from .artifacts import attempt_folder
from .toolchain import add_native_sanitizers, archive_link_arguments, native_c11_options, native_sanitizer_flags

EXECUTABLE = ".exe" if os.name == "nt" else ""
MSVC_RUNTIMES = {"MultiThreaded": "/MT", "MultiThreadedDebug": "/MTd",
                 "MultiThreadedDLL": "/MD", "MultiThreadedDebugDLL": "/MDd"}

# The entry has the C type of its result.
PRINT = """
_Static_assert(_Generic(&xray_lir_entry, int64_t (*)(void): 1, default: 0), "entry type");
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("%" PRId64 "\\n", xray_lir_entry());
    return 0;
}
"""
RUN = """
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return xray_lir_entry() != 0;
}
"""


def add_arguments(parser: argparse.ArgumentParser) -> None:
    """Receive the compiler and the runtime that the build of the tests selected."""
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    add_native_sanitizers(parser)
    parser.add_argument("--tsan", action="store_true")
    parser.add_argument("--lld-no-tail-merge", action="store_true")


def work_folder(args) -> Path:
    """A new folder for this run. A run that passes removes it at its end."""
    args.work.mkdir(parents=True, exist_ok=True)
    return attempt_folder("run-", args.work)


def own_main(generated: str) -> str:
    """A generated program that has a `main`, in the one form that an image calls. It needs no client."""
    without = "\nint main(void) {\n"
    assert generated.count("\nint main(") == 1
    return generated.replace(without, "\nint main(int argc, char **argv) {\n    (void)argc;\n    (void)argv;\n")


def is_clang(args) -> bool:
    return "clang" in Path(args.compiler).name.lower()


def compile_options(args, *, optimize=True, private=False) -> list:
    """The options of one translation unit: strict C11, and floating point as `xray build` has it."""
    root = Path(args.source_root)
    folders = [root / "include", *([root / "src"] if private else [])]
    flags, _ = native_sanitizer_flags(args)
    if args.kind == "msvc":
        options = ["/nologo", *native_c11_options(args.compiler, driver=args.kind), "/W4", "/WX", "/utf-8",
                   "/O2" if optimize else "/Od", MSVC_RUNTIMES[args.msvc_runtime]]
        options += ["/clang:-fno-lto", "/clang:-ffp-contract=off"] if is_clang(args) else ["/GL-", "/fp:precise"]
        if private:
            options += ["/D_CRT_SECURE_NO_WARNINGS", "/D_CRT_NONSTDC_NO_WARNINGS"]
            if args.ubsan:
                flags.append("/clang:-fno-sanitize=function")
        return [*options, *("/I" + str(folder) for folder in folders), *flags]
    options = [*native_c11_options(args.compiler, driver=args.kind), "-Wall", "-Wextra", "-Werror", "-pedantic",
               "-O2" if optimize else "-O0", "-fno-lto", "-ffp-contract=off"]
    if private:
        options.append("-D_POSIX_C_SOURCE=200809L")
        if args.ubsan:
            flags.append("-fno-sanitize=function")
    if getattr(args, "tsan", False):
        flags.append("-fsanitize=thread")
    if flags:
        flags += ["-g", "-fno-omit-frame-pointer"]
    return [*options, *("-I" + str(folder) for folder in folders), *flags]


def link_options(args, executable) -> list:
    """The runtime and the system libraries, without the parts of the runtime that nothing calls."""
    libraries = archive_link_arguments(args.library, driver=args.kind)
    if args.kind == "msvc":
        _, runtime = native_sanitizer_flags(args)
        merge = ["/OPT:NOLLDTAILMERGE"] if getattr(args, "lld_no_tail_merge", False) else []
        return ["/Fe:" + str(executable), "/link", "/INCREMENTAL:NO", *libraries, *runtime, *merge]
    unused = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
    return [*libraries, unused, "-pthread", "-lm", "-o", executable]


def compile_command(args, sources, executable, *, optimize=True, private=False, options=()) -> list:
    """Compile and link SOURCES in one run of the compiler."""
    executable = Path(executable)
    sources = [sources] if isinstance(sources, (str, Path)) else list(sources)
    objects = ["/Fo" + str(executable.parent) + os.sep] if args.kind == "msvc" else []
    return [args.compiler, *compile_options(args, optimize=optimize, private=private), *options, *objects,
            *sources, *link_options(args, executable)]


def execute(command, folder, *, timeout=proc.RUN_SECONDS, **settings) -> subprocess.CompletedProcess:
    """Run a command to its end. The limit is that of an ordinary build."""
    settings.setdefault("stdout", subprocess.PIPE)
    return subprocess.run([str(part) for part in command], cwd=folder, stderr=subprocess.PIPE,
                          timeout=proc.scaled_timeout(timeout), **settings)


def shown(result: subprocess.CompletedProcess) -> tuple:
    """How a process ended and what it wrote, with the line ends of generated C on every system."""
    return result.returncode, *(None if text is None else text.replace(b"\r\n", b"\n")
                                for text in (result.stdout, result.stderr))


def build(args, sources, executable, **choices) -> Path:
    """Compile and link, and show what the compiler said if it refuses."""
    executable = Path(executable)
    command = compile_command(args, sources, executable, **choices)
    built = execute(command, executable.parent, timeout=proc.BUILD_SECONDS)
    # MSVC reports on stdout, GCC and Clang on stderr.
    said = (built.stdout + built.stderr).decode("utf-8", errors="replace")
    assert built.returncode == 0 and executable.is_file(), f"{' '.join(map(str, command))}\n{said}"
    return executable


def fast_math_refusal(args, source) -> str:
    """What the compiler says when it may treat floating point as real numbers."""
    contract = {"/fp:precise", "/clang:-ffp-contract=off", "-ffp-contract=off"}
    options = [option for option in compile_options(args) if option not in contract]
    fast = ["/fp:fast", "/Zs"] if args.kind == "msvc" else ["-ffast-math", "-fsyntax-only"]
    refused = execute([args.compiler, *options, *fast, source], Path(source).parent, timeout=proc.BUILD_SECONDS)
    assert refused.returncode != 0, refused
    return (refused.stdout + refused.stderr).decode("utf-8", errors="replace")


# Text and comments stay as they are.
_TOKENS = re.compile(r'"(?:[^"\\\n]|\\.)*"|/\*.*?\*/|//[^\n]*'
                     r"|'(?:[^'\\\n]|\\.)+'|\b[A-Za-z_]\w*", re.DOTALL)
# Everything that generated C names itself starts this way, besides its entry and its source map.
_GENERATED_NAME = re.compile(r"(?:xrl_|XRL_|Xrl|xray_lir_entry|xrt_standalone_source_map$|main$)")
# What a client defines at the start of a line. A definition that is missed here
# fails to compile when a second program has it too.
_CLIENT_NAMES = (re.compile(r"^static\b[^;=({\[]*?\b(\w+)[ ]*(?:\[[^;=]*)?[;=(]", re.MULTILINE),
                 re.compile(r"^(?:typedef[ ]+)?(?:struct|enum)[ ]+(\w+)[ ]*\{", re.MULTILINE),
                 re.compile(r"^typedef\b[^;({]*\b(\w+);", re.MULTILINE),
                 re.compile(r"^\}[ ]*(\w+)[ ]*(?:\[[^;=]*)?[;=]", re.MULTILINE),
                 re.compile(r"^#define[ ]+((?!xrt_)\w+)", re.MULTILINE))
_CLIENT_ENUM = re.compile(r"^(?:typedef[ ]+)?enum[ ]*\w*[ ]*\{([^}]*)\}", re.MULTILINE)
_INCLUDES = re.compile(r'^[ \t]*#[ \t]*include[ \t]+([<"][^>"\n]+[>"])', re.MULTILINE)

_IMAGE_MAIN = r"""
static const struct { const char *name; int (*run)(int argc, char **argv); } image_programs[] = {
%s};

int main(int argc, char **argv) {
    const size_t count = sizeof(image_programs) / sizeof(*image_programs);
#if defined(_WIN32)
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 || _setmode(_fileno(stderr), _O_BINARY) == -1) return 125;
#endif
    if (argc < 2) return 126;
    if (strcmp(argv[1], "all") != 0) {
        for (size_t i = 0; i < count; ++i)
            if (strcmp(argv[1], image_programs[i].name) == 0) return image_programs[i].run(argc - 1, argv + 1);
        return 127;
    }
    int failed = 0;
    for (int name = 2; name < argc; ++name) {
        size_t i = 0;
        while (i < count && strcmp(argv[name], image_programs[i].name) != 0) ++i;
        if (i == count) return 127;
        printf("\x1e%%s\n", argv[name]);
        if (fflush(stdout)) return 124;
        int status = image_programs[i].run(1, argv + name);
        if (status) fprintf(stderr, "%%s: exit %%d\n", argv[name], status);
        failed |= status != 0;
        if (fflush(stdout) || fflush(stderr)) return 124;
    }
    return failed;
}
"""


class Image:
    """Many generated programs in one executable."""

    def __init__(self, args, folder: Path, name: str, *, shared: str = "", private: bool = False, options=()):
        self.args, self.folder, self.private, self.options = args, Path(folder), private, options
        self.path = self.folder / (name + EXECUTABLE)
        self.shared = shared
        self.programs: dict[str, str] = {}

    def add(self, name: str, generated: str, client: str = RUN, *, before: str = "") -> None:
        """Add the C of one program, and of the client whose `main` runs it.

        BEFORE precedes the generated C. Each program is separate: the names that it
        defines get its number. Clients have in common what the image has as `shared`.
        """
        assert name not in self.programs, name
        written = f"{before}\n{client}"
        own = {found for pattern in _CLIENT_NAMES for found in pattern.findall(written)}
        own.update(re.match(r"\w+", item.strip()).group() for body in _CLIENT_ENUM.findall(written)
                   for item in body.split(",") if item.strip())
        suffix = f"_p{len(self.programs)}"

        def rename(match):
            word = match.group()
            return word + suffix if word in own or _GENERATED_NAME.match(word) else word

        self.programs[name] = _TOKENS.sub(rename, f'#line 1 "{name}-before.c"\n{before}\n#line 1 "{name}.c"\n{generated}\n'
                                                  f'#line 1 "{name}-client.c"\n{client}\n')

    def build(self, *, optimize=True) -> None:
        # A client may give a runtime function another name for its own program.
        # Every header comes first, so that no such name reaches a declaration.
        included = "".join(f"#include {name}\n" for name in dict.fromkeys(
            name for text in self.programs.values() for name in _INCLUDES.findall(text)))
        rows = "".join(f'    {{ "{name}", main_p{number} }},\n' for number, name in enumerate(self.programs))
        source = self.path.with_suffix(".c")
        source.write_text("#include <inttypes.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
                          "#if defined(_WIN32)\n#include <fcntl.h>\n#include <io.h>\n#endif\n"
                          + included + self.shared + "\n".join(self.programs.values())
                          + '\n#line 1 "image.c"' + _IMAGE_MAIN % rows, encoding="utf-8", newline="\n")
        build(self.args, source, self.path, optimize=optimize, private=self.private, options=self.options)

    def run(self, name: str, *arguments, **settings) -> subprocess.CompletedProcess:
        """Run one program in a process of its own."""
        assert name in self.programs, name
        return execute([self.path, name, *arguments], self.folder, **settings)

    def expect(self, name: str, *arguments, status=0, stdout=b"", stderr=b"", **settings) -> None:
        """Run one program in a process of its own and compare all that it shows."""
        result = self.run(name, *arguments, **settings)
        seen = result.returncode, result.stdout, result.stderr
        assert seen == (status, stdout, stderr), (name, arguments, seen, (status, stdout, stderr), str(self.folder))

    def run_all(self, expected: dict) -> None:
        """Run programs that return, one after the other in one process, and compare their output."""
        result = execute([self.path, "all", *expected], self.folder, timeout=proc.BUILD_SECONDS)
        parts = result.stdout.split(b"\x1e")[1:]
        seen = {part.partition(b"\n")[0].decode("ascii"): part.partition(b"\n")[2] for part in parts}
        wrong = {name: (seen.get(name), output) for name, output in expected.items() if seen.get(name) != output}
        assert (result.returncode, result.stderr, wrong) == (0, b"", {}), (
            result.returncode, result.stderr, wrong, str(self.folder))


def build_images(images) -> None:
    """Build images, two at a time."""
    with ThreadPoolExecutor(2) as pool:
        list(pool.map(Image.build, images))
