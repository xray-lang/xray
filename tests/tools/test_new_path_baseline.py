"""Keep String feedback opt-in and preserve its exact products and outputs."""

import argparse
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
SPEC = importlib.util.spec_from_file_location("new_path_baseline", ROOT / "scripts/new_path_baseline.py")
BASELINE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(BASELINE)


GATE_BACKENDS = (("Xray VM", "CPython", 1.0), ("Xray native", "C -O2", 1.3))
GATE_FORMS = ("", *(f" {form}" for form, _, _ in BASELINE.STRING_APPEND_FORMS))
ROUNDS = BASELINE.STRING_TIMED_ROUNDS
# Process start and exit of a native launch on a shared runner; the gate must
# not see it in native rows.
LAUNCH_SECONDS = 0.003
# Fastest of 16 in-process 4M appends per launch, microseconds, from 48
# alternating launches on a hosted macOS runner (Apple M1 virtual machine,
# 3 vCPUs): the C reference, Xray native, and Xray native from a compiler that
# writes the String backing back after every held append.
RUNNER_C = [1680, 1580, 1628, 1604, 1576, 1637, 1579, 1550, 1861, 1620, 1669, 1753, 1639, 1610, 1620, 1630,
            1706, 1640, 1625, 1609, 1580, 1749, 1763, 1640, 1553, 1640, 1587, 1616, 1815, 1722, 1770, 1889,
            1592, 1738, 1550, 1782, 1859, 1637, 1601, 1588, 1555, 1630, 1712, 1609, 1653, 1661, 1736, 1666]
RUNNER_XRAY = [2102, 2253, 2116, 2010, 2001, 2034, 1937, 1950, 2230, 2128, 2005, 2366, 2110, 2125, 2104, 2105,
               2233, 2045, 2164, 2156, 2130, 2210, 2160, 1999, 2115, 2063, 2017, 1995, 2237, 2293, 2153, 2029,
               2206, 2146, 2179, 2238, 2336, 2226, 1995, 2295, 2128, 2307, 2211, 2024, 1986, 2090, 1951, 1957]
RUNNER_SLOWED = [2943, 2767, 2954, 2791, 2937, 2993, 2749, 2750, 2967, 2964, 2930, 3050, 3440, 2907, 3177, 2837,
                 3228, 2999, 3110, 2902, 3143, 3093, 2962, 2865, 2862, 2905, 2875, 2854, 3229, 3203, 3365, 2866,
                 2924, 3048, 3316, 3150, 2919, 2922, 2929, 3135, 2872, 3061, 3126, 3045, 2928, 2894, 2756, 2777]


# Fastest of 16 in-process 4M appends per launch, microseconds, median of 8
# shuffled launches at each of 16 code offsets (0, 4, ... 60 bytes of no-ops
# before the loop) on a hosted Windows runner (AMD EPYC 9V45, MSVC 19.44):
# the generated program and the C reference built with the gate's flags.
# Each is about 1.3 times slower at some placements, at different offsets.
WINDOWS_OFFSETS = tuple(range(0, 64, 4))
WINDOWS_XRAY = [2401, 2432, 2386, 2466, 2447, 2876, 2874, 2906, 2878, 2327, 2392, 2429, 2322, 2323, 2416, 2406]
WINDOWS_C = [2216, 2248, 2182, 2225, 2216, 2231, 2218, 2188, 2779, 2772, 2777, 2797, 2813, 2249, 2280, 2237]
# The same measurement for local const assignment on a faster Windows runner
# class, from a gate shard: slow at 9 of 16 offsets for the product and at 7
# for the reference, so the two medians fall on different speeds.
WINDOWS_SPLIT_XRAY = [4496, 3317, 3333, 3321, 3304, 4479, 4467, 4486, 4495, 3961, 4475, 3612, 3821, 4476, 4488, 4499]
WINDOWS_SPLIT_C = [3290, 3264, 3295, 3281, 3289, 3194, 3270, 3294, 4444, 4451, 4303, 4420, 4403, 4427, 4435, 3302]
# Code offsets of the synthetic schedules below.
OFFSETS = BASELINE.string_code_offsets(4)


def repetitions(seconds, sample):
    """In-process nanoseconds of one launch whose fastest repetition took `seconds`."""
    fastest = round(seconds * 1e9)
    nanos = [fastest + 1000 * (1 + (index * 7 + sample) % 5) for index in range(ROUNDS)]
    nanos[(sample * 5) % ROUNDS] = fastest
    return nanos


def measured(count, engine, sample, seconds, offset=None):
    """One sample record; native and C launches carry their in-process repetitions."""
    row = {"label": f"String append {count}", "engine": engine, "sample": sample, "offset": offset,
           "status": "PASS"}
    if BASELINE.string_timed_engine(engine):
        row["append_nanoseconds"] = repetitions(seconds, sample)
        row["seconds"] = seconds + LAUNCH_SECONDS * (1 + sample % 3)
    else:
        row["seconds"] = seconds
    return row


def retimed(row, seconds):
    """The same record measured at a different time."""
    count = int(row["label"].removeprefix("String append "))
    return dict(row, **measured(count, row["engine"], row["sample"], seconds, row["offset"]))


def paired_samples(count, engine, reference, actual_times, reference_times, offsets=None, samples=None):
    """Records in the gate's order. Times are per sample, or a function of sample and offset."""
    if offsets is None:
        offsets = OFFSETS if BASELINE.string_timed_engine(engine) else (None,)

    def seconds(times, sample, offset):
        return times(sample, offset) if callable(times) else times[sample]
    if samples is None:
        samples = len(actual_times)
    records = []
    for sample in range(samples):
        pair = [(engine, actual_times), (reference, reference_times)]
        start = sample % len(offsets)
        for offset in offsets[start:] + offsets[:start]:
            for name, times in reversed(pair) if sample % 2 else pair:
                records.append(dict(measured(count, name, sample, seconds(times, sample, offset), offset),
                                    pair_engine=engine))
    return records


def passing_samples(blocks, offsets=OFFSETS):
    records = []
    for count in BASELINE.STRING_SIZES:
        for backend, reference, limit in GATE_BACKENDS:
            for form in GATE_FORMS:
                engine = backend + form
                placed = offsets if BASELINE.string_timed_engine(engine) else (None,)
                records.extend(paired_samples(count, engine, reference, [10 * limit] * (2 * blocks),
                                              [10.0] * (2 * blocks), placed))
    return records


def gate_row(result, count, engine):
    return next(row for row in result["rows"] if (row["count"], row["engine"]) == (count, engine))


def benchmark_engines(counts, offsets=OFFSETS):
    names = ["CPython", "C -O2", *(backend + form for backend, _, _ in GATE_BACKENDS for form in GATE_FORMS)]
    engines = {}
    for count in counts:
        placed = offsets if count in BASELINE.STRING_SIZES else (0,)
        engines[f"String append {count}"] = {
            name: ({offset: [name, str(count), str(offset)] for offset in placed}
                   if BASELINE.string_timed_engine(name) else [name, str(count)]) for name in names}
    return engines


