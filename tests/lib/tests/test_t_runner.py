"""Tests for focused selection in the tiered test runner."""

import io
import re
import sys
import tempfile
import unittest
from contextlib import ExitStack, redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from _support import bootstrap_xraytest, load_module

bootstrap_xraytest()

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
runner = load_module("tiered_test_runner_under_test", ROOT / "scripts" / "t.py")


class FocusedSelectionTest(unittest.TestCase):
    def test_t0_is_a_bounded_exact_inventory(self):
        self.assertLess(len(runner.T0_CTEST_NAMES), 100)
        self.assertEqual(runner.T0_CTEST_NAMES, tuple(runner.T0_TESTS))
        self.assertEqual(len(runner.T0_BUILD_TARGETS), len(set(runner.T0_BUILD_TARGETS)))
        self.assertEqual(
            set(runner.T0_BUILD_TARGETS),
            {target for targets in runner.T0_TESTS.values() for target in targets},
        )
        for name, targets in runner.T0_TESTS.items():
            with self.subTest(name=name):
                self.assertIsInstance(targets, tuple)
                self.assertEqual(len(targets), len(set(targets)))
        self.assertNotIn(".*", runner.T0_INCLUDE)

    def test_t0_covers_lir_vm_native_and_their_differential(self):
        for required in ("test_lir_core", "test_lir_lower", "test_lir_c",
                         "register_vm", "lir_vm_source", "native_runtime_output",
                         "skeleton_diff", "test_core_spec", "test_tiered_test_runner"):
            self.assertIn(required, runner.T0_CTEST_NAMES)
        self.assertEqual(runner.T0_TESTS["skeleton_diff"],
                         ("lir_vm_run", "lir_c_run", "xray_native_runtime"))

    def test_t0_tests_stay_in_the_broad_tiers(self):
        for tier in ("t1", "t2"):
            include, exclude, _ = runner.TIERS[tier]
            for name in runner.T0_CTEST_NAMES:
                with self.subTest(tier=tier, name=name):
                    self.assertTrue(not include or runner.re.search(include, name))
                    self.assertFalse(exclude and runner.re.search(exclude, name))

    def test_only_owned_exact_profiles_remain(self):
        self.assertEqual(set(runner.EXACT_PROFILES), {"infra"})

    def test_requested_build_dir_matches_fast_tree_selection(self):
        with mock.patch.dict(runner.os.environ, {}, clear=True), mock.patch.object(
                runner.platform, "IS_WINDOWS", True):
            self.assertEqual(runner.requested_build_dir().name, "build")
        with mock.patch.dict(runner.os.environ, {"XR_FAST": "1"}, clear=True), \
                mock.patch.object(runner.platform, "IS_WINDOWS", True):
            self.assertEqual(runner.requested_build_dir().name, "build-fast-clang")

    def test_busy_build_tree_fails_before_runner_work(self):
        lease = mock.Mock()
        lease.build_dir = Path("busy-build")
        lease.acquire.return_value = False
        lease.owner_text.return_value = '{"pid":42}'
        output = io.StringIO()
        with redirect_stdout(output), mock.patch.object(
                runner.buildlock, "BuildTreeLock", return_value=lease), \
                mock.patch.object(runner, "_run_main") as run:
            self.assertEqual(runner.main(["t.py", "t0"]), 1)
        run.assert_not_called()
        lease.release.assert_called_once()
        self.assertIn("BUILD TREE BUSY", output.getvalue())

    def test_windows_ctest_parallelism_is_capped_without_throttling_builds(self):
        with mock.patch.object(runner.platform, "IS_WINDOWS", True):
            self.assertEqual(runner.default_ctest_jobs(26), 8)
            self.assertEqual(runner.default_ctest_jobs(6), 6)
        with mock.patch.object(runner.platform, "IS_WINDOWS", False):
            self.assertEqual(runner.default_ctest_jobs(26), 26)

    def test_broad_options_do_not_select_out_auxiliary_corpora(self):
        self.assertFalse(runner.has_explicit_ctest_selection([]))
        self.assertFalse(runner.has_explicit_ctest_selection(["--output-on-failure"]))
        self.assertFalse(runner.has_explicit_ctest_selection(["-E", "slow"]))

    def test_name_and_label_selectors_are_focused(self):
        for arguments in (["-R", "parser"], ["-Rparser"],
                          ["--tests-regex=parser"], ["-L", "unit"], ["-Lunit"],
                          ["--label-regex", "unit"]):
            with self.subTest(arguments=arguments):
                self.assertTrue(runner.has_explicit_ctest_selection(arguments))

    def test_ninja_manifest_is_refreshed_before_test_selection(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            (build / "build.ninja").write_text("# ninja\n", encoding="utf-8")
            completed = SimpleNamespace(ok=True, combined_text=lambda: "")
            with mock.patch.object(runner.proc, "run", return_value=completed) as run:
                self.assertTrue(runner.refresh_cmake_manifest(build, 7))
            run.assert_called_once_with([
                "cmake", "--build", str(build), "-j", "7", "--target", "build.ninja"
            ])

    def test_non_ninja_manifest_needs_no_refresh(self):
        with tempfile.TemporaryDirectory() as directory:
            with mock.patch.object(runner.proc, "run") as run:
                self.assertTrue(runner.refresh_cmake_manifest(Path(directory), 3))
            run.assert_not_called()

    def test_stateful_ctest_selectors_are_focused(self):
        for arguments in (["-I", "1,1"], ["--tests-information", "1,1"],
                          ["--rerun-failed"], ["--tests-from-file", "tests.txt"]):
            with self.subTest(arguments=arguments):
                self.assertTrue(runner.has_explicit_ctest_selection(arguments))

    def test_script_only_profile_does_not_trigger_full_build(self):
        listed = SimpleNamespace(ok=True, stdout=b"phony: phony\n")
        with mock.patch.object(runner.proc, "run", return_value=listed) as run:
            self.assertTrue(runner.build_selected(
                Path("build"), ["test_tiered_test_runner"], 4,
                include_xray=False, allow_no_targets=True))
        run.assert_called_once_with(["ninja", "-C", "build",
                                     "-t", "targets", "all"])

    def test_required_executable_target_uses_real_ninja_inventory(self):
        with tempfile.TemporaryDirectory(prefix="xray ninja targets ") as directory:
            source = Path(directory)
            build = source / "build"
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(target_inventory C)\n"
                "add_executable(xray main.c)\n", encoding="utf-8")
            (source / "main.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
            configured = runner.proc.run(["cmake", "-G", "Ninja", "-S", source, "-B", build])
            self.assertTrue(configured.ok, configured.combined_text())
            self.assertTrue(runner.build_selected(
                build, [], 1, include_xray=False, required_targets=("xray",)))
            executed = runner.proc.run([build / runner.platform.exe_name("xray")])
            self.assertTrue(executed.ok, executed.combined_text())
            self.assertFalse(runner.build_selected(
                build, [], 1, include_xray=False, required_targets=("missing_target",)))

    def test_full_build_supplies_executables_with_different_ctest_names(self):
        with tempfile.TemporaryDirectory(prefix="xray t3 targets ") as directory:
            source = Path(directory)
            build = source / "build"
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(target_inventory C)\n"
                "enable_testing()\n"
                "add_executable(xray main.c)\n"
                "add_executable(case_driver main.c)\n"
                "add_test(NAME registered_case COMMAND case_driver)\n", encoding="utf-8")
            (source / "main.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
            configured = runner.proc.run(["cmake", "-G", "Ninja", "-S", source, "-B", build])
            self.assertTrue(configured.ok, configured.combined_text())

            selected = runner.ctest_names(build, [])
            self.assertEqual(selected, ["registered_case"])
            self.assertTrue(runner.build_selected(build, selected, 1))
            self.assertFalse((build / runner.platform.exe_name("case_driver")).exists())

            self.assertTrue(runner.build_selected(build, selected, 1, build_all=True))
            executed = runner.proc.run(["ctest", "--test-dir", build,
                                        "--output-on-failure", "--no-tests=error"])
            self.assertTrue(executed.ok, executed.combined_text())


class ProductionBuildPreflightTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="xr-production-cache-")
        self.build = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def write_cache(self, overrides=None, *, omitted=(), duplicate=None):
        values = {
            "CMAKE_HOME_DIRECTORY": str(runner.REPO_ROOT.resolve()),
            **runner.PRODUCTION_CACHE_VALUES,
        }
        values.update(overrides or {})
        lines = [f"{name}:STRING={value}" for name, value in values.items()
                 if name not in omitted]
        if duplicate is not None:
            lines.append(f"{duplicate}:STRING={values[duplicate]}")
        (self.build / "CMakeCache.txt").write_text(
            "\n".join(lines) + "\n", encoding="utf-8")

    def test_exact_production_configuration_is_accepted(self):
        self.write_cache()
        self.assertEqual(runner.production_build_identity_errors(self.build), ())

    def test_missing_and_duplicate_cache_entries_fail_closed(self):
        self.assertIn("cannot read", " ".join(
            runner.production_build_identity_errors(self.build)))
        for name in ("CMAKE_HOME_DIRECTORY", *runner.PRODUCTION_CACHE_VALUES):
            with self.subTest(missing=name):
                self.write_cache(omitted=(name,))
                self.assertIn(f"missing CMake cache entry: {name}",
                              runner.production_build_identity_errors(self.build))
        self.write_cache(duplicate="XR_STDLIB_FROM_FILE")
        self.assertIn("duplicate CMake cache entry: XR_STDLIB_FROM_FILE",
                      runner.production_build_identity_errors(self.build))

    def test_every_nonproduction_identity_dimension_is_rejected(self):
        cases = {
            "source root": {"CMAKE_HOME_DIRECTORY": str(self.build / "other")},
            "relative source root": {"CMAKE_HOME_DIRECTORY": "."},
            "generator": {"CMAKE_GENERATOR": "Visual Studio 17 2022"},
            "build type": {"CMAKE_BUILD_TYPE": "Debug"},
            "source stdlib": {"XR_STDLIB_FROM_FILE": "ON"},
            "ASan": {"ENABLE_ASAN": "ON"},
            "UBSan": {"ENABLE_UBSAN": "ON"},
            "TSan": {"ENABLE_TSAN": "ON"},
            "MSan": {"ENABLE_MSAN": "ON"},
        }
        for label, overrides in cases.items():
            with self.subTest(label=label):
                self.write_cache(overrides)
                self.assertTrue(runner.production_build_identity_errors(self.build))

    def test_t2_and_t3_refuse_before_manifest_build_or_ctest(self):
        for tier in ("t2", "t3"):
            with self.subTest(tier=tier), ExitStack() as stack:
                stack.enter_context(mock.patch.dict(
                    runner.os.environ, {"XR_BUILD_DIR": str(self.build)}, clear=True))
                stack.enter_context(mock.patch.object(
                    runner.sanitizer, "activate_windows_msvc_environment",
                    return_value=True))
                stack.enter_context(mock.patch.object(
                    runner, "validate_production_build", return_value=False))
                refresh = stack.enter_context(mock.patch.object(
                    runner, "refresh_cmake_manifest"))
                build = stack.enter_context(mock.patch.object(runner, "build_selected"))
                ctest = stack.enter_context(mock.patch.object(runner, "ctest_names"))
                execute = stack.enter_context(mock.patch.object(runner.subprocess, "call"))
                self.assertEqual(runner._run_main(["t.py", tier]), 1)
                refresh.assert_not_called()
                build.assert_not_called()
                ctest.assert_not_called()
                execute.assert_not_called()

    def test_product_tiers_reject_fast_configuration(self):
        for tier in ("t2", "t3"):
            with self.subTest(tier=tier), ExitStack() as stack:
                stack.enter_context(mock.patch.dict(
                    runner.os.environ, {"XR_FAST": "1"}, clear=True))
                stack.enter_context(mock.patch.object(
                    runner.sanitizer, "activate_windows_msvc_environment",
                    return_value=True))
                refresh = stack.enter_context(mock.patch.object(
                    runner, "refresh_cmake_manifest"))
                build = stack.enter_context(mock.patch.object(runner, "build_selected"))
                execute = stack.enter_context(mock.patch.object(runner.subprocess, "call"))
                self.assertEqual(runner._run_main(["t.py", tier]), 1)
                refresh.assert_not_called()
                build.assert_not_called()
                execute.assert_not_called()


