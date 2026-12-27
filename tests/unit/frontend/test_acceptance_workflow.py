"""Exercise the offline acceptance workflow without launching Docker or the product."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import yaml


ROOT = Path(__file__).resolve().parents[3]
WORKFLOW = yaml.load((ROOT / ".github/workflows/acceptance-corpus.yml").read_bytes(), Loader=yaml.BaseLoader)
JOBS = WORKFLOW["jobs"]
SCRIPT = (ROOT / "scripts/measure_acceptance.sh").read_text(encoding="utf-8")
BASH = Path(shutil.which("git")).parents[1] / "bin/bash.exe" if os.name == "nt" else "bash"
BASE, HEAD = "a" * 40, "b" * 40
REVIEWS = SimpleNamespace(load=dict)


def shell(body, *, check=True, cwd=ROOT, **env):
    result = subprocess.run([BASH, "--noprofile", "--norc", "-c", body], cwd=cwd,
                            capture_output=True, timeout=10, env=dict(os.environ, **env))
    # Decode here so a Windows pipe reader cannot lose the exception in a worker thread.
    text = subprocess.CompletedProcess(result.args, result.returncode,
                                       result.stdout.decode("utf-8"), result.stderr.decode("utf-8"))
    if check:
        text.check_returncode()
    return text


def snippets(script):
    return re.findall(r"<<'PY'\n(.*?)\nPY(?:\n|$)", script, re.DOTALL)


class AcceptanceWorkflow(unittest.TestCase):
    def test_shell_preserves_utf8_and_rejects_invalid_bytes(self):
        self.assertEqual(shell(r"printf '\303\251'").stdout, "\u00e9")
        for redirect in ("", " >&2"):
            with self.subTest(redirect=redirect), self.assertRaises(UnicodeDecodeError):
                shell(r"printf '\377'" + redirect)

    def test_push_scope_and_read_only_credentials(self):
        self.assertEqual(WORKFLOW["on"], {"push": {"branches": ["main"]}, "workflow_dispatch": ""})
        self.assertEqual(WORKFLOW["permissions"], {"contents": "read"})
        self.assertIn("github.event.deleted == false", JOBS["prepare"]["if"])
        for job in JOBS.values():
            self.assertNotIn("permissions", job)
            self.assertEqual(job["runs-on"], "ubuntu-24.04")
            for step in job["steps"]:
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"], "false")
                    self.assertIn("ref", step["with"])
                self.assertNotIn("continue-on-error", step)

    def test_comparison_starts_where_the_branch_left_main(self):
        steps = JOBS["prepare"]["steps"]
        self.assertEqual(steps[0]["with"]["fetch-depth"], "0")
        pair = next(s for s in steps if s.get("id") == "pair")
        self.assertEqual(pair["env"]["PREVIOUS"], "${{ github.event.before }}")
        with tempfile.TemporaryDirectory() as work:
            def git(*args):
                return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@localhost", *args], cwd=work,
                                      check=True, capture_output=True, timeout=10).stdout.decode("ascii").strip()

            def commit(message, *parents):
                return git("commit-tree", tree, "-m", message, *(arg for p in parents for arg in ("-p", p)))

            git("init", "-q")
            tree = git("write-tree")
            start = commit("start")
            newer = commit("newer main", start)
            branch = commit("branch", start)
            merged = commit("merge", newer, branch)
            unrelated = commit("unrelated")
            zero = "0" * 40
            main, candidate = "refs/heads/main", "refs/heads/candidate/full/branch"
            for name, ref, sha, tip, previous, expected in (
                    ("main", main, merged, merged, newer, newer),
                    ("branch from the newest main", candidate, branch, start, zero, start),
                    ("branch while main moved on", candidate, branch, newer, zero, start),
                    ("branch that became main", candidate, branch, branch, zero, None),
                    ("branch that was merged", candidate, branch, merged, zero, None),
                    ("main without a predecessor", main, start, start, zero, False),
                    ("main that was rewritten", main, newer, newer, branch, False),
                    ("branch without shared history", candidate, unrelated, newer, zero, False)):
                with self.subTest(name):
                    git("update-ref", "refs/remotes/origin/main", tip)
                    git("update-ref", "--no-deref", "HEAD", sha)
                    output = Path(work) / "pair.txt"
                    output.write_bytes(b"")
                    result = shell(pair["run"], check=False, cwd=work, GITHUB_SHA=sha, GITHUB_REF=ref,
                                   GITHUB_OUTPUT=output.as_posix(), PREVIOUS=previous)
                    self.assertEqual(result.returncode == 0, expected is not False, result.stderr)
                    self.assertEqual(output.read_text(encoding="utf-8").splitlines(),
                                     ["baseline=" + expected, "candidate=" + sha] if expected else [])

    def test_only_a_successful_preparation_can_leave_out_the_comparison(self):
        pinned = "steps.pair.outputs.baseline != ''"
        steps = JOBS["prepare"]["steps"]
        after = steps[next(i for i, s in enumerate(steps) if s.get("id") == "pair") + 1:]
        self.assertEqual([s.get("if") for s in after], [pinned] * len(after))
        self.assertEqual(JOBS["measure"]["if"], "needs.prepare.outputs.baseline != ''")
        self.assertEqual(JOBS["compare"]["if"],
                         "always() && github.event.deleted == false && "
                         "(needs.prepare.result != 'success' || needs.prepare.outputs.baseline != '')")
        require = JOBS["compare"]["steps"][0]
        self.assertEqual(require["if"], "always() && (needs.prepare.result != 'success' || "
                                        "needs.measure.result != 'success')")
        self.assertEqual(require["run"], "exit 1")

    def test_bash_and_embedded_python_parse(self):
        for body in [SCRIPT] + [s["run"] for job in JOBS.values() for s in job["steps"] if "run" in s]:
            subprocess.run([BASH, "--noprofile", "--norc", "-n"], check=True,
                           input=body.encode("utf-8"), timeout=10)
            for fragment in snippets(body):
                compile(fragment, "workflow", "exec")
        self.assertEqual(len(snippets(SCRIPT)), 2)

    def test_one_runner_checks_out_both_pinned_revisions(self):
        job = JOBS["measure"]
        self.assertEqual(job["needs"], "prepare")
        self.assertNotIn("strategy", job)
        self.assertNotIn("continue-on-error", job)
        self.assertEqual(job["env"], JOBS["compare"]["env"])
        self.assertEqual(job["env"], {
            "BASELINE": "${{ needs.prepare.outputs.baseline }}",
            "CANDIDATE": "${{ needs.prepare.outputs.candidate }}",
            "IMAGE": "${{ needs.prepare.outputs.image }}",
        })
        checkouts = [s["with"] for s in job["steps"] if s.get("uses", "").startswith("actions/checkout@")]
        self.assertCountEqual([(c["path"], c["ref"]) for c in checkouts],
                              [("baseline", "${{ env.BASELINE }}"), ("candidate", "${{ env.CANDIDATE }}")])

    def test_runner_cpu_log_is_filtered_and_required_before_measurement(self):
        steps = JOBS["measure"]["steps"]
        probe, = [s for s in steps if s.get("id") == "runner_cpu"]
        build, = [s for s in steps if "docker run" in s.get("run", "")]
        self.assertLess(steps.index(probe), steps.index(build))
        self.assertNotIn("if", probe)
        fake_tools = r'''
nproc() {
  [[ $LC_ALL == C ]] || return 1
  printf '%s\n' "$AVAILABLE"
  return "$NPROC_STATUS"
}
lscpu() {
  [[ $LC_ALL == C ]] || return 1
  printf '%s\n' "$DESCRIPTION"
  return "$LSCPU_STATUS"
}
'''
        description = "Architecture: x86_64\nCPU(s):  8\n  Model name:  Example CPU\nFlags: private"
        env = dict(AVAILABLE="4", DESCRIPTION=description, NPROC_STATUS="0", LSCPU_STATUS="0")
        result = shell(fake_tools + probe["run"], **env)
        self.assertEqual(result.stdout.splitlines(),
                         ["nproc: 4", "Architecture: x86_64", "CPU(s): 8", "Model name: Example CPU"])
        for invalid in (dict(NPROC_STATUS="1"), dict(LSCPU_STATUS="1"), dict(AVAILABLE="0"),
                        dict(AVAILABLE="4\nprivate"), dict(DESCRIPTION="CPU(s): 8"),
                        dict(DESCRIPTION=description.replace("CPU(s):  8", "CPU(s): unknown")),
                        dict(DESCRIPTION=description.replace("Example CPU", "")),
                        dict(DESCRIPTION=description + "\nCPU(s): 8")):
            with self.subTest(**invalid):
                result = shell(fake_tools + probe["run"], check=False, **(env | invalid))
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("private", result.stdout + result.stderr)

    def run_measurements(self, *, failed="", loaded="sha256:tools", baseline=BASE, candidate=HEAD):
        run, = [s["run"] for s in JOBS["measure"]["steps"] if "docker run" in s.get("run", "")]
        # Record argv separately from progress messages, including calls that return failure.
        fake_tools = r'''
RUNNER_TEMP="$PWD/build area"
mkdir "$RUNNER_TEMP"
printf '%s\0' "$PWD" > calls
git() {
  case "$*" in
    "-C baseline rev-parse HEAD") echo "$BASE_HEAD";;
    "-C candidate rev-parse HEAD") echo "$CANDIDATE_HEAD";;
    *) return 1;;
  esac
}
docker() {
  case "$1 $2" in
    "image load") [[ $3 == -i && $4 == "$RUNNER_TEMP/acceptance-image.tar.gz" ]] && loaded=yes;;
    "image inspect") [[ $loaded == yes && $5 == xray-acceptance ]] && echo "$LOADED";;
    "run "*)
      printf '%s\0' "$@" "" >> calls
      for arg in "$@"; do
        if [[ $arg == "$RUNNER_TEMP/product-$FAIL_MOUNT" ]]; then return 73; fi
      done;;
    *) return 1;;
  esac
}
'''
        with tempfile.TemporaryDirectory(prefix="paired measurement ") as work:
            result = shell(fake_tools + run, cwd=work, check=False, BASELINE=BASE, CANDIDATE=HEAD,
                           IMAGE="sha256:tools", LOADED=loaded, BASE_HEAD=baseline, CANDIDATE_HEAD=candidate,
                           FAIL_MOUNT=failed)
            root, calls = (Path(work) / "calls").read_bytes().decode("utf-8").split("\0", 1)
        commands = calls.split("\0\0")
        self.assertEqual(commands.pop(), "")
        return result, root, [command.split("\0") for command in commands]

    def test_measurement_mounts_and_pinned_image(self):
        result, root, commands = self.run_measurements()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(commands), 4)
        limits = []
        for argv in commands:
            self.assertIn("--read-only", argv)
            self.assertIn("--init", argv)
            for flag, value in (("--network", "none"), ("--cap-drop", "ALL"),
                                ("--security-opt", "no-new-privileges"), ("--pids-limit", "256"),
                                ("--memory", "8g"), ("--memory-swap", "8g"), ("--cpus", "4")):
                self.assertEqual(argv.count(flag), 1)
                self.assertEqual(argv[argv.index(flag) + 1], value)
            self.assertIn("--user", argv)
            start = argv.index("sha256:tools") + 1
            self.assertEqual(argv[start:start + 3], ["timeout", "-k", "30s"])
            limits.append(argv[start + 3])
        self.assertEqual(limits, ["30m", "135m"] * 2)
        # Leave room for checkout, loading the image, timeout grace periods and both uploads.
        budget = int(JOBS["measure"]["timeout-minutes"])
        self.assertEqual(budget - sum(int(limit[:-1]) for limit in limits), 30)
        for index, (side, revision) in enumerate((("baseline", BASE), ("candidate", HEAD))):
            build, measure = commands[2 * index:2 * index + 2]
            product = f"{root}/build area/product-{side}"
            self.assertEqual([build[i + 1] for i, arg in enumerate(build) if arg == "-v"],
                             [f"{root}/{side}:/input:ro", f"{product}:/xray"])
            self.assertEqual([measure[i + 1] for i, arg in enumerate(measure) if arg == "-v"],
                             [f"{product}:/xray:ro", f"{root}/candidate:/tools:ro",
                              f"{root}/evidence/{side}:/results"])
            self.assertEqual(measure[-3:], ["/tools/scripts/measure_acceptance.sh", revision, HEAD])

    def test_wrong_image_or_checkout_prevents_both_builds(self):
        for wrong in (dict(loaded="sha256:other"), dict(baseline=HEAD), dict(candidate=BASE)):
            with self.subTest(**wrong):
                result, _, commands = self.run_measurements(**wrong)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(commands, [])

    def test_failure_survives_the_other_revision_and_skips_only_an_unbuilt_product(self):
        stages = ["baseline:/xray", "baseline:/xray:ro", "candidate:/xray", "candidate:/xray:ro"]
        for failed in stages:
            with self.subTest(failed=failed):
                result, root, commands = self.run_measurements(failed=failed)
                self.assertNotEqual(result.returncode, 0)
                prefix = f"{root}/build area/product-"
                actual = [arg[len(prefix):] for argv in commands for arg in argv if arg.startswith(prefix)]
                self.assertEqual(actual, [stage for stage in stages if stage != failed + ":ro"])

    def test_each_artifact_requires_its_own_safe_output_even_after_failure(self):
        steps = JOBS["measure"]["steps"]
        uploads = [s for s in steps if s.get("uses", "").startswith("actions/upload-artifact@")]
        self.assertEqual(len(uploads), 2)
        fake_find = r'''
find() {
  [[ $* == "$DIRECTORY ! -type f ! -type d -print -quit" ]] || return 2
  case "$PROBE" in
    special) echo "$1/nested/special";;
    unreadable) return 1;;
  esac
}
'''
        for side in ("baseline", "candidate"):
            directory = f"evidence/{side}"
            inspect = next(s for s in steps if s.get("id") == f"inspect_{side}")
            upload = next(s for s in uploads if s["with"]["name"] == f"acceptance-{side}")
            self.assertLess(steps.index(inspect), steps.index(upload))
            self.assertEqual(inspect["if"], "always()")
            self.assertEqual(upload["name"], f"Upload {side} evidence")
            self.assertEqual(upload["if"], f"always() && steps.inspect_{side}.outputs.safe == 'true'")
            self.assertEqual(upload["with"]["path"], directory + "/")
            self.assertEqual(upload["with"]["if-no-files-found"], "error")
            self.assertEqual(upload["with"]["overwrite"], "true")
            for probe in ("regular", "special", "unreadable"):
                with self.subTest(side=side, probe=probe), tempfile.TemporaryDirectory() as work:
                    output = Path(work) / "inspection"
                    output.touch()
                    result = shell(fake_find + inspect["run"], cwd=work, check=False, DIRECTORY=directory,
                                   PROBE=probe, GITHUB_OUTPUT=output.as_posix())
                    self.assertEqual(result.returncode == 0, probe == "regular", result.stderr)
                    self.assertEqual(output.read_bytes(), b"safe=true\n" if probe == "regular" else b"")

    def test_complete_smoke_then_bounded_corpus(self):
        commands = SCRIPT.replace("\\\n", " ").splitlines()
        smoke, corpus, emitted = [shlex.split(s) for s in commands if s.startswith("python3 -B /tools/")]
        self.assertEqual(emitted[2:4], ["/tools/scripts/check_generated_c_size.py", "measure"])
        self.assertEqual(emitted[emitted.index("--xray") + 1], "/xray/build/xray")
        self.assertEqual(emitted[emitted.index("--output") + 1], "/results/generated-c")
        self.assertEqual(smoke[2], "/tools/tests/smoke/run_smoke.py")
        self.assertEqual(corpus[2:4], ["/tools/scripts/acceptance_corpus.py", "measure"])
        for cmd, flag in ((smoke, "--binary"), (corpus, "--xray")):
            self.assertEqual(cmd[cmd.index(flag) + 1], "/xray/build/xray")
            self.assertEqual(cmd[cmd.index("--root") + 1], "/xray")
        self.assertEqual(smoke[smoke.index("--suite-vm") + 1], "/xray/build/tests/lir/lir_test_suite_vm")
        self.assertEqual(smoke[smoke.index("--library") + 1], "/xray/build/src/runtime/native/libxray_native_runtime.a")
        self.assertEqual(smoke[smoke.index("--timeout") + 1], "30")
        self.assertEqual(corpus[corpus.index("--smoke-report") + 1], smoke[smoke.index("--output") + 1] + "/results.json")
        for measurement in (corpus, emitted):
            self.assertEqual(measurement[measurement.index("--jobs") + 1], "1")
        self.assertIn("if (( status > 1 )); then", SCRIPT)

    def test_regression_exit_must_match_a_complete_report(self):
        _, post = snippets(SCRIPT)
        for gate in (0, 1):
            report = dict(compiler={"sha256": "binary"}, regression={"gate": gate})
            with patch.object(Path, "read_bytes", side_effect=[json.dumps(report).encode(), b'{"sha256":"binary"}']), \
                    patch.object(sys, "argv", ["-", str(gate)]):
                exec(post, {})
            with patch.object(Path, "read_bytes", side_effect=[json.dumps(report).encode(), b'{"sha256":"binary"}']), \
                    patch.object(sys, "argv", ["-", str(1-gate)]), self.assertRaises(SystemExit):
                exec(post, {})
        with patch.object(Path, "read_bytes", side_effect=FileNotFoundError), self.assertRaises(FileNotFoundError):
            exec(post, {})

    def test_compare_rejects_swapped_revisions_and_propagates_the_gate(self):
        job = JOBS["compare"]
        self.assertEqual(job["needs"], ["prepare", "measure"])
        clone, = [step for step in job["steps"] if step.get("uses") == "actions/checkout@v4"]
        self.assertEqual(clone["with"]["fetch-depth"], "0")
        body, = snippets(job["steps"][-1]["run"])
        observed = []
        fake = SimpleNamespace(main=lambda args: observed.append(args) or 1)
        def report(commit):
            return json.dumps(dict(compiler=dict(identity=dict(commit=commit)))).encode()
        loaded = []
        size = SimpleNamespace(load=lambda folder, earlier=False: loaded.append((folder.parent.name, earlier)),
                               compare=lambda a, b, records: ({}, []))
        for pair in ((HEAD, BASE), (BASE, HEAD)):
            receipts = [report(commit) for commit in pair for _ in range(2)]
            with patch.dict(sys.modules, acceptance_corpus=fake, acceptance_reviews=REVIEWS,
                               check_generated_c_size=size), \
                    patch.object(sys, "path", sys.path.copy()), patch.object(sys, "argv", ["-", BASE, HEAD]), \
                    patch.object(Path, "read_bytes", side_effect=receipts), self.assertRaises(SystemExit) as error:
                exec(body, {})
            if pair[0] == HEAD:
                self.assertFalse(observed)
                self.assertIn("unexpected compiler", str(error.exception))
            else:
                self.assertEqual(error.exception.code, 1)
                self.assertEqual(observed, [["check", "--baseline", str(Path("/evidence/baseline/report")),
                                             "--candidate", str(Path("/evidence/candidate/report"))]])
                self.assertEqual(loaded, [("baseline", True), ("candidate", False)])


    def test_generated_c_must_use_the_same_binary_and_pass_its_own_gate(self):
        body, = snippets(JOBS["compare"]["steps"][-1]["run"])
        fake = SimpleNamespace(main=lambda args: 0)
        size = SimpleNamespace(load=lambda folder, earlier=False: folder,
                               compare=lambda a, b, records: ({}, ["function doubled"]))
        for swapped in (True, False):
            receipts = [json.dumps(dict(compiler=dict(identity=dict(commit=commit), sha256=digest))).encode()
                        for commit in (BASE, HEAD) for digest in ("one", "two" if swapped else "one")]
            with patch.dict(sys.modules, acceptance_corpus=fake, acceptance_reviews=REVIEWS,
                               check_generated_c_size=size), \
                    patch.object(sys, "path", sys.path.copy()), patch.object(sys, "argv", ["-", BASE, HEAD]), \
                    patch.object(Path, "read_bytes", side_effect=receipts), self.assertRaises(SystemExit) as error:
                exec(body, {})
            if swapped:
                self.assertIn("different compiler", str(error.exception))
            else:
                self.assertEqual(error.exception.code, 1)


if __name__ == "__main__":
    unittest.main()
