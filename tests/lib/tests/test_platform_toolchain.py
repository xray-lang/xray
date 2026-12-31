"""platform and toolchain tests: name affixes, env flags, and the options for each compiler."""

import argparse
import os
import unittest
from pathlib import Path
from unittest import mock

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest import generated_c, platform, toolchain  # noqa: E402


class PlatformTest(unittest.TestCase):
    def test_static_lib_name_matches_host(self):
        name = platform.static_lib_name("xray_core")
        if platform.IS_WINDOWS:
            self.assertEqual(name, "xray_core.lib")
        else:
            self.assertEqual(name, "libxray_core.a")

    def test_cpu_count_at_least_one(self):
        self.assertGreaterEqual(platform.cpu_count(), 1)

    def test_env_flag_accepts_shell_truthy_values(self):
        for val in ("1", "true", "YES", "on"):
            os.environ["XT_PROBE_FLAG"] = val
            self.assertTrue(platform.env_flag("XT_PROBE_FLAG"))
        os.environ["XT_PROBE_FLAG"] = "0"
        self.assertFalse(platform.env_flag("XT_PROBE_FLAG"))
        os.environ.pop("XT_PROBE_FLAG", None)
        self.assertFalse(platform.env_flag("XT_PROBE_FLAG"))
        self.assertTrue(platform.env_flag("XT_PROBE_FLAG", default=True))

    def test_project_root_holds_this_package(self):
        root = platform.project_root()
        self.assertTrue((root / "tests" / "lib" / "xraytest").is_dir())


class NativeSanitizerTest(unittest.TestCase):
    def arguments(self, compiler, driver, *switches):
        parser = argparse.ArgumentParser()
        toolchain.add_native_sanitizers(parser)
        parser.set_defaults(compiler=Path(compiler), kind=driver, source_root=Path("repo"),
                            include=Path("include"), library=[Path("runtime.a")],
                            msvc_runtime="MultiThreadedDebug")
        return parser.parse_args(switches)

    def test_generated_clients_link_with_the_selected_runtime(self):
        for switches, expected in (
            ((), []),
            (("--ubsan",), ["-fsanitize=undefined"]),
            (("--asan",), ["-fsanitize=address,undefined"]),
            (("--asan", "--ubsan"), ["-fsanitize=address,undefined"]),
        ):
            with self.subTest(switches=switches):
                args = self.arguments("clang-18", "gnu", *switches)
                command = generated_c.compile_command(args, Path("client.c"), Path("client"))
                self.assertEqual([x for x in command if str(x).startswith("-fsanitize=")], expected)
                self.assertEqual("-g" in command, bool(switches))

    def test_clang_cl_passes_standalone_runtime_only_to_linker(self):
        lib = "compiler runtime/ubsan.lib"
        args = self.arguments("clang-cl.exe", "msvc", "--ubsan", "--ubsan-runtime", lib)
        command = generated_c.compile_command(args, Path("client.c"), Path("client.exe"))
        self.assertLess(command.index("/clang:-fsanitize=undefined"), command.index("/link"))
        self.assertGreater(command.index(str(Path(lib))), command.index("/link"))
        self.assertEqual(command.count(str(Path(lib))), 1)
        self.assertNotIn("/fsanitize=address", command)

    def test_windows_address_instrumentation(self):
        for compiler in ("cl.exe", "clang-cl.exe"):
            args = self.arguments(compiler, "msvc", "--asan")
            command = generated_c.compile_command(args, Path("client.c"), Path("client.exe"))
            self.assertIn("/fsanitize=address", command)
            self.assertEqual("/clang:-fsanitize=undefined" in command, compiler == "clang-cl.exe")
            self.assertGreater(command.index("/INCREMENTAL:NO"), command.index("/link"))

    def test_reject_missing_or_inapplicable_runtime(self):
        for compiler, driver, switches in (
            ("clang-cl", "msvc", ("--ubsan",)),
            ("cl", "msvc", ("--ubsan", "--ubsan-runtime", "ubsan.lib")),
            ("clang-cl", "msvc", ("--asan", "--ubsan", "--ubsan-runtime", "ubsan.lib")),
            ("clang", "gnu", ("--ubsan-runtime", "ubsan.lib")),
        ):
            with self.subTest(compiler=compiler, switches=switches), self.assertRaises(ValueError):
                toolchain.native_sanitizer_flags(self.arguments(compiler, driver, *switches))


class ArchiveLinkArgumentsTest(unittest.TestCase):
    def test_elf_archives_rescan_without_changing_input_entities(self):
        archives = [Path("native runtime/libcore.a"), Path("native runtime/libtypes.a")]
        original = list(archives)
        with mock.patch.object(platform, "IS_WINDOWS", False), \
                mock.patch.object(platform, "IS_DARWIN", False):
            arguments = toolchain.archive_link_arguments(archives, driver=toolchain.CC_DRIVER_GNU)
        self.assertEqual(arguments, ["-Wl,--start-group", *map(str, archives), "-Wl,--end-group"])
        self.assertEqual(archives, original)

    def test_windows_and_darwin_preserve_archive_arguments(self):
        archives = ["native runtime/core.lib", "native runtime/types.lib"]
        for windows, darwin, driver in (
                (True, False, toolchain.CC_DRIVER_MSVC),
                (True, False, toolchain.CC_DRIVER_GNU),
                (False, True, toolchain.CC_DRIVER_GNU)):
            with self.subTest(windows=windows, darwin=darwin, driver=driver), \
                    mock.patch.object(platform, "IS_WINDOWS", windows), \
                    mock.patch.object(platform, "IS_DARWIN", darwin):
                self.assertEqual(toolchain.archive_link_arguments(archives, driver=driver), archives)

    def test_empty_archives_add_no_linker_options(self):
        with mock.patch.object(platform, "IS_WINDOWS", False), \
                mock.patch.object(platform, "IS_DARWIN", False):
            self.assertEqual(toolchain.archive_link_arguments([], driver=toolchain.CC_DRIVER_GNU), [])

    def test_system_libraries_and_sanitizers_follow_the_archive_group(self):
        archives = ["runtime.a", "scalar.a", "admission.a", "declarations.a", "resources.a"]
        system = ["-lm", "-pthread", "-fsanitize=address,undefined"]
        with mock.patch.object(platform, "IS_WINDOWS", False), \
                mock.patch.object(platform, "IS_DARWIN", False):
            arguments = toolchain.archive_link_arguments(archives, driver=toolchain.CC_DRIVER_GNU) + system
        self.assertEqual(arguments[1:6], archives)
        self.assertEqual(arguments[6:], ["-Wl,--end-group", *system])


if __name__ == "__main__":
    unittest.main()
