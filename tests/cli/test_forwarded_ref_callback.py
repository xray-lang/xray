"""Check forwarded ref contents at a generic callback's invocation point."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main(binary, fixture):
    with tempfile.TemporaryDirectory(prefix="xray-forwarded-ref-") as temp:
        directory = Path(temp)
        source = directory / "main.xr"
        executable = directory / ("main.exe" if os.name == "nt" else "main")
        shutil.copyfile(fixture, directory / fixture.name)
        source.write_text('''import { run } from "./ref_closure_generic_context"
fn apply<T>(f:fn(ref T)->i64, x:ref T, seed:move T)->i64 {
    x = move seed
    return f(ref x)
}
fn exercise()->i64 {
    var a = 1
    var b = 9
    const first = apply<i64>(fn(v)->i64 { v += 2; return v }, ref a, 20)
    const second = apply<i64>(fn(v)->i64 { v += 4; return v }, ref b, 30)
    return first * 1000000 + second * 10000 + a * 100 + b
}
print(run())
print(comptime exercise())
''', encoding="utf-8")

        def invoke(*command):
            result = subprocess.run(command, cwd=directory, capture_output=True, timeout=30,
                                    env={**os.environ, "NO_COLOR": "1"})
            return result.returncode, result.stdout, result.stderr

        expected = (0, b"42\n22342234\n", b"")
        vm = invoke(binary, "run", source)
        assert vm == expected, vm
        build = invoke(binary, "build", "--native", source, "-o", executable)
        assert build[0] == 0, build
        native = invoke(executable)
        assert native == expected, native

        source.write_text('''fn apply(f:fn(ref i64,ref i64)->i64,x:ref i64)->i64 { return f(ref x,ref x) }
fn exercise()->i64 {
    var a = 1
    return apply(fn(v,w)->i64 { v += w; return v }, ref a)
}
print(comptime exercise())
''', encoding="utf-8")
        refused = directory / "alias.exe"
        for command in (("run", source), ("build", "--native", source, "-o", refused)):
            code, stdout, stderr = invoke(binary, *command)
            assert code == 1 and stdout == b"", (command, code, stdout, stderr)
            assert stderr.rstrip().endswith(b"error: E0382: ref arguments of one call must not alias"), stderr
            assert not refused.exists(), refused


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
