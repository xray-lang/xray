"""Link clients with the installed native runtime: its headers in C and C++, and its source map."""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.artifacts import run_attempt
from xraytest.generated_c import (EXECUTABLE, add_arguments, compile_command, compile_options, execute,
                                  shown, work_folder)
from xraytest.toolchain import install_native_runtime

HERE = Path(__file__).resolve().parent


def compiled(command, folder):
    result = execute(command, folder, timeout=proc.BUILD_SECONDS)
    said = (result.stdout + result.stderr).decode("utf-8", errors="replace")
    assert result.returncode == 0, f"{' '.join(map(str, command))}\n{said}"


def installed_headers(args, work):
    """The clients see only what an installation holds, also after it moved."""
    prefix = work / "native install with spaces"
    prefix.mkdir()
    runtime = install_native_runtime(args.build, prefix, work)
    archive = runtime / args.library[0].name
    assert archive.read_bytes() == args.library[0].read_bytes(), archive
    moved = prefix.with_name("moved installation")
    prefix.rename(moved)
    runtime = moved / runtime.relative_to(prefix)
    args = argparse.Namespace(**{**vars(args), "source_root": runtime,
                                 "library": [runtime / archive.name, *args.library[1:]]})
    msvc = args.kind == "msvc"
    values = work / ("header_values.obj" if msvc else "header_values.o")
    compiled([args.compiler, *compile_options(args), *(["/c", "/Fo" + str(values)] if msvc else ["-c", "-o", values]),
              HERE / "header_values.c"], work)
    client = work / "header_client.cpp"
    client.write_bytes((HERE / "header_client.c").read_bytes())
    for source in (HERE / "header_client.c", client):
        executable = work / ("header-client-" + source.suffix[1:] + EXECUTABLE)
        command = compile_command(args, [source, values], executable)
        if source == client:
            # The C++ driver supplies its ABI and sanitizer runtime at link time.
            command[0] = args.cxx_compiler
            command = [{"-std=c11": "-std=c++17", "/std:c11": "/std:c++17"}.get(part, part) for part in command
                       if part != "/experimental:c11atomics"]
        compiled(command, work)
        assert shown(execute([executable], work)) == (1, b"header\n", b"[Uncaught Panic] E0421: modulo by zero\n")


def source_map_links(args, work):
    """The archive neither supplies a source map nor hides that two objects define one."""
    for name, sources, diagnostic in (
            ("missing", ["link_client.c"], rb"LNK20(?:01|19)|undefined (?:reference|symbol)"),
            ("duplicate", ["link_client.c", "map.c", "map_duplicate.c"],
             rb"LNK2005|multiple definition|duplicate symbol")):
        result = execute(compile_command(args, [HERE / source for source in sources], work / (name + EXECUTABLE)),
                         work, timeout=proc.BUILD_SECONDS)
        said = result.stdout + result.stderr
        assert result.returncode and b"xrt_standalone_source_map" in said, said
        assert re.search(diagnostic, said, re.IGNORECASE), said


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--cxx-compiler", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args).resolve()
    installed_headers(args, work)
    source_map_links(args, work)
    print("The installed headers work in C and C++; a missing and a second source map are refused")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
