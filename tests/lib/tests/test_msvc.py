"""The compiler environment of a Windows run that starts in an ordinary terminal."""

import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from _support import bootstrap_xraytest

bootstrap_xraytest()

from xraytest import msvc  # noqa: E402


def result(stdout, code=0):
    return msvc.proc.ProcResult(argv=(), returncode=code, stdout=stdout, stderr=b"", timed_out=False)


class ActivateTest(unittest.TestCase):
    def activate(self, *results, **environment):
        with mock.patch.object(msvc.platform, "IS_WINDOWS", True), \
                mock.patch.object(msvc.shutil, "which", return_value=None), \
                mock.patch.object(msvc.proc, "run", side_effect=results) as run, \
                mock.patch.dict(os.environ, environment, clear=True):
            msvc.activate()
            return dict(os.environ), run.call_count

    def test_the_variables_come_from_the_newest_installation(self):
        with tempfile.TemporaryDirectory() as folder:
            tools = Path(folder, "Microsoft Visual Studio", "Installer", "vswhere.exe")
            script = Path(folder, "Build Tools", "Common7", "Tools", "VsDevCmd.bat")
            for path in (tools, script):
                path.parent.mkdir(parents=True)
                path.write_bytes(b"")
            found = result(f"{Path(folder, 'Build Tools')}\r\n".encode())
            text = "\ufeffPath=C:\\tools\r\nINCLUDE=C:\\include\r\nLIB=C:\\lib\r\nOTHER=x\r\n"
            environment, _ = self.activate(found, result(text.encode("utf-16-le")), **{"ProgramFiles(x86)": folder})
            self.assertEqual([environment.get(name) for name in ("PATH", "INCLUDE", "LIB", "LIBPATH", "OTHER")],
                             ["C:\\tools", "C:\\include", "C:\\lib", None, None])
            with self.assertRaisesRegex(msvc.MsvcError, "did not set"):
                self.activate(found, result(b""), **{"ProgramFiles(x86)": folder})

    def test_an_active_terminal_keeps_its_own(self):
        self.assertEqual(self.activate(VSCMD_ARG_TGT_ARCH="x64")[1], 0)

    def test_a_host_without_visual_studio_is_an_error(self):
        with self.assertRaisesRegex(msvc.MsvcError, "vswhere.exe was not found"):
            self.activate()


if __name__ == "__main__":
    unittest.main()
