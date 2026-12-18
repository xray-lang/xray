"""Run actual std.mem Buffer ownership and byte views in both products."""
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import require_refusal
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
        scopes = repo / "tests/fixtures/lir_cli/buffer_scoped"
        demo = repo / "demos/07-advanced/borrow_span_examples.xr"
        frozen = (repo / "tests/smoke/expected/borrow_span_examples.txt").read_bytes()

        def pair(source_path, name, stdout, panic=None, workers=None):
            checked([cli, "check", source_path], work)
            execution_env = dict(env, XRAY_WORKERS=str(workers)) if workers else env
            register = proc.run([cli, "run", source_path], cwd=work, env=execution_env, timeout=30)
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            checked([cli, "build", source_path, "-o", executable], work)
            with executable.open("rb") as stream:
                magic = stream.read(4)
            if os.name == "nt":
                assert magic.startswith(b"MZ"), magic
            elif sys.platform == "darwin":
                assert magic == b"\xcf\xfa\xed\xfe", magic
            else:
                assert magic == b"\x7fELF", magic
            native = proc.run([executable], cwd=work, env=execution_env, timeout=30)
            assert not register.timed_out and not native.timed_out
            assert register.stdout == native.stdout == stdout, (name, register.stdout, native.stdout)
            if panic is None:
                assert register.ok and native.ok, (name, register.stderr, native.stderr)
                assert register.stderr == native.stderr == b""
            else:
                assert not register.ok and not native.ok, name
                assert register.stderr == native.stderr and panic in native.stderr, (register.stderr, native.stderr)

        pair(source, "allocate", b"0\n0\n4096\n17\n33\n33\n")
        pair(demo, "original", frozen)
        pair(scopes / "readback.xr", "readback", b"after scope: 7, 9, 0, 0, 4\n")
        pair(scopes / "readonly-resize.xr", "readonly-resize",
             b"4\n42\n18\n0\ntrue\n12\n42\n18\n0\ntrue\n4\n42\n18\n0\ntrue\n4\n42\n18\n0\ntrue\n0\n")
        pair(scopes / "pointer-operations.xr", "pointer-operations",
             b"42\n78\n89\n17\n78\ntrue\n42\n78\n17\n99\n89\n90\n18\n28\n", workers=2)
        pair(scopes / "copy-move.xr", "copy-move", b"17\n1,1,2,3,4\n1,2,3,4,4\n", workers=2)
        pair(repo / "tests/diff/cases/semantics/stdlib/mem_fence_shared_core.xr",
             "mem-fence", b"7\n42\n41\nfenced\n")
        pair(scopes.parent / "mem_fence_orders.xr", "fence-orders", b"349\ntrue\n", workers=2)
        pair(scopes / "business-error.xr", "business-error", b"caught\nafter error: 7\n")
        pair(scopes / "panic-uncaught.xr", "panic", b"", b"callback panic")
        pair(scopes / "cancel.xr", "cancel", b"3\ntrue\nroot\n", workers=2)

        for name, reason in (("wrong-owner", b"view lifetime normalization"),
                             ("suspension", b"Buffer callback may suspend"),
                             ("live-resize", b"view lifetime normalization"),
                             ("readonly-write", b"indexed view assignment requires an admitted MutSlice"),
                             ("live-pointer-resize", b"view lifetime normalization"),
                             ("readonly-pointer-store", b"readonly pointer cannot write memory"),
                             ("copy-live-destination", b"view lifetime normalization")):
            source_path = scopes / (name + ".xr")
            register = proc.run([cli, "run", source_path], cwd=work, env=env, timeout=30)
            native = proc.run([cli, "build", source_path, "-o", work / "rejected"],
                              cwd=work, env=env, timeout=30)
            assert not register.ok and not native.ok and not register.timed_out and not native.timed_out
            if name == "suspension":
                require_refusal(cli, "test_lir_cli_buffer_storage/suspension", source_path, reason,
                                (register, native), (work / "rejected",))
            assert register.stderr == native.stderr and reason in native.stderr, (name, register.stderr, native.stderr)


if __name__ == "__main__":
    main()
