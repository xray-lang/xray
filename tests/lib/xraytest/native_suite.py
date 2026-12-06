"""Build generated C with the same host flags for direct and catalog tests."""

import os
import sys

from .toolchain import archive_link_arguments, native_c11_options


def compile_command(args, source, executable):
    if args.kind == 'msvc':
        crt = {'MultiThreaded': '/MT', 'MultiThreadedDebug': '/MTd',
               'MultiThreadedDLL': '/MD', 'MultiThreadedDebugDLL': '/MDd'}[args.msvc_runtime]
        command = [args.compiler, '/nologo', *native_c11_options(args.compiler, driver=args.kind), '/W4', '/WX', '/O2', '/utf-8', crt,
                   '/I' + str(args.include), '/I' + str(args.source_root / 'src'),
                   source, '/Fe:' + str(executable),
                   '/Fo' + str(executable.with_suffix('.obj'))]
        command += ['/clang:-fno-lto'] if 'clang' in args.compiler.name.lower() else ['/GL-']
        if args.asan:
            command += ['/fsanitize=address', '/Zi']
            if 'clang' in args.compiler.name.lower():
                command += ['/clang:-fsanitize=undefined']
        command += ['/link', *archive_link_arguments(args.library, driver=args.kind)]
        if args.asan:
            command += ['/INCREMENTAL:NO']
    else:
        command = [args.compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
                   '-O2', '-fno-lto', '-I' + str(args.include),
                   '-I' + str(args.source_root / 'src'), source, *archive_link_arguments(args.library, driver=args.kind),
                       ('-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'),
                       '-pthread', '-o', executable]
        if args.asan:
            command += ['-fsanitize=address,undefined', '-g']
    return command


def native_suite_command(args, generated, executable, *, optimize=True):
    command = compile_command(args, generated, executable)
    if not optimize:
        enabled, disabled = ("/O2", "/Od") if args.kind == "msvc" else ("-O2", "-O0")
        command[command.index(enabled)] = disabled
    tests = args.source_root / "tests/lir"
    command[command.index(generated):command.index(generated)] = [
        ("/I" if args.kind == "msvc" else "-I") + str(tests),
        tests / "lir_test_suite_native.c",
    ]
    if args.kind == "msvc":
        command = ["/Fo" + str(executable.parent) + os.sep if isinstance(arg, str) and arg.startswith("/Fo")
                   else arg for arg in command]
        command.insert(1, "/D_CRT_SECURE_NO_WARNINGS")
    return command
