"""Run the actual std.mem allocation and length leaves in both products."""
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    cli, repo = (Path(arg).resolve() for arg in sys.argv[1:])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(repo / "stdlib"), NO_COLOR="1")

    def checked(command, cwd):
        result = proc.run(command, cwd=cwd, env=env, timeout=30)
        assert result.ok, (result.argv, result.returncode, result.stdout, result.stderr)
        return result

    with TemporaryDirectory(prefix="xray-buffer-storage-") as temp:
        work = Path(temp)
        source = work / "buffer.xr"
        source.write_text(
            "import mem\n"
            "fn sizeOfZeroed(size: i64) -> i64 {\n"
            "    const buffer = mem.allocZeroed(size)\n"
            "    return len(buffer)\n"
            "}\n"
            "print(sizeOfZeroed(0))\n"
            "print(sizeOfZeroed(-1))\n"
            "print(sizeOfZeroed(4096))\n"
            "print(len(mem.alloc(17)))\n"
            "const aligned = mem.allocAligned(33, 4096)\n"
            "const alias = aligned\n"
            "print(len(alias))\n"
            "fn borrowBytes() {\n"
            "    var buffer = mem.allocZeroed(33)\n"
            "    unsafe {\n"
            "        const pointer = buffer.borrowPtr()\n"
            "        print(len(buffer))\n"
            "    }\n"
            "}\n"
            "borrowBytes()\n",
            encoding="utf-8",
            newline="\n",
        )
        checked([cli, "check", source], work)
        register = checked([cli, "run", source], work)
        executable = work / ("buffer.exe" if os.name == "nt" else "buffer")
        checked([cli, "build", source, "-o", executable], work)
        with executable.open("rb") as stream:
            magic = stream.read(4)
        if os.name == "nt":
            assert magic.startswith(b"MZ"), magic
        elif sys.platform == "darwin":
            assert magic == b"\xcf\xfa\xed\xfe", magic
        else:
            assert magic == b"\x7fELF", magic
        native = checked([executable], work)
        assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
        assert register.stdout == native.stdout == b"0\n0\n4096\n17\n33\n33\n", (register.stdout, native.stdout)


if __name__ == "__main__":
    main()