def printed_digest(row, count):
    if "append_nanoseconds" in row:
        return hashlib.sha256(BASELINE.string_timed_stdout(count, row["append_nanoseconds"])).hexdigest()
    return hashlib.sha256(f"{count}\n".encode("ascii")).hexdigest()


def windows_shard_receipts(commit, blocks=2):
    sizes = (1, 1_000_000, *BASELINE.STRING_SIZES)
    receipts = []
    for shard in (1, 2, 3):
        samples = []
        for count in sizes:
            for backend, reference, limit in GATE_BACKENDS:
                for form in GATE_FORMS[shard - 1::3]:
                    engine = backend + form
                    placed = (None,) if not BASELINE.string_timed_engine(engine) else (
                        OFFSETS if count in BASELINE.STRING_SIZES else (0,))
                    pair = paired_samples(count, engine, reference, [10 * limit] * (2 * blocks),
                                          [10.0] * (2 * blocks), placed)
                    for row in pair:
                        row.update(exit=0, timed_out=False, state="TERMINAL_DRAINED",
                                   stdout_sha256=printed_digest(row, count),
                                   stderr_sha256=hashlib.sha256(b"").hexdigest())
                    samples.extend(pair)
        receipts.append({
            "schema": 3, "shard": shard, "host": f"windows-{shard}", "blocks": blocks, "timed_rounds": ROUNDS,
            "code_offsets": list(OFFSETS),
            "identity": {"product": "xray-lang", "target": "windows-x86_64", "commit": commit,
                         "dirty": False, "buildProfile": "Release"},
            "compiler_sha256": "f" * 64, "python_version": "3.15.2", "samples": samples,
        })
    return receipts


def host_toolchain(test):
    """The native compiler and CLI of the CI step, or a skip outside CI when absent."""
    compiler = os.environ.get("NATIVE_CC") or shutil.which("cc") or shutil.which("cl")
    xray = ROOT / "build" / ("xray" + BASELINE.EXE)
    if not compiler or not xray.is_file():
        if os.environ.get("GITHUB_ACTIONS"):
            test.fail(f"CI must provide a native compiler and {xray}")
        test.skipTest("needs a native C compiler and a built xray CLI")
    return compiler, xray


def launch(command, cwd):
    return subprocess.run(list(map(str, command)), capture_output=True, cwd=cwd, timeout=120,
                          env=dict(os.environ, NO_COLOR="1"))


