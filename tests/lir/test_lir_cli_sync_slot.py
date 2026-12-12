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
    private const writer: Atomic<bool>
    init(value: T) {
        this.storage = __ProtectedSlotStorage(value)
        this.readers = Atomic<i64>(0)
        this.writer = Atomic<bool>(false)
    }
    read(body: fn(T) -> i64) -> i64 {
        this.readers.fetchAdd(1, Ordering.AcquireRelease)
        defer { this.readers.fetchSub(1, Ordering.AcquireRelease) }
        return body(this.storage.snapshot<T>())
    }
    private acquireWriter() {
        while (true) {
            const (_, acquired) = this.writer.compareExchange(false, true, Ordering.AcquireRelease)
            if (acquired) { return }
            time.sleep(1)
        }
    }
    write<U>(body: fn(ref T) -> U) -> U {
        this.acquireWriter()
        defer { this.writer.store(false, Ordering.Release) }
        return this.storage.withWrite<T>(body)
    }
    tryWrite<U>(body: fn(ref T) -> U) -> U? {
        const (_, acquired) = this.writer.compareExchange(false, true, Ordering.AcquireRelease)
        if (!acquired) { return null }
        defer { this.writer.store(false, Ordering.Release) }
        return this.storage.withWrite<T>(body)
    }
    get() -> T { return this.storage.snapshot<T>() }
    private pauseAndClaim() {
        time.sleep(1)
        this.readers.fetchAdd(1, Ordering.AcquireRelease)
    }
    guarded() -> T {
        this.pauseAndClaim()
        defer { this.readers.fetchSub(1, Ordering.AcquireRelease) }
        return this.storage.snapshot<T>()
    }
    readerCount() -> i64 { return this.readers.load(Ordering.Acquire) }
}

const wordSlot = _SlotProbe<string>("hello")
const arraySlot = _SlotProbe<Array<i64>>([3, 5, 8])
fn readWord() -> string { return wordSlot.get() }
fn guardedWord() -> string { return wordSlot.guarded() }
fn readArray() -> i64 {
    var copy = arraySlot.get()
    copy.push(13)
    return len(copy)
}
export fn readOwners() {
    var word = go readWord()
    print(await word)
    var array = go readArray()
    print(await array)
    print(len(arraySlot.get()))
    var guarded = go guardedWord()
    print(await guarded)
    print(wordSlot.readerCount())
    print(len(arraySlot.guarded()))
    print(arraySlot.readerCount())
}