class AutoRoutingTest(unittest.TestCase):
    def assert_route(self, expected, *paths):
        route, _ = runner.choose_run_for_paths(paths)
        self.assertEqual(route, expected)

    def test_owned_test_infrastructure_uses_script_only_profile(self):
        self.assert_route("infra", "scripts/t.py",
                          "tests/lib/tests/test_t_runner.py")

    def test_every_routing_clause_matches_a_tracked_path(self):
        # A clause naming a removed directory still compiles but routes
        # nothing, which is how retired source trees once disabled t2.
        tracked = runner.git_lines(["ls-files"])
        self.assertTrue(tracked, "git ls-files listed no tracked paths")
        self.assertEqual(runner.BACKEND_TOUCHED.pattern,
                         runner.anchored_path_regex(runner.BACKEND_PATH_CLAUSES).pattern)
        for clause in runner.BACKEND_PATH_CLAUSES:
            pattern = re.compile(f"^({clause})")
            with self.subTest(clause=clause):
                self.assertTrue(
                    any(pattern.search(path) for path in tracked),
                    f"backend routing clause {clause!r} matches no tracked path")

    def test_routing_cases_name_files_in_the_tree(self):
        # Routing cases must describe the current tree, so a retired file
        # fails here instead of keeping a stale case green.
        for path in (*self.BACKEND_PATHS, *self.GENERAL_SOURCE_PATHS,
                     *self.UNOWNED_TEST_PATHS):
            with self.subTest(path=path):
                self.assertTrue((ROOT / path).is_file(), f"{path} is not in the tree")

    BACKEND_PATHS = (
        "src/lir/xlir_c.c",
        "src/lir/xlir_lower.c",
        "src/xir/xxir.c",
        "src/vm/register/xrbc.c",
        "src/runtime/native/xnative_execution.c",
        "xisa/core/registry.json",
        "CMakeLists.txt",
    )
    GENERAL_SOURCE_PATHS = (
        "src/frontend/parser/xparse.c",
        "src/hir/xhir_body.c",
        "src/toolchain/xcompiler_session.c",
        "src/app/toolchain/xtc_host_toolchain.c",
    )
    UNOWNED_TEST_PATHS = (
        "tests/unit/core/test_core_spec.c",
        "tests/lir/lir_c_run.c",
    )

    def test_documentation_does_not_widen_an_owned_change(self):
        self.assert_route("infra", "scripts/t.py", "docs/notes.md")

    def test_backend_and_general_source_changes_keep_broad_floors(self):
        for path in self.BACKEND_PATHS:
            with self.subTest(path=path):
                self.assert_route("t2", path)
        for path in self.GENERAL_SOURCE_PATHS:
            with self.subTest(path=path):
                self.assert_route("t1", path)

    def test_unowned_test_sources_and_core_spec_use_broad_tiers(self):
        for path in self.UNOWNED_TEST_PATHS:
            with self.subTest(path=path):
                self.assert_route("t1", path)
        self.assert_route("t2", "src/vm/register/xrbc.c",
                          "tests/unit/core/test_core_spec.c")

    def test_unknown_or_mixed_paths_keep_existing_conservative_floor(self):
        self.assert_route("t1", "new-root-tool.py")
        self.assert_route("t1", "scripts/t.py", "src/frontend/parser/xparse.c")
        self.assert_route("t2", "scripts/t.py", "src/vm/register/xrbc.c")

    def test_clean_and_documentation_only_changes_use_bounded_t0(self):
        self.assert_route("t0")
        self.assert_route("t0", "README.md", "docs/notes.md")