class StringBaselineTests(unittest.TestCase):
    def test_default_benchmarks_exclude_string(self):
        self.assertEqual(BASELINE.DEFAULT_BENCHES,
                         ("fib(32)", "loop 10M", "loop 100M", "mandelbrot", "print(1)",
                          "regex literal; print(1)"))
        self.assertEqual(BASELINE.BENCH_LABELS["string-append"], "String append")

    def test_workloads_append_and_print_length(self):
        self.assertIn('text+="x"', BASELINE.STRING_APPEND_XR)
        self.assertIn('text=text+"x"', BASELINE.STRING_APPEND_ASSIGN_XR)
        self.assertEqual(BASELINE.STRING_APPEND_XR,
                         BASELINE.STRING_APPEND_ASSIGN_XR.replace('text=text+"x"', 'text+="x"'))
        self.assertIn('text += "x"', BASELINE.STRING_APPEND_PY)
        self.assertIn("for _ in range(count):", BASELINE.STRING_APPEND_PY)
        self.assertNotIn("while", BASELINE.STRING_APPEND_PY)
        self.assertIn('b"\\n"', BASELINE.STRING_APPEND_PY)
        reference = BASELINE.STRING_APPEND_TIMED_C
        self.assertIn("realloc(text->data, next)", reference)
        self.assertIn("text->data[text->length] = '\\0';", reference)
        self.assertNotIn("noinline", reference)
        self.assertNotIn("volatile", reference)
        self.assertIn("clock_gettime(CLOCK_MONOTONIC, &now)", reference)
        self.assertIn("QueryPerformanceCounter(&counter)", reference)
        self.assertIn("for (int round = 0; round < @R@; ++round) {\n        String text = {0};", reference)
        # Only the append call lies between the two clock readings.
        self.assertIn("int64_t start = monotonic_nanos();\n"
                      "        if (!append((size_t)UINT64_C(@N@), &text)) { free(text.data); return 1; }\n"
                      "        int64_t stop = monotonic_nanos();", reference)
        self.assertIn('printf("%zu\\n%lld\\n", text.length, (long long)(stop - start))', reference)

    def test_timed_sources_time_the_unchanged_append_function(self):
        sources = (BASELINE.STRING_APPEND_XR, *(source for _, _, source in BASELINE.STRING_APPEND_FORMS))
        for source in sources:
            with self.subTest(source=source):
                timed = BASELINE.string_timed_source(source)
                program = source.removesuffix("print(append(@N@))\n")
                self.assertEqual(timed, "import time\n" + program + BASELINE.STRING_APPEND_TIMED_RUN)
                self.assertIn("fn append(count:i64)->i64 {", program)
                self.assertNotIn("print(", program)
        self.assertIn("    const start=time.nanos()\n    const length=append(@N@)\n    const stop=time.nanos()\n"
                      "    print(length)\n    print(stop-start)\n", BASELINE.STRING_APPEND_TIMED_RUN)
        self.assertIn("while(round<@R@){", BASELINE.STRING_APPEND_TIMED_RUN)
        with self.assertRaises(ValueError):
            BASELINE.string_timed_source(BASELINE.STRING_APPEND_PY)

    def test_timed_output_requires_exact_lf_repetitions(self):
        nanos = [1_500_000 + index for index in range(ROUNDS)]
        exact = BASELINE.string_timed_stdout(4_000_000, nanos)
        self.assertEqual(BASELINE.string_timed_output(exact, 4_000_000, ROUNDS), nanos)
        self.assertEqual(BASELINE.string_timed_output(b"1\n0\n" * ROUNDS, 1, ROUNDS), [0] * ROUNDS)
        lines = exact.split(b"\n")
        failures = {
            "CRLF": exact.replace(b"\n", b"\r\n"),
            "missing final LF": exact[:-1],
            "wrong length": exact.replace(b"4000000\n", b"3999999\n", 1),
            "one repetition short": b"\n".join(lines[:-3]) + b"\n",
            "extra repetition": exact + b"4000000\n1\n",
            "untimed output": b"4000000\n",
            "leading zero": exact.replace(b"\n1500000\n", b"\n01500000\n", 1),
            "negative": exact.replace(b"\n1500000\n", b"\n-1500000\n", 1),
            "sign": exact.replace(b"\n1500000\n", b"\n+1500000\n", 1),
            "space": exact.replace(b"\n1500000\n", b"\n1500000 \n", 1),
            "beyond a signed 64-bit count": exact.replace(b"\n1500000\n", b"\n" + b"9" * 19 + b"\n", 1),
        }
        for name, output in failures.items():
            with self.subTest(name=name):
                self.assertNotEqual(output, exact)
                self.assertIsNone(BASELINE.string_timed_output(output, 4_000_000, ROUNDS))

    def test_native_rows_exclude_process_start_and_exit(self):
        count = BASELINE.STRING_SIZES[0]
        engine = "Xray native"
        records = [r for r in passing_samples(3) if (r["label"], r["pair_engine"]) !=
                   (f"String append {count}", engine)]
        pair = paired_samples(count, engine, "C -O2", [0.0024] * 6, [0.002] * 6)
        # Launch jitter several times larger than the appends lands on the native side only.
        for row in pair:
            if row["engine"] == engine:
                row["seconds"] += 0.010
        wall = {name: sum(row["seconds"] for row in pair if row["engine"] == name) for name in (engine, "C -O2")}
        self.assertGreater(wall[engine] / wall["C -O2"], 2.0)
        result = BASELINE.string_performance_gate([*records, *pair], 3, OFFSETS)
        row = gate_row(result, count, engine)
        self.assertEqual(row["status"], "PASS")
        self.assertAlmostEqual(row["ratio"], 1.2)
        self.assertEqual(row["measure"], "in-process append")

    def test_native_rows_compare_the_fastest_repetition(self):
        count = BASELINE.STRING_SIZES[0]
        engine = "Xray native grouped"
        records = [r for r in passing_samples(2) if (r["label"], r["pair_engine"]) !=
                   (f"String append {count}", engine)]
        pair = paired_samples(count, engine, "C -O2", [0.013] * 4, [0.010] * 4)
        for row in pair:
            fastest = min(row["append_nanoseconds"])
            # A slow stretch of the runner covers all but one repetition of every launch.
            row["append_nanoseconds"] = [value * 3 if value != fastest else value
                                         for value in row["append_nanoseconds"]]
        result = BASELINE.string_performance_gate([*records, *pair], 2, OFFSETS)
        row = gate_row(result, count, engine)
        self.assertEqual(row["status"], "PASS")
        self.assertAlmostEqual(row["ratio"], 1.3)

    def test_measured_runner_noise_passes_and_a_slowed_append_fails(self):
        count = BASELINE.STRING_SIZES[0]
        engine = "Xray native"
        blocks = len(RUNNER_C) // 2
        records = [r for r in passing_samples(blocks) if (r["label"], r["pair_engine"]) !=
                   (f"String append {count}", engine)]
        # Launches measured at one placement: every offset sees the same distribution.
        for candidate, status, ratio in ((RUNNER_XRAY, "PASS", 1.295), (RUNNER_SLOWED, "FAIL", 1.796)):
            pair = paired_samples(count, engine, "C -O2", [value / 1e6 for value in candidate],
                                  [value / 1e6 for value in RUNNER_C])
            with self.subTest(status=status), mock.patch("builtins.print"):
                result = BASELINE.string_performance_gate([*records, *pair], blocks, OFFSETS)
                row = gate_row(result, count, engine)
                self.assertEqual(row["status"], status)
                self.assertAlmostEqual(row["ratio"], ratio, places=3)

    def test_assignment_ratios_compare_each_backend_to_its_compound_form(self):
        medians = {
            "String append 1": {"Xray VM": 4, "CPython": 2, "Xray native": 0.0, "C -O2": 0.0,
                                "Xray native assignment": 0.0},
            "String append 17": {"Xray VM": 4, "CPython": 2, "Xray VM assignment": 6,
                                 "Xray native": 2, "C -O2": 1, "Xray native assignment": 1},
        }
        self.assertEqual(BASELINE.string_ratios(medians), {
            "String append 1": {"vm_to_cpython": 2, "native_to_c": None, "assignment_native_to_compound": None},
            "String append 17": {"vm_to_cpython": 2, "native_to_c": 2,
                                 "assignment_vm_to_compound": 1.5, "assignment_native_to_compound": 0.5},
        })

    def test_string_gate_runs_adjacent_pairs_in_both_orders(self):
        engines = benchmark_engines((1, 1_000_000, *BASELINE.STRING_SIZES))
        controls = {backend + form: control for backend, control, _ in GATE_BACKENDS for form in GATE_FORMS}
        jobs = list(BASELINE.string_gate_jobs(engines, 2))
        visits = {(label, pair): [] for label in engines for pair in controls}
        for first, second in zip(jobs[0::2], jobs[1::2], strict=True):
            label, engine, command, sample, pair, offset = first
            control = controls[pair]
            # Both launches of a pair run back to back at the same placement.
            self.assertEqual((second[0], second[3], second[4], second[5]), (label, sample, pair, offset))
            self.assertEqual((engine, second[1]), (pair, control) if sample % 2 == 0 else (control, pair))
            for job in (first, second):
                program = engines[label][job[1]]
                self.assertEqual(job[2], program if offset is None else program[offset])
            visits[label, pair].append((sample, offset))
        for (label, pair), observed in visits.items():
            placed = BASELINE.string_gate_offsets(engines[label], pair)
            gated = int(label.removeprefix("String append ")) in BASELINE.STRING_SIZES
            self.assertEqual(placed, (None,) if not pair.startswith("Xray native") else OFFSETS if gated else (0,))
            with self.subTest(label=label, pair=pair):
                # Every sample visits every placement once, starting one placement further on.
                self.assertEqual(observed, [(sample, placed[(sample + index) % len(placed)])
                                            for sample in range(4) for index in range(len(placed))])

    def test_windows_shards_partition_the_complete_schedule(self):
        engines = benchmark_engines((1, 1_000_000, *BASELINE.STRING_SIZES))
        full = list(BASELINE.string_gate_jobs(engines, 2))
        shards = [list(BASELINE.string_gate_jobs(engines, 2, shard)) for shard in (1, 2, 3)]
        self.assertEqual(len({len(jobs) for jobs in shards}), 1)
        jobs = [(label, engine, tuple(command), sample, pair, offset) for shard in shards
                for label, engine, command, sample, pair, offset in shard]
        self.assertCountEqual(jobs, [(label, engine, tuple(command), sample, pair, offset)
                                     for label, engine, command, sample, pair, offset in full])

    def test_windows_shards_preserve_the_complete_ratio_gate(self):
        commit = "a" * 40
        receipts = windows_shard_receipts(commit)
        for receipt in receipts:
            receipt["host"] = "shared-windows-runner-name"
        merged = BASELINE.merged_string_gate(list(reversed(receipts)), commit, 2, OFFSETS)
        self.assertEqual(merged, BASELINE.string_performance_gate(passing_samples(2), 2, OFFSETS))
        self.assertEqual(merged["status"], "PASS")

        engine = "Xray VM grouped"
        label = f"String append {BASELINE.STRING_SIZES[0]}"
        for row in receipts[2]["samples"]:
            if row["label"] == label and row["engine"] == engine:
                row["seconds"] = 15.0
        with mock.patch("builtins.print"):
            merged = BASELINE.merged_string_gate(receipts, commit, 2, OFFSETS)
        self.assertEqual(merged["status"], "FAIL")
        self.assertEqual(gate_row(merged, BASELINE.STRING_SIZES[0], engine)["ratio"], 1.5)

    def test_windows_shards_rebuild_every_timed_output(self):
        commit = "a" * 40
        receipts = windows_shard_receipts(commit)
        label = f"String append {BASELINE.STRING_SIZES[0]}"
        engine = "Xray native grouped"
        rows = [i for i, row in enumerate(receipts[2]["samples"])
                if row["label"] == label and row["engine"] == engine]
        slower = [dict(row) for row in receipts[2]["samples"]]
        for index in rows:
            slower[index]["append_nanoseconds"] = [value * 3 // 2 for value in slower[index]["append_nanoseconds"]]
            slower[index]["stdout_sha256"] = printed_digest(slower[index], BASELINE.STRING_SIZES[0])
        with mock.patch("builtins.print"):
            merged = BASELINE.merged_string_gate([receipts[0], receipts[1], dict(receipts[2], samples=slower)],
                                                 commit, 2, OFFSETS)
        self.assertEqual(merged["status"], "FAIL")
        self.assertAlmostEqual(gate_row(merged, BASELINE.STRING_SIZES[0], engine)["ratio"], 1.3 * 1.5, places=6)

        first = rows[0]
        row = receipts[2]["samples"][first]
        failures = {
            "duration not printed": dict(row, append_nanoseconds=[value - 1 for value in row["append_nanoseconds"]]),
            "missing durations": {key: value for key, value in row.items() if key != "append_nanoseconds"},
            "one repetition short": dict(row, append_nanoseconds=row["append_nanoseconds"][:-1],
                                         stdout_sha256=printed_digest(dict(row, append_nanoseconds=
                                                                           row["append_nanoseconds"][:-1]),
                                                                      BASELINE.STRING_SIZES[0])),
            "untimed output": dict(row, stdout_sha256=hashlib.sha256(
                f"{BASELINE.STRING_SIZES[0]}\n".encode("ascii")).hexdigest()),
        }
        for name, invalid in failures.items():
            samples = list(receipts[2]["samples"])
            samples[first] = invalid
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "invalid sample"):
                BASELINE.merged_string_gate([receipts[0], receipts[1], dict(receipts[2], samples=samples)],
                                            commit, 2, OFFSETS)

    def test_windows_shards_reject_incomplete_or_mismatched_receipts(self):
        commit = "a" * 40
        first, second, last = windows_shard_receipts(commit)
        identity = first["identity"]
        failures = {
            "missing shard": [first, second],
            "duplicate shard": [first, second, last, first],
            "missing hostname": [first, second, dict(last, host=None)],
            "blank hostname": [first, second, dict(last, host="  ")],
            "wrong SHA": [dict(first, identity=dict(identity, commit="b" * 40)), second, last],
            "wrong target": [dict(first, identity=dict(identity, target="linux-x86_64")), second, last],
            "dirty CLI": [dict(first, identity=dict(identity, dirty=True)), second, last],
            "missing sample": [dict(first, samples=first["samples"][1:]), second, last],
            "duplicate sample": [dict(first, samples=[first["samples"][0], *first["samples"]]), second, last],
            "wrong order": [dict(first, samples=list(reversed(first["samples"]))), second, last],
            "missing build compiler": [dict(first, compiler_sha256=None), second, last],
            "process-wall receipt": [dict(first, schema=1), second, last],
            "single-placement receipt": [dict(first, schema=2), second, last],
            "other code offsets": [dict(first, code_offsets=[0]), second, last],
            "missing code offsets": [{key: value for key, value in first.items() if key != "code_offsets"},
                                     second, last],
            "other repetition count": [dict(first, timed_rounds=ROUNDS // 2), second, last],
            "missing repetition count": [{key: value for key, value in first.items() if key != "timed_rounds"},
                                         second, last],
        }
        for name, receipts in failures.items():
            with self.subTest(name=name), self.assertRaises(ValueError):
                BASELINE.merged_string_gate(receipts, commit, 2, OFFSETS)
        with self.assertRaises(ValueError):
            BASELINE.merged_string_gate([first, second, last], commit, 2, BASELINE.string_code_offsets(16))

    def test_windows_merge_annotates_invalid_receipts(self):
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            receipt = work / "receipt.json"
            receipt.write_text('{"shard": 1}\n', encoding="utf-8")
            result = subprocess.run(
                [sys.executable, str(ROOT / "scripts/new_path_baseline.py"), "--root", str(ROOT),
                 "--work", str(work), "--samples", "6", "--merge-string-gate-shards", str(receipt)],
                capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict",
            )
            message = "missing Windows hostname in String gate shard 1"
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout.strip(), f"::error title=Windows String gate receipt::{message}")
            self.assertEqual(result.stderr.strip(), message)
            self.assertFalse((work / "string-gate.json").exists())

    def test_windows_shards_reject_failed_or_inexact_functional_prechecks(self):
        commit = "a" * 40
        first, second, last = windows_shard_receipts(commit)
        precheck = next(i for i, row in enumerate(first["samples"]) if row["label"] == "String append 1000000")
        for index in (0, precheck):
            for field, value in (("stdout_sha256", "0" * 64), ("stderr_sha256", "0" * 64),
                                 ("exit", 1), ("status", "FAIL"), ("timed_out", True), ("seconds", float("nan")),
                                 ("offset", 16), ("offset", False)):
                samples = first["samples"].copy()
                samples[index] = dict(samples[index], **{field: value})
                with self.subTest(index=index, field=field), self.assertRaisesRegex(ValueError, "invalid sample"):
                    BASELINE.merged_string_gate([dict(first, samples=samples), second, last], commit, 2, OFFSETS)
        native = next(i for i, row in enumerate(first["samples"])
                      if row["label"] == f"String append {BASELINE.STRING_SIZES[0]}" and row["offset"] == OFFSETS[1])
        for value in (OFFSETS[2], None, str(OFFSETS[1])):
            samples = first["samples"].copy()
            samples[native] = dict(samples[native], offset=value)
            with self.subTest(offset=value), self.assertRaisesRegex(ValueError, "invalid sample"):
                BASELINE.merged_string_gate([dict(first, samples=samples), second, last], commit, 2, OFFSETS)

    def test_placement_means_compare_placements_not_one_layout(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        engine = "Xray native"
        # One build of each side is one placement; these two cost the old gate a failure.
        self.assertGreater(WINDOWS_XRAY[WINDOWS_OFFSETS.index(20)] / WINDOWS_C[0], 1.29)
        self.assertGreater(WINDOWS_C[WINDOWS_OFFSETS.index(48)] / WINDOWS_C[0], 1.26)
        records = [r for r in passing_samples(2, WINDOWS_OFFSETS) if (r["label"], r["pair_engine"]) != (label, engine)]

        def placed(times, factor=1.0):
            return lambda sample, offset: factor * times[WINDOWS_OFFSETS.index(offset)] / 1e6

        def gate(candidate, reference):
            pair = paired_samples(count, engine, "C -O2", candidate, reference, WINDOWS_OFFSETS, 4)
            with mock.patch("builtins.print") as printed:
                result = BASELINE.string_performance_gate([*records, *pair], 2, WINDOWS_OFFSETS)
            return result, gate_row(result, count, engine), printed
        result, row, _ = gate(placed(WINDOWS_XRAY), placed(WINDOWS_C))
        self.assertEqual(result["ratio_estimator"], "offset_mean_of_launch_medians")
        self.assertEqual(result["code_offsets"], list(WINDOWS_OFFSETS))
        self.assertAlmostEqual(row["ratio"], statistics.fmean(WINDOWS_XRAY) / statistics.fmean(WINDOWS_C))
        self.assertAlmostEqual(row["ratio"], 1.048, places=3)
        self.assertEqual(row["status"], "PASS")
        self.assertEqual([item["offset"] for item in row["offset_ratios"]], list(WINDOWS_OFFSETS))
        self.assertAlmostEqual(row["candidate_seconds"], statistics.fmean(WINDOWS_XRAY) / 1e6)
        self.assertAlmostEqual(row["reference_seconds"], statistics.fmean(WINDOWS_C) / 1e6)
        # Where about half of each side's placements are slow, their medians
        # land on different speeds; the mean over placements does not.
        self.assertGreater(statistics.median(WINDOWS_SPLIT_XRAY) / statistics.median(WINDOWS_SPLIT_C), 1.35)
        _, row, _ = gate(placed(WINDOWS_SPLIT_XRAY), placed(WINDOWS_SPLIT_C))
        self.assertAlmostEqual(row["ratio"], 1.077, places=3)
        self.assertEqual(row["status"], "PASS")
        # A product slower at every placement, like the deliberately slowed
        # append, still fails by the same margin.
        _, row, printed = gate(placed(WINDOWS_XRAY, 1.5), placed(WINDOWS_C))
        self.assertEqual(row["status"], "FAIL")
        self.assertAlmostEqual(row["ratio"], 1.5 * statistics.fmean(WINDOWS_XRAY) / statistics.fmean(WINDOWS_C))
        self.assertRegex(printed.call_args.args[0], r"over C -O2 1\.572 \(in-process append, offsets 1\.23\d-1\.99\d\)")

    def test_placement_means_follow_every_offset(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        engine = "Xray native grouped"
        records = [r for r in passing_samples(2) if (r["label"], r["pair_engine"]) != (label, engine)]
        # One slow launch per offset moves nothing; one offset slow in every launch moves the mean.
        slow_launch = paired_samples(count, engine, "C -O2",
                                     lambda sample, offset: 13.0 if (sample, offset) != (1, OFFSETS[0]) else 40.0,
                                     [10.0] * 4, samples=4)
        row = gate_row(BASELINE.string_performance_gate([*records, *slow_launch], 2, OFFSETS), count, engine)
        self.assertAlmostEqual(row["ratio"], 1.3)
        slow_offset = paired_samples(count, engine, "C -O2",
                                     lambda sample, offset: 14.0 if offset == OFFSETS[0] else 13.0, [10.0] * 4,
                                     samples=4)
        with mock.patch("builtins.print"):
            row = gate_row(BASELINE.string_performance_gate([*records, *slow_offset], 2, OFFSETS), count, engine)
        self.assertAlmostEqual(row["ratio"], 1.325)
        self.assertEqual(row["status"], "FAIL")
        self.assertEqual([item["ratio"] for item in row["offset_ratios"]], [1.4, 1.3, 1.3, 1.3])

    def test_string_gate_checks_each_form_against_its_own_reference(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        engine = "Xray native local const"
        records = passing_samples(2)
        records = [retimed(row, 26.0 if row["engine"] == engine else 20.0)
                   if (row["label"], row["pair_engine"]) == (label, engine) else row for row in records]
        records.extend(paired_samples(1_000_000, engine, "C -O2", [20.0] * 4, [1.0] * 4, (0,)))
        result = BASELINE.string_performance_gate(records, 2, OFFSETS)
        self.assertEqual(result["status"], "PASS")
        self.assertEqual(len(result["rows"]), 36)
        limits = {(count, backend + form): (reference, limit) for count in BASELINE.STRING_SIZES
                  for backend, reference, limit in GATE_BACKENDS for form in GATE_FORMS}
        self.assertEqual({(r["count"], r["engine"]): (r["reference"], r["limit"]) for r in result["rows"]}, limits)
        for row in result["rows"]:
            native = row["reference"] == "C -O2"
            self.assertEqual(row["ratio"], row["limit"])
            self.assertEqual(row["offset_ratios"], [{"offset": offset, "ratio": row["limit"]}
                                                    for offset in (OFFSETS if native else (None,))])
            self.assertEqual(row["measure"], "in-process append" if native else "process wall")

    def test_string_gate_still_rejects_persistent_regressions(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        records = passing_samples(3)
        slow = {"Xray VM local const": 12.0, "Xray native grouped": 14.0}
        records = [retimed(row, slow[row["engine"]]) if row["label"] == label and row["engine"] in slow else row
                   for row in records]
        with mock.patch("builtins.print"):
            result = BASELINE.string_performance_gate(records, 3, OFFSETS)
        self.assertEqual(result["status"], "FAIL")
        self.assertEqual({(row["count"], row["engine"]): row["ratio"] for row in result["rows"]
                          if row["status"] == "FAIL"},
                         {(count, "Xray VM local const"): 1.2, (count, "Xray native grouped"): 1.4})

    def test_string_gate_requires_complete_valid_samples(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        for engine, control, field, invalid_values, neighbour in (
                ("Xray VM local const", "CPython", "seconds",
                 {"missing duration": None, "zero": 0.0, "negative": -1.0, "infinite": float("inf"),
                  "nan": float("nan")}, "Xray VM"),
                ("Xray native local const", "C -O2", "append_nanoseconds",
                 {"missing duration": None, "no repetitions": [], "zero": [0] * ROUNDS,
                  "negative": [-1, *[10**9] * (ROUNDS - 1)], "fractional": [1.5e9] * ROUNDS,
                  "boolean": [True] * ROUNDS, "text": ["1000"] * ROUNDS, "overflow": [2**63] * ROUNDS,
                  "single value": 10**9}, "Xray native")):
            records = passing_samples(2)
            index = next(i for i, row in enumerate(records) if row["label"] == label
                         and row["pair_engine"] == engine and row["engine"] == control and row["sample"] == 0)
            reference = records[index]
            others = records[:index] + records[index + 1:]
            huge = [10**306] * ROUNDS if field == "append_nanoseconds" else 1e308
            overflow = [dict(row, **{field: huge}) if row["label"] == label
                        and row["engine"] == engine else row for row in records]
            timed = BASELINE.string_timed_engine(engine)
            failures = {"missing": others, "duplicate": [*records, reference.copy()],
                        "out of range": [*others, dict(reference, sample=4)],
                        "unknown offset": [*others, dict(reference, offset=8 if timed else 0)],
                        "offset as text": [*others, dict(reference, offset="0" if timed else "")],
                        "offset as boolean": [*others, dict(reference, offset=False)],
                        "wrong reference": [*others, dict(reference, engine="Lua")],
                        "failed": [*others, dict(reference, status="FAIL")],
                        "total overflow": overflow,
                        **{name: [*others, dict(reference, **{field: value})]
                           for name, value in invalid_values.items()}}
            for invalid, samples in failures.items():
                with self.subTest(engine=engine, invalid=invalid), mock.patch("builtins.print"):
                    result = BASELINE.string_performance_gate(samples, 2, OFFSETS)
                    self.assertEqual(result["status"], "FAIL")
                    row = gate_row(result, count, engine)
                    self.assertEqual(row["status"], "FAIL")
                    self.assertIsNone(row["ratio"])
                    self.assertEqual(gate_row(result, count, neighbour)["status"], "PASS")

    def test_gate_bench_retains_the_pair_identity_for_every_invocation(self):
        count = BASELINE.STRING_SIZES[0]
        label = f"String append {count}"
        engines = benchmark_engines((count,))
        jobs = list(BASELINE.string_gate_jobs(engines, 2))
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            output, timed, errors = work / "program.stdout", work / "timed.stdout", work / "program.stderr"
            output.write_bytes(f"{count}\n".encode())
            nanos = list(range(2_000_000, 2_000_000 + ROUNDS))
            timed.write_bytes(BASELINE.string_timed_stdout(count, nanos))
            errors.write_bytes(b"")
            args = argparse.Namespace(prepared_bench=None, work=work, samples=2, timeout=30, gate_string=True,
                                      string_bench={"expected_stdout": {label: output.read_bytes().hex()},
                                                    "timed_rounds": {label: ROUNDS}, "artifacts": {}})

            def launch(command, *_):
                printed = timed if BASELINE.string_timed_engine(command[0]) else output
                return {"exit": 0, "stdout": str(printed), "stderr": str(errors), "seconds": 1.0}

            with mock.patch.object(BASELINE, "bench_programs", return_value=(engines, {})), \
                    mock.patch.object(BASELINE, "string_command", side_effect=launch) as command, \
                    mock.patch("builtins.print"):
                result, details = BASELINE.bench(args, ROOT)
            records = json.loads((work / "string-samples.json").read_text(encoding="utf-8"))
            receipts = (work / "string-samples.jsonl").read_text(encoding="utf-8").splitlines()
            self.assertEqual([json.loads(line) for line in receipts], records)
            self.assertEqual([call.args[0] for call in command.call_args_list], [job[2] for job in jobs])
            self.assertEqual(len({call.args[2] for call in command.call_args_list}), len(jobs))
            self.assertEqual([(r["label"], r["engine"], r["sample"], r["pair_engine"], r["offset"]) for r in records],
                             [(label, engine, sample, pair, offset) for label, engine, _, sample, pair, offset in jobs])
            self.assertTrue(all(row["status"] == "PASS" for row in records))
            for row in records:
                self.assertEqual(row.get("append_nanoseconds"),
                                 nanos if BASELINE.string_timed_engine(row["engine"]) else None)
            self.assertEqual(result[label]["C -O2"], 0.002)
            self.assertEqual(result[label]["CPython"], 1.0)
            self.assertEqual(details[label]["Xray native grouped"]["samples_seconds"], [0.002] * (4 * len(OFFSETS)))

    def test_timed_reference_compiles_and_times_each_repetition(self):
        compiler, _ = host_toolchain(self)
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            source, product = work / "reference.c", work / ("reference" + BASELINE.EXE)
            source.write_text(BASELINE.STRING_APPEND_TIMED_C.replace("@N@", "100000").replace("@R@", str(ROUNDS)),
                              encoding="utf-8", newline="\n")
            built = launch(BASELINE.string_reference_command(compiler, source, product), work)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = launch([product], work)
            self.assertEqual((ran.returncode, ran.stderr), (0, b""))
            nanos = BASELINE.string_timed_output(ran.stdout, 100_000, ROUNDS)
            self.assertIsNotNone(nanos, ran.stdout[:200])
            self.assertGreater(min(nanos), 0)

    def test_timed_xray_program_builds_and_times_each_repetition(self):
        compiler, xray = host_toolchain(self)
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            source, product = work / "append.xr", work / ("append" + BASELINE.EXE)
            template = BASELINE.string_timed_source(BASELINE.STRING_APPEND_FORMS[-1][2])
            source.write_text(template.replace("@N@", "100000").replace("@R@", str(ROUNDS)),
                              encoding="utf-8", newline="\n")
            built = launch([xray, "build", source, "--cc", compiler, "-o", product], work)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = launch([product], work)
            self.assertEqual((ran.returncode, ran.stderr), (0, b""))
            nanos = BASELINE.string_timed_output(ran.stdout, 100_000, ROUNDS)
            self.assertIsNotNone(nanos, ran.stdout[:200])
            self.assertGreater(min(nanos), 0)

    def test_windows_reference_uses_optimized_static_crt(self):
        command = BASELINE.string_reference_command("clang-cl.exe", pathlib.Path("ref.c"), pathlib.Path("ref.exe"))
        for flag in ("/O2", "/Ob2", "/MT", "/std:c11", "/clang:-ffp-contract=off"):
            self.assertIn(flag, command)
        self.assertEqual(command[-2:], ["/Foref.obj", "/Feref.exe"])

    def test_code_offsets_spread_over_one_instruction_line(self):
        self.assertEqual(BASELINE.string_code_offsets(16), tuple(range(0, 64, 4)))
        self.assertEqual(BASELINE.string_code_offsets(4), (0, 16, 32, 48))
        self.assertEqual(BASELINE.string_code_offsets(1), (0,))
        for count in (0, 3, 32):
            with self.subTest(count=count), self.assertRaises(ValueError):
                BASELINE.string_code_offsets(count)
        self.assertEqual(BASELINE.string_nop_bytes("arm64"), 4)
        self.assertEqual(BASELINE.string_nop_bytes("aarch64"), 4)
        self.assertEqual(BASELINE.string_nop_bytes("AMD64"), 1)
        self.assertEqual(BASELINE.string_nop_bytes("x86_64"), 1)
        with self.assertRaises(ValueError):
            BASELINE.string_nop_bytes("riscv64")
        # Every offset is a whole number of no-ops on both widths.
        for offset in BASELINE.string_code_offsets(16):
            for width in (1, 4):
                BASELINE.string_padding(offset, False, width)
        self.assertEqual(BASELINE.string_padding(0, True, 1), "")
        self.assertEqual(BASELINE.string_padding(3, True, 1), "    __nop(); __nop(); __nop();\n")
        self.assertEqual(BASELINE.string_padding(16, False, 4), '    __asm__ volatile(".rept 4\\n\\tnop\\n\\t.endr");\n')
        self.assertEqual(BASELINE.string_padding(16, False, 1), '    __asm__ volatile(".rept 16\\n\\tnop\\n\\t.endr");\n')
        with self.assertRaises(ValueError):
            BASELINE.string_padding(6, False, 4)

    def test_placement_pads_only_before_the_held_loop(self):
        program = ('#include <stdint.h>\n#include "xray_native_runtime.h"\n'
                   "static int64_t xrl_f8(int64_t p0) {\n    return p0;\n}\n"
                   "static void xrl_f3(XrtModuleState * p0) {\n    unsigned char *xrl_he4 = NULL;\n"
                   "bb1: ;\n    goto bb1;\n}\n")
        self.assertEqual(BASELINE.string_placed_program(program, 0, True, 1), program)
        placed = BASELINE.string_placed_program(program, 8, False, 4)
        self.assertEqual(placed, program.replace("static void xrl_f3(XrtModuleState * p0) {\n",
                                                 "static void xrl_f3(XrtModuleState * p0) {\n"
                                                 '    __asm__ volatile(".rept 2\\n\\tnop\\n\\t.endr");\n'))
        placed = BASELINE.string_placed_program(program, 2, True, 1)
        self.assertTrue(placed.startswith("#include <intrin.h>\n#include <stdint.h>\n"))
        self.assertIn("static void xrl_f3(XrtModuleState * p0) {\n    __nop(); __nop();\n    unsigned char", placed)
        self.assertIn("static int64_t xrl_f8(int64_t p0) {\n    return p0;", placed)
        with self.assertRaisesRegex(ValueError, "holds no String view"):
            BASELINE.string_placed_program(program.replace("xrl_he4", "xrl_v4"), 4, False, 4)
        reference = BASELINE.STRING_APPEND_TIMED_C
        self.assertEqual(BASELINE.string_placed_reference(reference, 0, True, 1), reference)
        placed = BASELINE.string_placed_reference(reference, 4, True, 1)
        self.assertTrue(placed.startswith("#define _POSIX_C_SOURCE 199309L\n#include <intrin.h>\n#include <stdint.h>\n"))
        self.assertIn("static int append(size_t count, String *text) {\n    __nop(); __nop(); __nop(); __nop();\n"
                      "    for (size_t i = 0; i < count; ++i) {", placed)
        self.assertEqual(BASELINE.string_placed_reference(reference, 4, False, 4).replace(
            '    __asm__ volatile(".rept 1\\n\\tnop\\n\\t.endr");\n', ""), reference)

    def test_string_timing_refuses_each_instrumented_runtime(self):
        kinds = ("ASAN", "UBSAN", "TSAN", "MSAN")
        with tempfile.TemporaryDirectory() as directory:
            build = pathlib.Path(directory)
            generated = build / "generated"
            generated.mkdir()
            for active in kinds:
                with self.subTest(active=active):
                    (build / "CMakeCache.txt").write_text(
                        "".join(f"ENABLE_{kind}:BOOL={int(kind == active)}\n" for kind in ("TSAN", "MSAN")),
                        encoding="utf-8")
                    (generated / "xray_native_link_paths.h").write_text(
                        "".join(f"#define XRT_NATIVE_{kind} {int(kind == active)}\n" for kind in ("ASAN", "UBSAN")),
                        encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "uninstrumented runtime"):
                        BASELINE.string_native_toolchain(ROOT, build, "cc")

    def test_offset_builds_use_the_cli_compile_and_link_commands(self):
        cli = (ROOT / "src/app/cli/xcli_lir_native.c").read_text(encoding="utf-8")

        def release_body(name, following):
            body = cli[cli.index(f"static bool {name}("):cli.index(following)]
            # The gate refuses instrumented runtimes, so their flags never apply.
            sanitizer = r"(?:XRT_NATIVE_(?:ASAN|UBSAN)\b|defined\(XR_BUILD_(?:TSAN|MSAN)\))"
            return re.sub(rf"^#if {sanitizer}[^\n]*\n.*?(?:^#else\n(.*?))?^#endif\n",
                          lambda match: match[1] or "", body.replace("\\\n", " "),
                          flags=re.MULTILINE | re.DOTALL)

        def literals(body):
            return re.findall(r'"([/-][^"]*)"', body)

        def compile_flags(body):
            # Read the optimization flag of `xray build` at its position in argv.
            optimization, = re.finditer(r'const char \*optimization = unoptimized \? "[^"]+" : ("[^"]+");', body)
            body = body[:optimization.start()] + body[optimization.end():]
            self.assertEqual(body.count("native_arg(command, optimization)"), 1)
            return literals(body.replace("native_arg(command, optimization)", f"native_arg(command, {optimization[1]})"))

        body = release_body("native_compile", "static bool native_link(")
        windows, posix = body.split("#if XR_OS_WINDOWS", 1)[1].split("#else", 1)
        windows_compile, posix_compile = compile_flags(windows), compile_flags(posix)
        link = literals(release_body("native_link", "static void native_workspace_cleanup_position("))
        windows_link, posix_link = link[:link.index("-o")], link[link.index("-o"):]
        self.assertEqual(posix_link[-2:], ["-lm", "-pthread"])

        def flags(command):
            joined = {"-Iinc": "-I", "/Iinc": "/I", "/Fop.obj": "/Fo", "/OUT:p": "/OUT:"}
            return [joined.get(arg, arg) for arg in command if arg[:1] in ("-", "/")]
        posix = {"compiler": "cc", "include": "inc", "libraries": ["librt.a"], "crt": 0, "msvc": False,
                 "clang_cl": False, "nop_bytes": 4, "system": "Linux"}
        darwin = dict(posix, system="Darwin", sysroot="sdk", arch="arm64")
        source, product = pathlib.Path("p.c"), pathlib.Path("p")
        compile_linux, link_linux = BASELINE.string_native_commands(posix, source, product)
        compile_darwin, link_darwin = BASELINE.string_native_commands(darwin, source, product)
        self.assertEqual(flags(compile_darwin), posix_compile)
        self.assertEqual(flags(compile_linux), [flag for flag in posix_compile if flag not in ("-isysroot", "-arch")])
        self.assertEqual(flags(link_darwin), [flag for flag in posix_link if flag not in
                                              ("-Wl,--gc-sections", "-Wl,--start-group", "-Wl,--end-group")])
        self.assertEqual(flags(link_linux), [flag for flag in posix_link if flag not in
                                             ("-Wl,-dead_strip", "-Wl,-stack_size,0x800000", "-isysroot", "-arch")])
        self.assertEqual(link_linux[link_linux.index("-Wl,--start-group") + 1], "librt.a")
        # MSVC reads INCLUDE and LIB where the CLI names the same directories.
        for clang in (False, True):
            for crt, crt_flag in enumerate(BASELINE.WINDOWS_CRT_FLAGS):
                toolchain = dict(posix, msvc=True, clang_cl=clang, crt=crt, linker="link.exe")
                compile_command, link_command = BASELINE.string_native_commands(toolchain, source, product)
                expected = [flag for flag in windows_compile if flag not in (*BASELINE.WINDOWS_CRT_FLAGS, "/X")]
                expected.insert(expected.index("/O2") + 1, crt_flag)
                if clang:
                    expected = [flag for flag in expected if flag not in
                                ("/fp:precise", "/experimental:c11atomics")]
                else:
                    expected.remove("/clang:-ffp-contract=off")
                self.assertEqual(flags(compile_command), [flag for flag in expected if flag != "/I"][:-1] + ["/I", "/Fo"])
                self.assertEqual(flags(link_command), [flag for flag in windows_link if flag != "/LIBPATH:"])
        host = (ROOT / "src/app/toolchain/xtc_host_toolchain_windows.inc.c").read_text(encoding="utf-8")
        crt_table = re.search(r"crt_names\[4\]\[3\] = \{(.*?)\};", host, re.DOTALL).group(1)
        self.assertEqual([tuple(pathlib.PurePosixPath(name).name.lower() for name in re.findall(r'"([^"]+)"', row))
                          for row in re.findall(r"\{([^{}]*)\}", crt_table)], list(BASELINE.WINDOWS_CRT_LIBRARIES))
        names = re.search(r"const char \*const names\[\] = \{(.*?)\};", host, re.DOTALL).group(1)
        listed = [pathlib.PurePosixPath(name).name.lower() for name in re.findall(r'"([^"]+)"', names)]
        self.assertEqual(listed, ["oldnames.lib", *BASELINE.WINDOWS_SYSTEM_LIBRARIES])
        toolchain = dict(posix, msvc=True, linker="link.exe")
        _, link_command = BASELINE.string_native_commands(toolchain, source, product)
        crt = BASELINE.WINDOWS_CRT_LIBRARIES[0]
        expected_libraries = ["librt.a", crt[0], "oldnames.lib", crt[1], crt[2],
                              *BASELINE.WINDOWS_SYSTEM_LIBRARIES]
        self.assertEqual(link_command[-len(expected_libraries):], expected_libraries)

    def test_padded_products_build_and_run_on_the_host(self):
        compiler, xray = host_toolchain(self)
        build = ROOT / "build"
        toolchain = BASELINE.string_native_toolchain(ROOT, build, compiler)
        offset = BASELINE.string_code_offsets(16)[3]
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            source, generated = work / "append.xr", work / "append.c"
            template = BASELINE.string_timed_source(BASELINE.STRING_APPEND_FORMS[-1][2])
            source.write_text(template.replace("@N@", "100000").replace("@R@", str(ROUNDS)),
                              encoding="utf-8", newline="\n")
            built = launch([xray, "build", "--c-only", source, "-o", generated], work)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            placed = work / "append_at.c"
            placed.write_text(BASELINE.string_placed_program(generated.read_text(encoding="utf-8"), offset,
                                                             toolchain["msvc"], toolchain["nop_bytes"]),
                              encoding="utf-8", newline="\n")
            reference = work / "reference_at.c"
            reference.write_text(BASELINE.string_placed_reference(
                BASELINE.STRING_APPEND_TIMED_C.replace("@N@", "100000").replace("@R@", str(ROUNDS)),
                offset, toolchain["msvc"], toolchain["nop_bytes"]), encoding="utf-8", newline="\n")
            products = [work / ("append_at" + BASELINE.EXE), work / ("reference_at" + BASELINE.EXE)]
            commands = [*BASELINE.string_native_commands(toolchain, placed, products[0]),
                        BASELINE.string_reference_command(compiler, reference, products[1])]
            for command in commands:
                done = launch(command, work)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            for product in products:
                ran = launch([product], work)
                self.assertEqual((ran.returncode, ran.stderr), (0, b""))
                nanos = BASELINE.string_timed_output(ran.stdout, 100_000, ROUNDS)
                self.assertIsNotNone(nanos, ran.stdout[:200])
                self.assertGreater(min(nanos), 0)

    def test_timeout_retains_streams_after_drain(self):
        with tempfile.TemporaryDirectory() as directory:
            prefix = pathlib.Path(directory) / "timeout"
            with mock.patch("xray_process.run_child", side_effect=subprocess.TimeoutExpired(["test"], 30)):
                row = BASELINE.string_command(["test"], {}, prefix, 60)
            self.assertEqual(row["exit"], 124)
            self.assertEqual(row["limit_seconds"], 30)
            self.assertEqual(row["state"], "TERMINAL_DRAINED")
            self.assertTrue(pathlib.Path(row["stdout"]).is_file())
            self.assertTrue(pathlib.Path(row["stderr"]).is_file())

    def test_prepared_product_change_rejected_before_execution(self):
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            product = work / "product"
            product.write_bytes(b"original")
            prepared = work / "prepared.json"
            prepared.write_text(json.dumps({
                "script_sha256": hashlib.sha256(pathlib.Path(BASELINE.__file__).read_bytes()).hexdigest(),
                "artifacts": {str(product): hashlib.sha256(b"original").hexdigest()},
                "engines": {}, "environment": {}, "string_bench": {}}), encoding="utf-8")
            product.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "input or product changed"):
                BASELINE.bench(argparse.Namespace(prepared_bench=prepared), ROOT)

    def test_wrong_lf_output_retains_failed_sample(self):
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            output, errors = work / "out", work / "err"
            output.write_bytes(b"17\r\n")
            errors.write_bytes(b"")
            args = argparse.Namespace(prepared_bench=None, work=work, samples=1, timeout=30,
                                      string_bench={"expected_stdout": {"String append 17": b"17\n".hex()}})
            row = {"exit": 0, "stdout": str(output), "stderr": str(errors), "seconds": 0.1}
            with mock.patch.object(BASELINE, "bench_programs", return_value=(
                    {"String append 17": {"CPython": ["test"]}}, {})), \
                    mock.patch.object(BASELINE, "string_command", return_value=row):
                with self.assertRaises(SystemExit):
                    BASELINE.bench(args, ROOT)
            samples = json.loads((work / "string-samples.json").read_text(encoding="utf-8"))
            self.assertEqual(samples[0]["status"], "FAIL")
            self.assertEqual(output.read_bytes(), b"17\r\n")


if __name__ == "__main__":
    unittest.main()
