"""The compiler environment that Windows builds expect from their terminal."""

from __future__ import annotations

import os
import shutil
import tempfile
from pathlib import Path

from . import platform, proc

VARIABLES = ("PATH", "INCLUDE", "LIB", "LIBPATH")


class MsvcError(RuntimeError):
    """This host has no usable MSVC x64 toolset."""


def installation() -> Path:
    vswhere = shutil.which("vswhere") or Path(
        os.environ.get("ProgramFiles(x86)", ""), "Microsoft Visual Studio/Installer/vswhere.exe")
    if not Path(vswhere).is_file():
        raise MsvcError("vswhere.exe was not found; cannot activate the MSVC environment")
    found = proc.run([vswhere, "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                      "-property", "installationPath", "-format", "value", "-latest"], timeout=30)
    lines = found.stdout.decode("utf-8", "replace").split("\n")
    path = next((line.strip() for line in lines if line.strip()), "")
    if not found.ok or not path:
        raise MsvcError("vswhere.exe found no MSVC x64 toolset")
    return Path(path)


def activate() -> None:
    """Load what VsDevCmd.bat sets, unless this terminal has it already.

    CMake leaves the paths of the SDK in INCLUDE and LIB instead of writing them into the
    commands, so an incremental build in an ordinary terminal would find other headers or none.
    """
    if not platform.IS_WINDOWS or os.environ.get("VSCMD_ARG_TGT_ARCH", "").lower() == "x64":
        return
    script = installation() / "Common7/Tools/VsDevCmd.bat"
    if not script.is_file():
        raise MsvcError(f"{script} is missing")
    # A command file avoids the special quoting of `cmd /c`; /u prints UTF-16 whatever the code page is.
    with tempfile.TemporaryDirectory(prefix="xray-vsdevcmd-") as folder:
        command = Path(folder, "environment.cmd")
        command.write_text(f'@echo off\ncall "{script}" -no_logo -arch=x64 -host_arch=x64 >nul\n'
                           "if errorlevel 1 exit /b 1\nset\n", encoding="utf-8")
        result = proc.run([os.environ.get("COMSPEC") or "cmd.exe", "/d", "/u", "/c", command], timeout=60)
    pairs = (line.partition("=") for line in result.stdout.decode("utf-16-le", "replace").splitlines())
    values = {name.lstrip("\ufeff").upper(): value for name, _, value in pairs}
    if not result.ok or not all(values.get(name) for name in VARIABLES[:3]):
        raise MsvcError(f"{script} did not set PATH, INCLUDE and LIB")
    os.environ.update({name: values[name] for name in VARIABLES if name in values})