class PhaseTimingTest(unittest.TestCase):
    def test_timer_reports_elapsed_time_and_propagates_failure(self):
        for fails in (False, True):
            with self.subTest(fails=fails):
                output = io.StringIO()
                with redirect_stdout(output), mock.patch.object(
                        runner.time, "perf_counter", side_effect=[10.0, 12.5]):
                    if fails:
                        with self.assertRaisesRegex(ValueError, "phase failure"):
                            with runner.timed_phase("probe"):
                                raise ValueError("phase failure")
                    else:
                        with runner.timed_phase("probe"):
                            pass
                self.assertIn("timing: probe=2.500s", output.getvalue())

    def run_focused(self, build, *, build_ok=True, ctest_code=0):
        output = io.StringIO()
        with ExitStack() as stack:
            stack.enter_context(redirect_stdout(output))
            stack.enter_context(mock.patch.dict(runner.os.environ,
                                               {"XR_BUILD_DIR": str(build)}, clear=True))
            stack.enter_context(mock.patch.object(runner.sanitizer,
                                                 "activate_windows_msvc_environment",
                                                 return_value=True))
            stack.enter_context(mock.patch.object(runner, "refresh_cmake_manifest",
                                                 return_value=True))
            stack.enter_context(mock.patch.object(runner, "ctest_names",
                                                 return_value=["test_lir_core"]))
            stack.enter_context(mock.patch.object(runner, "build_selected",
                                                 return_value=build_ok))
            ctest = stack.enter_context(mock.patch.object(runner.subprocess, "call",
                                                         return_value=ctest_code))
            corpus = stack.enter_context(mock.patch.object(runner, "run_regression_corpus"))
            result = runner.main(["t.py", "t0", "-R", "^test_lir_core$"])
            corpus.assert_not_called()
        return result, output.getvalue(), ctest

    def test_timing_keeps_focused_selection_and_test_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            for code in (0, 8):
                with self.subTest(code=code):
                    result, output, ctest = self.run_focused(Path(directory), ctest_code=code)
                    self.assertEqual(result, code)
                    self.assertIn("timing: toolchain setup=", output)
                    self.assertIn("timing: ctest=", output)
                    self.assertIn("unselected t0 tests and auxiliary corpora", output)
                    self.assertEqual(ctest.call_args.args[0][-3:],
                                     ["-R", "^test_lir_core$", "--no-tests=error"])

    def test_failed_build_never_runs_ctest(self):
        with tempfile.TemporaryDirectory() as directory:
            result, output, ctest = self.run_focused(Path(directory), build_ok=False)
        self.assertEqual(result, 1)
        ctest.assert_not_called()
        self.assertNotIn("timing: ctest=", output)


