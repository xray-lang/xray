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


def shell(body, *, check=True, **env):
    result = subprocess.run([BASH, "--noprofile", "--norc", "-c", body], cwd=ROOT,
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
        self.assertEqual(WORKFLOW["on"], {"push": {"branches": ["main", "candidate/**"]}})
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

    def test_candidate_uses_main_and_main_uses_the_push_predecessor(self):
        steps = JOBS["prepare"]["steps"]
        self.assertEqual(steps[0]["with"]["fetch-depth"], "0")
        pair = next(s for s in steps if s.get("id") == "pair")
        self.assertEqual(pair["env"]["PREVIOUS"], "${{ github.event.before }}")
        fake_git = r'''
git() {
  case "$*" in
    "rev-parse HEAD") echo "$GITHUB_SHA";;
    "rev-parse --verify refs/remotes/origin/main") echo "$MAIN";;
    "merge-base --is-ancestor $PARENT $GITHUB_SHA") return 0;;
    *) return 1;;
  esac
}
'''
        for ref in ("refs/heads/main", "refs/heads/candidate/full/branch"):
            main = ref == "refs/heads/main"
            with tempfile.TemporaryDirectory() as work:
                output = Path(work) / "pair.txt"
                env = dict(GITHUB_SHA=HEAD, GITHUB_REF=ref, GITHUB_OUTPUT=output.as_posix(), PARENT=BASE,
                           MAIN=HEAD if main else BASE, PREVIOUS=BASE if main else "0" * 40)
                shell(fake_git + pair["run"], **env)
                self.assertEqual(output.read_text(encoding="utf-8").splitlines(),
                                 ["baseline=" + BASE, "candidate=" + HEAD])
                env["PARENT"] = "c" * 40
                self.assertNotEqual(shell(fake_git + pair["run"], check=False, **env).returncode, 0)

    def test_bash_and_embedded_python_parse(self):
        for body in [SCRIPT] + [s["run"] for job in JOBS.values() for s in job["steps"] if "run" in s]:
            subprocess.run([BASH, "--noprofile", "--norc", "-n"], check=True,
                           input=body.encode("utf-8"), timeout=10)
            for fragment in snippets(body):
                compile(fragment, "workflow", "exec")
        self.assertEqual(len(snippets(SCRIPT)), 2)

    def test_measurement_mounts_and_pinned_image(self):
        job = JOBS["measure"]
        self.assertEqual(job["strategy"]["matrix"]["revision"], ["baseline", "candidate"])
        self.assertEqual(job["strategy"]["fail-fast"], "false")
        self.assertEqual(job["env"]["REVISION"], "${{ needs.prepare.outputs[matrix.revision] }}")
        self.assertEqual(job["env"]["TOOLS_REVISION"], "${{ needs.prepare.outputs.candidate }}")
        self.assertEqual(job["env"]["IMAGE"], JOBS["compare"]["env"]["IMAGE"])
        run = next(s["run"] for s in job["steps"] if "docker run" in s.get("run", ""))
        fake_tools = r'''
git() { if [[ $2 == source ]]; then echo "$REVISION"; else echo "$TOOLS_REVISION"; fi; }
mkdir() { :; }
docker() {
  case "$1 $2" in
    "image load") return 0;;
    "image inspect") echo "$LOADED";;
    "run "*) printf '%s\0' "$@" "END";;
    *) return 1;;
  esac
}
'''
        env = dict(IMAGE="sha256:tools", LOADED="sha256:tools", REVISION=BASE,
                   TOOLS_REVISION=HEAD, RUNNER_TEMP="/build area")
        result = shell(fake_tools + run, **env)
        build, measure, empty = result.stdout.split("END\0")
        self.assertFalse(empty)
        for call in (build, measure):
            argv = call.split("\0")
            self.assertIn("--read-only", argv)
            self.assertIn("--init", argv)
            for flag, value in (("--network", "none"), ("--cap-drop", "ALL"),
                                ("--security-opt", "no-new-privileges"), ("--pids-limit", "256")):
                self.assertEqual(argv[argv.index(flag) + 1], value)
            self.assertIn("--user", argv)
            self.assertIn("--memory", argv)
            self.assertIn("--cpus", argv)
            self.assertIn("sha256:tools", argv)
            self.assertIn("timeout", argv)
        self.assertIn("/source:/input:ro\0", build)
        self.assertIn("/build area/product:/xray\0", build)
        self.assertIn("/build area/product:/xray:ro\0", measure)
        self.assertIn("/tools:/tools:ro\0", measure)
        self.assertIn("/evidence:/results\0", measure)
        self.assertEqual(measure.split("\0")[-4:-1], ["/tools/scripts/measure_acceptance.sh", BASE, HEAD])
        env["LOADED"] = "sha256:other"
        self.assertNotEqual(shell(fake_tools + run, check=False, **env).returncode, 0)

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
        size = SimpleNamespace(load=lambda folder: folder, compare=lambda a, b: ({}, []))
        for pair in ((HEAD, BASE), (BASE, HEAD)):
            receipts = [report(commit) for commit in pair for _ in range(2)]
            with patch.dict(sys.modules, acceptance_corpus=fake, check_generated_c_size=size), \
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


    def test_generated_c_must_use_the_same_binary_and_pass_its_own_gate(self):
        body, = snippets(JOBS["compare"]["steps"][-1]["run"])
        fake = SimpleNamespace(main=lambda args: 0)
        size = SimpleNamespace(load=lambda folder: folder, compare=lambda a, b: ({}, ["function doubled"]))
        for swapped in (True, False):
            receipts = [json.dumps(dict(compiler=dict(identity=dict(commit=commit), sha256=digest))).encode()
                        for commit in (BASE, HEAD) for digest in ("one", "two" if swapped else "one")]
            with patch.dict(sys.modules, acceptance_corpus=fake, check_generated_c_size=size), \
                    patch.object(sys, "path", sys.path.copy()), patch.object(sys, "argv", ["-", BASE, HEAD]), \
                    patch.object(Path, "read_bytes", side_effect=receipts), self.assertRaises(SystemExit) as error:
                exec(body, {})
            if swapped:
                self.assertIn("different compiler", str(error.exception))
            else:
                self.assertEqual(error.exception.code, 1)


if __name__ == "__main__":
    unittest.main()
