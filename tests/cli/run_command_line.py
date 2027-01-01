"""Check what the command line itself promises.

What a program prints is the business of tests/programs. Here are the commands and
their options, what `run` accepts as a program, the files that `build` and `deps`
leave behind, and output that has to arrive while the program still runs.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ARITH = ROOT / "tests/diff/cases/basic/arith.xr"
REPORT = ROOT / "tests/fixtures/lir_cli/module_report"
XRAY = Path()
COMMANDS = ("run", "test", "check", "fmt", "build", "lsp", "mcp-server", "deps", "toolchain", "info",
            "doctor", "self", "help")


class CommandLine(unittest.TestCase):
    def setUp(self) -> None:
        # Windows may keep a program open for a moment after it ended, and the
        # programs in this folder have just run.
        folder = tempfile.TemporaryDirectory(prefix="xray-command-line-", ignore_cleanup_errors=True)
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name).resolve()
        self.scratch = self.work / "scratch"
        self.scratch.mkdir()
        scratch = str(self.scratch)
        self.environment = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(ROOT / "stdlib"),
                                TMPDIR=scratch, TEMP=scratch, TMP=scratch)

    def xray(self, *arguments, code: int = 0, error: str = "") -> subprocess.CompletedProcess[bytes]:
        result = subprocess.run([str(XRAY), *map(str, arguments)], cwd=self.work, env=self.environment,
                                capture_output=True, timeout=300)
        self.assertEqual(result.returncode, code, (arguments, result))
        self.assertIn(error, result.stderr.decode("utf-8"), arguments)
        if code:
            self.assertEqual(result.stdout, b"", arguments)
        return result

    def test_commands(self) -> None:
        usage = self.xray("--help").stdout.decode("utf-8").replace("\r\n", "\n")
        listed = usage.split("Commands:\n", 1)[1].split("Global Options:", 1)[0]
        self.assertEqual(tuple(re.findall(r"^  ([a-z][a-z-]*)\s", listed, re.MULTILINE)), COMMANDS)
        for command in COMMANDS:
            self.xray("help", command)
        for command in ("eval", "compile", "verify", "repl", "dap"):
            self.xray(command, code=2, error=f"unknown command '{command}'")
        self.xray("-e", "print(1)", code=2, error="unknown")
        for command in ("run", "test"):
            self.xray(command, "--sandbox", ARITH, code=2, error="unknown option '--sandbox'")

    def test_readme(self) -> None:
        """The README names real commands, options and files."""
        option = re.compile(r"(?<![\w-])--?[A-Za-z][\w-]*")
        for name in ("README.md", "README_CN.md"):
            text = (ROOT / name).read_text(encoding="utf-8")
            for link in re.findall(r"\]\(([^)#\s]+)", text):
                if not re.match(r"https?://|mailto:", link):
                    self.assertTrue((ROOT / link).exists(), (name, link))
            blocks = re.findall(r"^```(?:bash|sh)\n(.*?)^```", text, re.MULTILINE | re.DOTALL)
            lines = [shlex.split(line, comments=True) for block in blocks for line in block.splitlines()]
            commands = [line[1:] for line in lines if line and Path(line[0]).name == "xray"]
            self.assertTrue(commands, name)
            for words in commands:
                if words[0].endswith(".xr"):
                    continue
                command = [] if words[0].startswith("-") else words[:1]
                usage = self.xray(*command, "--help").stdout.decode("utf-8").partition("Options:")[2]
                listed = {word for line in usage.splitlines() for word in option.findall(line.strip().partition("  ")[0])}
                given = {word.partition("=")[0] for word in words[len(command):] if word.startswith("-")}
                self.assertLessEqual(given, listed, (name, words))

    def test_run_takes_one_source_file(self) -> None:
        source = self.work / "main.xr"
        source.write_bytes(b'fn answer() -> i64 {\r\n    return 42\r\n}\r\nprint(answer())\r\n')
        for arguments in (["run", source], [source]):
            self.assertEqual(self.xray(*arguments).stdout, b"42\n")
        self.xray("run", "--semantic-plan", "plan", source, code=2, error="unknown option '--semantic-plan'")
        for name in ("artifact.xrc", "artifact"):
            (self.work / name).write_bytes(source.read_bytes())
            self.xray("run", name, code=1, error="xray run: an exact .xr source path is required")
        self.xray("run", "-", code=1, error="xray run: an exact .xr source path is required")
        source.write_bytes(b"XRAYXTP\0")
        self.xray("run", source, code=1, error="main.xr:1:8: error: source text contains an embedded NUL\n")

    def test_generated_c_is_the_same_each_time(self) -> None:
        for name in ("main", "extended"):
            texts = []
            for output in (self.work / "first.c", self.work / "second.c"):
                self.xray("build", "--c-only", REPORT / f"{name}.xr", "-o", output)
                texts.append(output.read_bytes())
            self.assertEqual(texts[0], texts[1], name)

    def files(self) -> set[str]:
        return {path.relative_to(self.work).as_posix() for path in self.work.rglob("*") if path.is_file()}

    def test_a_build_writes_one_file(self) -> None:
        expected = set()
        # The path is taken as it is, so no host adds an extension to it.
        for name in ("arith.exe", "without-extension"):
            self.xray("build", ARITH, "-o", self.work / name)
            expected.add(name)
            self.assertEqual(self.files(), expected)
            ran = subprocess.run([str(self.work / name)], executable=str(self.work / name), capture_output=True,
                                 timeout=60)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, b"5\n42\n17\n", b""))
        # Any program that is not a C compiler fails this build.
        output = self.work / "arith.exe"
        before = output.read_bytes()
        failed = subprocess.run([str(XRAY), "build", str(ARITH), "-o", str(output), "--cc", sys.executable],
                                env=self.environment, capture_output=True, timeout=300)
        self.assertTrue(failed.returncode and failed.stderr, failed)
        self.assertEqual((output.read_bytes(), self.files()), (before, expected))

    def test_deps_options(self) -> None:
        help_text = self.xray("deps", "--help").stdout.decode("utf-8")
        for short, long in (("o", "output"), ("j", "json"), ("l", "list")):
            self.assertRegex(help_text, rf"-{short}, --{long}\b")
        self.xray("deps", code=2, error="missing required argument")
        self.xray("deps", "one.xr", "two.xr", code=2, error="too many arguments")
        self.xray("deps", "--output", code=2, error="requires an argument")
        self.xray("deps", "absent.xr", "-Z", code=2, error="unknown option")
        report = self.work / "report"
        report.write_bytes(b"an earlier report")
        for option in ("--json", "-j", "--list", "-l"):
            self.xray("deps", "absent.xr", option, "-o", report, code=1, error="dependency analysis failed")
            self.assertEqual(report.read_bytes(), b"an earlier report")

    def installed(self, folder: str) -> Path:
        """A copy of the compiler in the place that it has below an installation."""
        bin_folder = self.work / folder / "bin"
        bin_folder.mkdir(parents=True)
        for library in XRAY.parent.glob("clang_rt.*.dll"):
            shutil.copy2(library, bin_folder)
        return Path(shutil.copy2(XRAY, bin_folder)).resolve()

    def self_report(self, binary: Path, action: str) -> dict:
        """What `self` says as JSON. The text for people says the same."""
        outputs = []
        for option in ("--json", None):
            result = subprocess.run([str(binary), "self", action, *filter(None, [option])], cwd=self.work,
                                    env=self.environment, capture_output=True, timeout=300)
            self.assertEqual((result.returncode, result.stderr), (13, b""), result)
            outputs.append(result.stdout.decode("utf-8").replace("\r\n", "\n"))
        report, lines = json.loads(outputs[0]), outputs[1].splitlines()
        self.assertEqual((report["action"], Path(report["executable"])), (action, binary))
        self.assertEqual(lines[1], f"Executable: {report['executable']}")
        self.assertEqual(lines[2:-1], [f"Folder: {report['root']}"] if report["root"] else [])
        self.assertEqual(lines[-1], f"To {action} it, {report['advice']}")
        return report

    def test_self_names_the_installation(self) -> None:
        installed = self.installed("release")
        marker = installed.parents[1] / "share/xray/install/install-marker.json"
        marker.parent.mkdir(parents=True)
        marker.write_text("{}\n", encoding="utf-8")
        for action, source, release in (
                ("update", "update the source and build it again", "unpack a newer release"),
                ("uninstall", "delete the build folder", "delete its folder")):
            report = self.self_report(XRAY.resolve(), action)
            self.assertEqual((report["installation"], report["root"]), ("source-or-standalone", None))
            self.assertIn(source, report["advice"])
            report = self.self_report(installed, action)
            self.assertEqual((report["installation"], Path(report["root"])), ("portable", installed.parents[1]))
            self.assertIn(release, report["advice"])

    def test_output_arrives_before_the_program_ends(self) -> None:
        source = self.work / "ready.xr"
        source.write_text('import io\nprint("ready")\nconst rest = try! io.readStdinBytes()\nprint(len(rest))\n',
                          encoding="utf-8")
        product = self.work / "ready.exe"
        self.xray("build", source, "-o", product)
        for command in ([str(XRAY), "run", str(source)], [str(product)]):
            with subprocess.Popen(command, env=self.environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) as program:
                try:
                    self.assertEqual(program.stdout.readline(), b"ready\n", command)
                    self.assertEqual(program.communicate(b"", timeout=60), (b"0\n", b""))
                finally:
                    program.kill()
            self.assertEqual(program.returncode, 0, command)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    arguments, rest = parser.parse_known_args()
    XRAY = arguments.xray.resolve(strict=True)
    unittest.main(argv=[sys.argv[0], *rest])