class ExactExecutionInventoryTest(unittest.TestCase):
    @staticmethod
    def write_report(command, names, *, skipped=()):
        report = Path(command[command.index("--output-junit") + 1])
        cases = "".join(
            f"<testcase name='{name}'/>" for name in names
        ) + "".join(
            f"<testcase name='{name}'><skipped/></testcase>" for name in skipped
        )
        report.write_text(f"<testsuite>{cases}</testsuite>", encoding="utf-8")

    def run_exact(self, expected, actual, *, skipped=(), returncode=0):
        output = io.StringIO()

        def execute(command, **_kwargs):
            self.write_report(command, actual, skipped=skipped)
            return returncode

        with redirect_stdout(output), mock.patch.object(
                runner.subprocess, "call", side_effect=execute) as call:
            code = runner.run_ctest(Path("build"), ["-R", "exact"], {}, expected)
        return code, output.getvalue(), call

    def test_exact_run_accepts_only_the_complete_execution_set(self):
        code, output, call = self.run_exact(("alpha", "beta"), ("beta", "alpha"))
        self.assertEqual(code, 0)
        self.assertIn("exact executed CTest names (2)", output)
        self.assertIn("--output-junit", call.call_args.args[0])

    def test_equal_count_with_one_missing_and_one_unexpected_fails(self):
        code, output, _ = self.run_exact(("alpha", "beta"), ("alpha", "gamma"))
        self.assertEqual(code, 1)
        self.assertIn("missing: beta", output)
        self.assertIn("unexpected: gamma", output)

    def test_skipped_test_and_duplicate_fail_closed(self):
        for actual, skipped, message in (
            (("alpha",), ("beta",), "non-executed tests"),
            (("alpha", "alpha"), (), "duplicate tests"),
        ):
            with self.subTest(message=message):
                code, output, _ = self.run_exact(("alpha", "beta"), actual,
                                                 skipped=skipped)
                self.assertEqual(code, 1)
                self.assertIn(message, output)

    def test_nonexact_run_does_not_claim_junit_output(self):
        with mock.patch.object(runner.subprocess, "call", return_value=8) as call:
            self.assertEqual(runner.run_ctest(Path("build"), ["-R", "focus"], {}), 8)
        self.assertNotIn("--output-junit", call.call_args.args[0])

    def test_exact_profile_rejects_forwarded_junit_destination(self):
        self.assertTrue(runner.has_ctest_option(["--output-junit", "mine.xml"],
                                                "--output-junit"))
        self.assertTrue(runner.has_ctest_option(["--output-junit=mine.xml"],
                                                "--output-junit"))


