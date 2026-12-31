"""Check what `xray test` reports about the programs of tests/test_harness."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

# The counts of tests, passed, failed and skipped ones, and the result of each test.
CASES = {
    "single_pass": ((1, 1, 0, 0), {"test_simple_pass": "passed"}),
    "multi_pass": ((3, 3, 0, 0), {
        "test_addition": "passed", "test_string": "passed", "test_array": "passed"}),
    "with_skip": ((2, 1, 0, 1), {
        "test_runs": "passed", "test_skipped": "skipped"}),
    "single_fail": ((1, 0, 1, 0), {"test_deliberate_failure": "failed"}),
    "mixed_pass_fail": ((3, 2, 1, 0), {
        "test_passes_1": "passed", "test_fails": "failed", "test_passes_2": "passed"}),
    "no_tests": ((0, 0, 0, 0), {}),
}

# A failed expectation reports the error it threw, with both values and its own position.
FAILURES = {
    "test_deliberate_failure": '[Uncaught Error] TestFailure.Failed("1 != 2", 6, 5)',
    "test_fails": '[Uncaught Error] TestFailure.Failed("1 != 99", 11, 5)',
}


def run(xray: Path, programs: list[Path], errors: str) -> None:
    """Run the programs in one call and check the report about each."""
    with tempfile.TemporaryDirectory(prefix="xray-harness-report-") as directory:
        path = Path(directory) / "report.json"
        result = subprocess.run([xray, "test", *programs, "--report", path], capture_output=True, text=True,
                                encoding="utf-8", errors="strict")
        report = json.loads(path.read_text(encoding="utf-8"))
    names = [program.stem for program in programs]
    bad = any(CASES[name][0][2] or not CASES[name][0][0] for name in names)
    assert (result.returncode, result.stdout, result.stderr) == (bad, "", errors), result
    assert report["schema"] == 1 and report["duration_ms"] >= 0, report
    assert sorted(Path(row["path"]).stem for row in report["files"]) == sorted(names), report
    for row in report["files"]:
        totals, results = CASES[Path(row["path"]).stem]
        assert tuple(row[key] for key in ("tests", "passed", "failed", "skipped")) == totals, row
        assert row["errors"] == 0 and row["timeouts"] == 0 and "error" not in row, row
        assert len(row["cases"]) == len(results), row
        assert {case["name"]: case["status"] for case in row["cases"]} == results, row
        for case in row["cases"]:
            assert case.get("message") == FAILURES.get(case["name"]), case


def main() -> int:
    xray, folder = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    programs = sorted(folder.glob("*.xr"))
    assert {program.stem for program in programs} == CASES.keys(), programs
    empty = folder / "no_tests.xr"
    passing = [program for program in programs if program != empty and not CASES[program.stem][0][2]]
    everything = [program for program in programs if program != empty]
    checked = subprocess.run([xray, "check", empty], capture_output=True)
    assert (checked.returncode, checked.stdout, checked.stderr) == (0, b"", b""), "a program without tests is valid"
    run(xray, [empty], "Error: 0 tests executed across 1 file(s)\n")
    run(xray, passing, "")
    run(xray, everything, "")
    return 0


if __name__ == "__main__":
    sys.exit(main())