const slotProbe = _SlotProbe<i64>(41)
fn readSlotProbe() -> i64 { return slotProbe.read((v) => v + 1) }
fn increase(v: ref i64) -> i64 { v += 2; return v + 5 }
fn changeThenPanic(v: ref i64) -> i64 { v += 4; return 1 / (v - v) }
const failed = __ProtectedSlotStorage(43)
fn failWriter() -> i64 { return failed.withWrite<i64>(changeThenPanic) }
fn successfulWrite() -> i64 { return slotProbe.write(increase) }
fn tryAgain() -> i64 { return slotProbe.tryWrite(increase) ?? -1 }
fn failGuarded(v: ref i64) -> i64 { v += 4; return 1 / (v - v) }
fn failWhileLocked() -> i64 { return slotProbe.write(failGuarded) }
fn readAfterFailure() -> i64 { return failed.snapshot<i64>() }
export fn writeSlotProbe() -> i64 {
    print(successfulWrite())
    var worker = go failWriter()
    match (worker.awaitResult()) {
        TaskResult.Panic { info } => print(info.code),
        _ => print("unexpected"),
    }
    print(slotProbe.get())
    var locked = go failWhileLocked()
    match (locked.awaitResult()) {
        TaskResult.Panic { info } => print(info.code),
        _ => print("unexpected"),
    }
    print(tryAgain())
    return readAfterFailure()
}
export fn ordinaryWriteProbe() -> i64 {
    print(successfulWrite())
    print(slotProbe.get())
    print(tryAgain())
    return readAfterFailure()
}
// Also exercise both writes without a recovery boundary.
export fn failedWriteProbe() -> i64 { var worker = go failWriter(); return await worker }
export fn lockedWriteProbe() -> i64 { var locked = go failWhileLocked(); return await locked }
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

        source.write_text("import { writeSlotProbe } from sync\ntry { print(writeSlotProbe()) } catch panic (p) { print(\"unexpected\", p.code) }\n", encoding="utf-8")
        run("check", source)
        vm = run("run", source)
        run("build", "--native", source, "-o", native)
        built = proc.run([native], cwd=work, env=env, timeout=30)
        assert built.ok and vm.stdout == built.stdout == b"48\n420\n43\n420\n54\n47\n", (vm.stdout, built.stdout, built.stderr)

        source.write_text("import { ordinaryWriteProbe } from sync\nprint(ordinaryWriteProbe())\n", encoding="utf-8")
        run("check", source)
        vm = run("run", source)
        run("build", "--native", source, "-o", native)
        built = proc.run([native], cwd=work, env=env, timeout=30)
        assert built.ok and vm.stdout == built.stdout == b"48\n43\n50\n43\n", (vm.stdout, built.stdout, built.stderr)

        fatal = b"[Uncaught Panic] E0420: division by zero\n"
        for probe in ("failedWriteProbe", "lockedWriteProbe"):
            source.write_text(f"import {{ {probe} }} from sync\nprint({probe}())\n", encoding="utf-8")
            run("check", source)
            vm = proc.run([xray, "run", source], cwd=work, env=env, timeout=30)
            run("build", "--native", source, "-o", native)
            built = proc.run([native], cwd=work, env=env, timeout=30)
            assert (vm.ok, vm.stdout, vm.stderr) == (built.ok, built.stdout, built.stderr) == (False, b"", fatal), \
                (probe, vm.stdout, vm.stderr, built.stdout, built.stderr)

        source.write_text("import { readOwners } from sync\nreadOwners()\n", encoding="utf-8")
        run("check", source)
        vm = run("run", source)
        run("build", "--native", source, "-o", native)
        built = proc.run([native], cwd=work, env=env, timeout=30)
        assert built.ok and vm.stdout == built.stdout == b"hello\n4\n3\nhello\n0\n3\n0\n", (vm.stdout, built.stdout, built.stderr)

        # The same scoped argument leaves the callback's module access intact.
        module.write_bytes(original + PROBE.encode() + b"""
var globalCount: i64 = 0
fn changeGlobal(v: ref i64) -> i64 { globalCount += 1; v += 1; return v }
fn writeGlobal() -> i64 { return slotProbe.write(changeGlobal) }
export fn unsafeWorker() -> i64 { var task = go writeGlobal(); return await task }
""")
        source.write_text("import { unsafeWorker } from sync\nprint(unsafeWorker())\n", encoding="utf-8")
        run("check", source, expected=b"GO target requires the current instance root execution")

        # A second application to an ordinary ref retains the unscoped bound.
        module.write_bytes(original + PROBE.encode() + b"""
final class _MixedSlot implements Sendable {
    private const slot: __ProtectedSlotStorage
    init() { this.slot = __ProtectedSlotStorage(5) }
    run(cb: fn(ref i64) -> i64) -> i64 {
        var other: i64 = 0
        const extra = cb(ref other)
        return this.slot.withWrite<i64>(cb) + extra
    }
}
const mixed = _MixedSlot()
fn writeMixed() -> i64 { return mixed.run(increase) }
export fn unsafeWorker() -> i64 { var task = go writeMixed(); return await task }
""")
        run("check", source, expected=b"GO target requires the current instance root execution")

        # A mutable callable slot keeps its ordinary bound at the same call.
        module.write_bytes(original + PROBE.encode() + b"""
fn viaUnknown() -> i64 { var cb = increase; return slotProbe.write(cb) }
export fn unsafeWorker() -> i64 { var task = go viaUnknown(); return await task }
""")
        run("check", source, expected=b"GO target requires the current instance root execution")

        source.write_text("fn hold(s: __ProtectedSlotStorage) {}\n", encoding="utf-8")
        run("check", source, expected=b"internal to the standard module")
        imposter = work / "sync/sync.xr"
        imposter.parent.mkdir()
        imposter.write_text(PROBE, encoding="utf-8")
        run("check", imposter, expected=b"internal to the standard module")

        module.write_bytes(original + b"""
fn invalidWrite(v: i64) -> i64 { return v }
export fn runSlotProbe() -> i64 {
    const slot = __ProtectedSlotStorage(1)
    return slot.withWrite<i64>(invalidWrite)
}
""")
        source.write_text("import { runSlotProbe } from sync\nprint(runSlotProbe())\n", encoding="utf-8")
        run("check", source, expected=b"one exact ref payload callback")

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