class EmptySelectionTest(unittest.TestCase):
    def run_selection(self, inventories, *, tier="t0", extra=(), no_build=False,
                      ctest_code=0, expect_corpus=False, failed=(), table=""):
        output = io.StringIO()
        final = inventories[-1]

        def execute(command, **_kwargs):
            if "--output-junit" in command:
                report = Path(command[command.index("--output-junit") + 1])
                report.write_text("<testsuite>" + "".join(
                    f"<testcase name='{name}'>{'<failure/>' if name in failed else ''}</testcase>"
                    for name in final) + "</testsuite>", encoding="utf-8")
            return ctest_code

        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            stack.enter_context(redirect_stdout(output))
            environment = {"XR_BUILD_DIR": directory}
            if no_build:
                environment["XR_NO_BUILD"] = "1"
            stack.enter_context(mock.patch.dict(runner.os.environ, environment, clear=True))
            stack.enter_context(mock.patch.object(runner.sanitizer,
                                                 "activate_windows_msvc_environment",
                                                 return_value=True))
            stack.enter_context(mock.patch.object(runner, "validate_production_build",
                                                 return_value=True))
            manifest = stack.enter_context(mock.patch.object(
                runner, "refresh_cmake_manifest", return_value=True))
            pending = iter(inventories)

            def names(*args):
                self.assertTrue(manifest.called, "selection must follow manifest refresh")
                return next(pending)

            stack.enter_context(mock.patch.object(runner, "ctest_names", side_effect=names))
            build = stack.enter_context(mock.patch.object(runner, "build_selected",
                                                         return_value=True))
            ctest = stack.enter_context(mock.patch.object(runner.subprocess, "call",
                                                         side_effect=execute))
            known = Path(directory, "quarantine.txt")
            known.write_text(table, encoding="utf-8")
            Path(directory, "CMakeCache.txt").write_text("", encoding="utf-8")
            stack.enter_context(mock.patch.object(runner.check_quarantine, "TABLE", known))
            stack.enter_context(mock.patch.object(runner.check_quarantine, "registered_tests",
                                                 return_value=set(final)))
            corpus = stack.enter_context(mock.patch.object(
                runner, "run_regression_corpus", return_value=True))
            process = stack.enter_context(mock.patch.object(runner.proc, "run"))
            result = runner.main(["t.py", tier, *extra])
            manifest.assert_called_once()
            if expect_corpus:
                corpus.assert_called_once_with(Path(environment["XR_BUILD_DIR"]))
            else:
                corpus.assert_not_called()
            process.assert_not_called()
        return result, output.getvalue(), build, ctest

    def test_complete_t0_builds_feedback_targets_and_preserves_test_failure(self):
        names = list(runner.T0_CTEST_NAMES)
        with mock.patch.object(runner.canonical_profile, "executed_ctest_names",
                               return_value=tuple(names)):
            result, output, build, ctest = self.run_selection(
                [names, names, names], ctest_code=8)
        self.assertEqual(result, 8, output)
        build.assert_called_once()
        self.assertIs(build.call_args.kwargs["required_targets"],
                      runner.T0_BUILD_TARGETS)
        self.assertTrue(build.call_args.kwargs["include_xray"])
        ctest.assert_called_once()

    def test_broad_tiers_build_helpers_with_different_ctest_names(self):
        names = ["skeleton_diff", "native_runtime_output"]
        for tier in ("t1", "t2"):
            with self.subTest(tier=tier):
                result, output, build, ctest = self.run_selection(
                    [names, names, names], tier=tier, expect_corpus=True)
                self.assertEqual(result, 0, output)
                self.assertTrue(build.call_args.kwargs["build_all"])
                ctest.assert_called_once()

    def test_complete_t3_builds_all_targets_after_inventory_refresh(self):
        initial = ["lir_c_value_transfers"]
        refreshed = initial + ["lir_assertion"]
        result, output, build, ctest = self.run_selection(
            [initial, initial, refreshed, refreshed], tier="t3", ctest_code=8,
            failed=("lir_assertion",), expect_corpus=True)
        self.assertEqual(result, 1, output)
        self.assertIn("new failure: lir_assertion", output)
        self.assertEqual([call.args[1] for call in build.call_args_list],
                         [initial, refreshed])
        self.assertTrue(all(call.kwargs["build_all"] for call in build.call_args_list))
        ctest.assert_called_once()
        command = ctest.call_args.args[0]
        self.assertNotIn("-E", command)

    def test_a_complete_tier_is_judged_by_the_known_failures(self):
        names = ["alpha", "beta"]
        row = "beta | all | defect | A | 2026-12-22 | some-entry | why\n"
        for failed, table, verdict, message in (
                (("beta",), row, 0, "exactly the table"),
                (("alpha", "beta"), row, 1, "new failure: alpha"),
                ((), row, 1, "now passes: beta"),
                (("beta",), "beta | all\n", 1, "CTest report invalid")):
            with self.subTest(failed=failed, table=table):
                result, output, _, _ = self.run_selection(
                    [names, names, names], tier="t2", ctest_code=8 if failed else 0,
                    failed=failed, table=table, expect_corpus=True)
                self.assertEqual(result, verdict, output)
                self.assertIn(message, output)

    def test_focused_tiers_build_selected_targets(self):
        names = ["lir_assertion"]
        for tier in ("t1", "t2", "t3"):
            with self.subTest(tier=tier):
                result, output, build, ctest = self.run_selection(
                    [names, names, names], tier=tier, extra=["-R", "^lir_assertion$"])
                self.assertEqual(result, 0, output)
                build.assert_called_once()
                self.assertFalse(build.call_args.kwargs["build_all"])
                self.assertEqual(build.call_args.args[1], names)
                ctest.assert_called_once()

    def test_complete_t3_preserves_explicit_no_build(self):
        names = ["lir_assertion"]
        result, output, build, ctest = self.run_selection(
            [names, names], tier="t3", no_build=True, expect_corpus=True)
        self.assertEqual(result, 0, output)
        build.assert_not_called()
        ctest.assert_called_once()

    def test_empty_selection_fails_before_build_or_test_for_every_tier(self):
        for tier in (*runner.TIERS, *runner.EXACT_PROFILES):
            with self.subTest(tier=tier):
                result, output, build, ctest = self.run_selection(
                    [[], ["test_exists"]], tier=tier, extra=["-R", "^nonexistent$"])
                self.assertEqual(result, 1)
                self.assertIn("0/1 tests", output)
                self.assertIn("TEST SELECTION FAILED", output)
                self.assertNotIn("PASS", output)
                build.assert_not_called()
                ctest.assert_not_called()

    def test_empty_inventory_and_no_build_mode_also_fail(self):
        result, output, build, ctest = self.run_selection([[], []], no_build=True)
        self.assertEqual(result, 1)
        self.assertIn("0/0 tests", output)
        self.assertNotIn("PASS", output)
        build.assert_not_called()
        ctest.assert_not_called()

    def test_empty_selection_after_build_never_rebuilds_or_runs_ctest(self):
        result, output, build, ctest = self.run_selection(
            [["test_exists"], ["test_exists"], []], tier="t1")
        self.assertEqual(result, 1)
        self.assertIn("no tests remain after the build refresh", output)
        self.assertNotIn("PASS", output)
        build.assert_called_once()
        ctest.assert_not_called()

    def test_execution_enforces_empty_selection_error_after_forwarded_options(self):
        for option in ([], ["--no-tests=error"], ["--no-tests=ignore"]):
            with self.subTest(option=option):
                extra = ["-R", "^test_exists$", *option]
                result, output, build, ctest = self.run_selection(
                    [["test_exists"], ["test_exists"], ["test_exists"]],
                    extra=extra, ctest_code=8)
                self.assertEqual(result, 8)
                self.assertIn("FAIL", output)
                self.assertNotIn("PASS", output)
                build.assert_called_once()
                self.assertEqual(ctest.call_args.args[0][-len(extra) - 1:],
                                 [*extra, "--no-tests=error"])

    def test_existing_no_tests_error_option_keeps_nonempty_success(self):
        result, output, build, ctest = self.run_selection(
            [["test_exists"], ["test_exists"], ["test_exists"]],
            extra=["-R", "^test_exists$", "--no-tests=error"])
        self.assertEqual(result, 0)
        self.assertIn("PASS", output)
        build.assert_called_once()
        ctest.assert_called_once()


