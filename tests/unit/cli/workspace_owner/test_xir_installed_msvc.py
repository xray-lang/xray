import os
import pathlib
import subprocess
import sys
import tempfile


def run(fixture, action, environment, *args):
    result = subprocess.run([fixture, action, *args], env=environment, timeout=25)
    if result.returncode:
        raise SystemExit(result.returncode)


def main():
    fixture = str(pathlib.Path(sys.argv[1]).resolve(strict=True))
    environment = os.environ.copy()
    with tempfile.TemporaryDirectory(prefix="xray-installed-msvc-") as alternate:
        # This directory is legitimate temporary storage and cannot select tools.
        changed = dict(environment, TEMP=alternate, TMP=alternate)
        changed.update({"PROGRAMFILES": alternate, "PROGRAMFILES(X86)": alternate,
                        "SYSTEMROOT": alternate, "CL": "/invalid-xray-option",
                        "_CL_": "/invalid-xray-option", "LINK": "/invalid-xray-option",
                        "INCLUDE": alternate, "LIB": alternate, "LIBPATH": alternate})
        run(fixture, "accept", changed)
        for key in ("VSINSTALLDIR", "VCTOOLSINSTALLDIR", "WINDOWSSDKDIR", "VCTOOLSVERSION",
                    "WINDOWSSDKVERSION", "VSCMD_ARG_TGT_ARCH"):
            run(fixture, "refuse", dict(changed, **{key: alternate}))
        run(fixture, "refuse", changed, fixture)
        if list(pathlib.Path(alternate).iterdir()):
            raise SystemExit("installed MSVC fixture left its private workspace behind")


if __name__ == "__main__":
    main()
