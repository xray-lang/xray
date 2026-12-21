"""Reviews accept one exact input and leave every other comparison in force."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_corpus as gate
import acceptance_reviews as reviews
import acceptance_runner as runner
from test_acceptance_variation import digest, observation, stage

PANIC = b"[Uncaught Panic] E0445: negative size\n"


def rewritten(key="case.xr", stdout=b"two\n", text=b"rewritten", **fields):
    return dict(observation(stdout), id=key, path=key, sha256=digest(text), **fields)


def failing(key="case.xr", code=1, native=None):
    ends = [stage(stderr=PANIC) | dict(status="exception", exit_code=end, first_diagnostic=PANIC.decode().strip())
            for end in (code, code if native is None else native)]
    return rewritten(key) | dict(vm=ends[0], native=ends[1])


def refused(line):
    failure = stage(stderr=line.encode()) | dict(status="rejected", exit_code=1, first_diagnostic=line)
    return rewritten() | dict(check=failure, vm=failure, build=failure,
                              native={"status": "not_run", "reason": "build failed"})


def tested(*cases, status="pass", text=b"case"):
    return dict(observation(), group="regression", sha256=digest(text),
                test=stage() | dict(status=status, exit_code=int(status != "pass"),
                                    file=dict(cases=[dict(name=n, status=s) for n, s in cases])))


def approve(before, after, **fields):
    return {c["id"]: reviews.record(c) | fields for c in runner.input_changes(before, after)}


class Records(unittest.TestCase):
    def test_review_covers_everything_the_program_receives(self):
        old, new = observation(), rewritten()
        records = approve([old], [new])
        self.assertEqual(runner.compare([old], [new], records), [])
        for field, value in (("sha256", digest(b"later")), ("args", ["-v"]), ("stdin", "case.stdin"),
                             ("stdin_sha256", digest(b"data")), ("workers", 3), ("has_tests", True),
                             ("exclusive", True), ("oracle", dict(exit=0, stdout_sha256="", stderr_sha256=""))):
            with self.subTest(field=field):
                later = dict(new, **{field: value})
                self.assertTrue(any("changed input" in e for e in runner.compare([old], [later], records)))

    def test_review_of_a_removal_and_of_a_change_are_not_interchangeable(self):
        old, new, kept = observation(), rewritten(), rewritten("kept.xr")
        change, = runner.input_changes([old], [new])
        removal = {"case.xr": {"removed": reviews.digest(change["before"])}}
        self.assertEqual(runner.compare([old, kept], [kept], removal), [])
        self.assertTrue(runner.compare([old], [new], removal))
        self.assertTrue(runner.compare([old, kept], [kept], {"case.xr": reviews.record(change)}))
        # The program came back in another form and is removed again.
        self.assertTrue(runner.compare([new, kept], [kept], removal))

    def test_malformed_reviews_are_errors(self):
        good = {"a.xr": {"input": "a" * 64, "exit": 3}, "b.xr": {"removed": "b" * 64}}
        self.assertEqual(reviews.parse(reviews.render(good)), good)
        for entry in ({}, None, "a" * 64, {"input": "A" * 64}, {"input": "a" * 63}, {"input": None},
                      {"input": "a" * 64, "removed": "a" * 64}, {"removed": "a" * 64, "exit": 1},
                      {"input": "a" * 64, "reason": "x"}, {"exit": 1},
                      *({"input": "a" * 64, "exit": code} for code in (0, 256, True, "1", None))):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                reviews.parse(json.dumps({"a.xr": entry}).encode())
        line = json.dumps({"input": "a" * 64})
        with self.assertRaisesRegex(ValueError, "two reviews"):
            reviews.parse(f'{{"a.xr": {line}, "a.xr": {line}}}'.encode())
        for raw in (b"[]", b"null"):
            with self.assertRaises(ValueError):
                reviews.parse(raw)

    def test_checked_in_reviews_have_one_sorted_line_each(self):
        raw = reviews.FILE.read_bytes().replace(b"\r\n", b"\n")
        records = reviews.load()
        self.assertEqual(raw, reviews.render(records))
        self.assertEqual(len(raw.splitlines()), len(records) + 2 if records else 1)


class Comparison(unittest.TestCase):
    def check(self, old, new, **fields):
        return runner.compare([old], [new], approve([old], [new], **fields))

    def test_rewritten_program_still_has_to_run_on_both_backends(self):
        old = observation()
        self.assertTrue(any("accepted output changed" in e for e in runner.compare([old], [rewritten()])))
        self.assertEqual(self.check(old, rewritten()), [])
        self.assertIn("case.xr: lost backend agreement", self.check(old, rewritten() | dict(vm=stage(b"other\n"))))
        self.assertTrue(self.check(old, refused("case.xr:1:2: error: E0331: unknown name")))
        self.assertTrue(self.check(old, rewritten() | dict(native=stage() | dict(status="timeout", exit_code=None))))

    def test_rewrite_may_not_lose_the_backend_that_still_worked(self):
        gap = stage() | dict(status="failure", exit_code=1)
        old, new = observation() | dict(native=gap), rewritten() | dict(native=gap)
        self.assertEqual(self.check(old, new), [])
        new["vm"] = stage() | dict(status="timeout", exit_code=None)
        self.assertEqual(self.check(old, new), ["case.xr: vm pass -> timeout"])

    def test_rewritten_refusal_may_move_its_diagnostic_but_not_stop_refusing_alike(self):
        old = dict(refused("case.xr:1:2: error: E0331: unknown name"), sha256=digest(b"case"))
        new = refused("case.xr:3:2: error: E0333: unknown field")
        self.assertTrue(any("diagnostic changed" in e for e in runner.compare([old], [new])))
        self.assertEqual(self.check(old, new), [])
        new["vm"] = dict(new["vm"], first_diagnostic="case.xr:9:9: error: E0333: elsewhere")
        self.assertIn("case.xr: lost backend agreement", self.check(old, new))

    def test_failing_program_needs_the_exit_status_in_its_review(self):
        base, old = observation(), dict(observation(), id="old.xr", path="old.xr")
        for before in ([old], [old, base]):
            with self.subTest(added=len(before) == 1):
                def errors(new, **fields):
                    return runner.compare(before, [old, new], approve(before, [old, new], **fields))

                self.assertTrue(errors(failing()))
                self.assertEqual(errors(failing(), exit=1), [])
                for bad in (failing(code=2), failing(native=2), rewritten(),
                            failing() | dict(build=stage() | dict(status="failure", exit_code=1))):
                    self.assertTrue(any("reviewed exit status 1" in e for e in errors(bad, exit=1)))

    def test_rewritten_file_may_drop_a_test_but_not_fail_one(self):
        old = tested(("a", "passed"), ("b", "passed"), ("c", "skipped"))
        self.assertEqual(self.check(old, tested(("a", "passed"), ("c", "skipped"), text=b"new")), [])
        for status in ("failed", "skipped", "not_run"):
            with self.subTest(status=status):
                errors = self.check(old, tested(("a", status), status="failure", text=b"new"))
                self.assertIn(f"case.xr::a: passed -> {status}", errors)
                self.assertIn("case.xr: test pass -> failure", errors)
                self.assertTrue(self.check(old, tested(("added", status), text=b"new")))

    def test_review_does_not_reach_another_program(self):
        other = dict(observation(), id="other.xr", path="other.xr")
        drifted = dict(other, vm=stage(b"2\n"), native=stage(b"2\n"))
        old, new = [observation(), other], [rewritten(), drifted]
        records = approve([observation()], [rewritten()])
        self.assertEqual(runner.compare(old, new, records),
                         [f"other.xr: {name} accepted output changed" for name in ("vm", "native")])


class Command(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.file = self.root / "reviews.json"
        self.file.write_bytes(b"{}\n")

    def review(self, before, after, **kwargs):
        log = io.StringIO()
        with (patch.object(gate, "_snapshot", side_effect=[before, after]),
              patch.object(gate.inputs, "_git", side_effect=["f" * 40 + "\n", "e" * 40 + "\n"]),
              redirect_stdout(log)):
            return gate.review("main", "HEAD", path=self.file, **kwargs), log.getvalue()

    def test_listed_changes_are_recorded_once(self):
        oracle = gate.inputs._oracle(0, b"two\n", b"")
        before = [observation(), rewritten("gone.xr")]
        after = [rewritten(), rewritten("new.xr"), rewritten("checked.xr", oracle=oracle)]
        status, log = self.review(before, after)
        self.assertEqual((status, self.file.read_bytes()), (1, b"{}\n"))
        self.assertIn("4 input changes, 0 reviewed, 3 to review", log)
        for line in ("changed case.xr (sha256)", "removed gone.xr", "added new.xr"):
            self.assertIn("  " + line + "\n", log)
        self.assertNotIn("  added checked.xr", log)
        self.assertEqual(self.review(before, after, write=True)[0], 0)
        records = reviews.load(self.file)
        self.assertEqual({k: list(v) for k, v in records.items()},
                         {"case.xr": ["input"], "gone.xr": ["removed"], "new.xr": ["input"]})
        self.assertEqual(self.review(before, after)[0], 0)
        self.assertEqual(runner.compare(before, after, records), [])

    def test_recording_keeps_other_reviews_and_a_stated_exit(self):
        kept = {"input": "a" * 64}
        self.file.write_bytes(reviews.render({"case.xr": {"input": "b" * 64, "exit": 1}, "other.xr": kept}))
        self.review([observation()], [failing()], write=True)
        records = reviews.load(self.file)
        self.assertEqual(records["other.xr"], kept)
        self.assertEqual(runner.compare([observation()], [failing()], records), [])

    def test_snapshot_reads_committed_bytes_despite_line_ending_conversion(self):
        origin = self.root / "origin"
        settings = ("user.name=t", "user.email=t@localhost", "commit.gpgsign=false")
        git = ["git", "-C", str(origin), *(word for item in settings for word in ("-c", item))]
        subprocess.run(["git", "init", "--quiet", str(origin)], check=True)
        (origin / "a.xr").write_bytes(b"print(1)\n")
        subprocess.run([*git, "add", "a.xr"], check=True)
        subprocess.run([*git, "commit", "--quiet", "-m", "one"], check=True)
        (origin / "a.xr").write_bytes(b"uncommitted\n")
        head = gate.inputs._git(origin, "rev-parse", "HEAD").strip()

        def discover(root, *, platform):
            return {"core": {"programs": [(root / "a.xr").read_bytes(), platform]}}

        convert = dict(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="core.autocrlf", GIT_CONFIG_VALUE_0="true")
        with (patch.object(gate, "ROOT", origin), patch.object(gate.inputs, "discover", discover),
              patch.dict(os.environ, convert)):
            self.assertEqual(gate._snapshot(head, self.root / "copy"), [b"print(1)\n", "linux"])


if __name__ == "__main__":
    unittest.main()