class ExactInventoryRegistrationTest(unittest.TestCase):
    """Every exact inventory must name tests and targets the build tree has.

    A deregistered test does not shrink an exact profile; it turns every run of
    that profile into an inventory mismatch before anything is built. The
    mocked tests above cannot see that, so this class checks the real tree.
    CTest passes its own tree in XRAY_T_RUNNER_BUILD; a direct unittest run
    without a configured tree has nothing to compare against and skips.
    """

    @classmethod
    def setUpClass(cls):
        build = runner.os.environ.get("XRAY_T_RUNNER_BUILD")
        if not build:
            raise unittest.SkipTest("XRAY_T_RUNNER_BUILD names no configured build tree")
        cls.build = Path(build)
        cls.registered = set(runner.ctest_names(cls.build, []))
        cls.targets = None
        if (cls.build / "build.ninja").is_file():
            listed = runner.proc.run(["ninja", "-C", str(cls.build), "-t", "targets", "all"])
            if listed.ok:
                cls.targets = {
                    match.group(1)
                    for match in (runner.NINJA_TARGET_RE.match(line) for line in
                                  listed.stdout.decode("utf-8", "replace").splitlines())
                    if match
                }

    def inventories(self):
        yield "t0", runner.T0_CTEST_NAMES, runner.T0_BUILD_TARGETS
        for name, profile in runner.EXACT_PROFILES.items():
            yield name, profile.tests, profile.targets

    def test_build_tree_registers_tests(self):
        self.assertTrue(self.registered, f"ctest -N listed nothing in {self.build}")

    def test_every_exact_test_is_registered(self):
        for name, tests, _ in self.inventories():
            with self.subTest(profile=name):
                self.assertEqual(
                    runner.canonical_profile.missing_names(tests, self.registered), ())

    def test_every_exact_build_target_exists(self):
        if self.targets is None:
            self.skipTest("the build tree has no Ninja target inventory")
        for name, _, targets in self.inventories():
            with self.subTest(profile=name):
                self.assertEqual(
                    runner.canonical_profile.missing_names(targets, self.targets), ())


class RegressionCorpusCommandTest(unittest.TestCase):
    """The tier runner must speak the corpus gate's real command line.

    A flag the gate no longer accepts makes the phase fail before the gate reads
    a single case, which is how every tier stayed red on an argument error.
    """

    def test_corpus_phase_passes_only_supported_arguments(self):
        with tempfile.TemporaryDirectory(prefix="xt_t_corpus.") as tmp:
            build = Path(tmp)
            (build / "xray").write_bytes(b"")
            (build / "xray.exe").write_bytes(b"")
            result = SimpleNamespace(ok=True, combined_text=lambda: "corpus ok\n")
            with mock.patch.object(runner.proc, "run", return_value=result) as run:
                with redirect_stdout(io.StringIO()):
                    self.assertTrue(runner.run_regression_corpus(build))
        argv = [str(part) for part in run.call_args.args[0]]
        self.assertIn(str(ROOT / "scripts" / "check_regression_corpus.py"), argv)
        self.assertIn("--xray", argv)
        self.assertIn("--json", argv)
        self.assertNotIn("--build-dir", argv)
        self.assertNotIn("--with-backend-diff", argv)


if __name__ == "__main__":
    unittest.main()
