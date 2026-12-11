"""Exercise the canonical Sync slot, its Sendable payload proof and its module boundary."""
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


PROBE = """
final class _SlotProbe<T: Sendable> implements Sendable {
    private const storage: __ProtectedSlotStorage
    private const readers: Atomic<i64>
    init(value: T) {
        this.storage = __ProtectedSlotStorage(value)
        this.readers = Atomic<i64>(0)
    }
    read(body: fn(T) -> i64) -> i64 {
        this.readers.fetchAdd(1, Ordering.AcquireRelease)
        defer { this.readers.fetchSub(1, Ordering.AcquireRelease) }
        return body(this.storage.snapshot<T>())
    }
    get() -> T { return this.storage.snapshot<T>() }
}

const slotProbe = _SlotProbe<i64>(41)
fn readSlotProbe() -> i64 { return slotProbe.read((v) => v + 1) }
export fn runSlotProbe() -> i64 {
    var reader = go readSlotProbe()
    return await reader + slotProbe.get() - 41
}
"""


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-sync-slot-") as temp:
        work = Path(temp)
        stdlib = work / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "sync/sync.xr"
        original = module.read_bytes()
        module.write_bytes(original + PROBE.encode())
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), XRAY_WORKERS="2")
        source = work / "main.xr"
        source.write_text("import { runSlotProbe } from sync\nprint(runSlotProbe())\n", encoding="utf-8")
        native = work / ("probe.exe" if os.name == "nt" else "probe")

        def run(*args, expected=None):
            result = proc.run([xray, *args], cwd=work, env=env, timeout=30)
            if expected:
                assert not result.ok and expected in result.stderr, (result.stdout, result.stderr)
            else:
                assert result.ok, (result.stdout, result.stderr)
            return result

        run("check", source)
        vm = run("run", source)
        run("build", "--native", source, "-o", native)
        built = proc.run([native], cwd=work, env=env, timeout=30)
        assert built.ok and vm.stdout == built.stdout == b"42\n", (vm.stdout, built.stdout, built.stderr)

        source.write_text("fn hold(s: __ProtectedSlotStorage) {}\n", encoding="utf-8")
        run("check", source, expected=b"internal to the standard module")
        imposter = work / "sync/sync.xr"
        imposter.parent.mkdir()
        imposter.write_text(PROBE, encoding="utf-8")
        run("check", imposter, expected=b"internal to the standard module")

        module.write_bytes(original + b"""
class _MutableSlotPayload {
    value: i64
    init() { this.value = 1 }
    change() { this.value = 2 }
}
export fn runSlotProbe() { const slot = __ProtectedSlotStorage(_MutableSlotPayload()) }
""")
        source.write_text("import { runSlotProbe } from sync\nrunSlotProbe()\n", encoding="utf-8")
        run("check", source, expected=b"payload must be Sendable")


if __name__ == "__main__":
    main()

