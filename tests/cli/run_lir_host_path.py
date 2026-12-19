"""Check shared host path results and filesystem effects on both product backends."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile


@contextmanager
def file_descriptor_limit(enabled):
    if os.name == "nt" or not enabled:
        yield
        return
    import resource

    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    limit = 64 if soft == resource.RLIM_INFINITY else min(soft, 64)
    resource.setrlimit(resource.RLIMIT_NOFILE, (limit, hard))
    try:
        yield
    finally:
        resource.setrlimit(resource.RLIMIT_NOFILE, (soft, hard))


def stat_observations(path, is_link):
    metadata = path.stat()
    is_file = stat.S_ISREG(metadata.st_mode)
    is_dir = stat.S_ISDIR(metadata.st_mode)
    if os.name == "nt":
        mode = stat.S_IRUSR | (metadata.st_mode & stat.S_IWUSR)
        if is_dir:
            mode |= stat.S_IXUSR
        ctime_ns = getattr(metadata, "st_birthtime_ns", metadata.st_ctime_ns)
        ids = [False, False]
    else:
        mode = metadata.st_mode & 0o777
        ctime_ns = metadata.st_ctime_ns
        ids = [True, metadata.st_uid, True, metadata.st_gid]
    return [True, metadata.st_size, mode, metadata.st_mtime_ns // 10**9,
            metadata.st_atime_ns // 10**9, ctime_ns // 10**9, *ids, is_file, is_dir, is_link]


def observer_stdlib(work, root, fixtures):
    # The copied canonical module gives the fixtures access to private leaves.
    stdlib = work / "stdlib"
    shutil.copytree(root / "stdlib", stdlib)
    with (stdlib / "io/io.xr").open("ab") as module:
        for observer in ("file_stat_observer.xr", "rmdir_observer.xr"):
            module.write(b"\n" + (fixtures / observer).read_bytes())
    return stdlib


def link_directory(directory):
    target = directory / "target-dir"
    target.mkdir()
    link = directory / "link-dir"
    if os.name == "nt":
        subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", "link-dir", "target-dir"],
                       cwd=directory, capture_output=True, check=True, timeout=30)
    else:
        link.symlink_to("target-dir", target_is_directory=True)
    return link


def identity_links(directory):
    """A file, a hard link to it, a link to it and a link to nothing. Windows
    creates directory junctions, which need no privilege."""
    (directory / "sample.txt").write_bytes(b"sample")
    (directory / "other.txt").write_bytes(b"old other")
    os.link(directory / "sample.txt", directory / "hard-link")
    if os.name == "nt":
        (directory / "linked-dir").mkdir()
        for link, target in (("link", "linked-dir"), ("dangling", "missing-dir")):
            subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", link, target],
                           cwd=directory, capture_output=True, check=True, timeout=30)
    else:
        (directory / "link").symlink_to("sample.txt")
        (directory / "dangling").symlink_to("missing-target")


def check_stat_observer(work, stdlib, binary, run):
    directory = work / "stat-observer"
    directory.mkdir()
    data_file = directory / "元数据.txt"
    data_file.write_bytes(b"measure\0size")
    link = link_directory(directory)
    fixture = directory / "observe.xr"
    fixture.write_text('import { observeFileStat } from io\nimport path\n'
                       'observeFileStat(path.from("元数据.txt"))\n'
                       'observeFileStat(path.from("link-dir"))\n'
                       'observeFileStat(path.from("absent"))\n', encoding="utf-8")
    values = [*stat_observations(data_file, False), *stat_observations(link, True), False]
    expected = "".join(str(value).lower() + "\n" for value in values).encode("ascii")
    vm = run([binary, "run", fixture], directory, "observe-vm", stdlib=stdlib)
    output = directory / ("observer.exe" if os.name == "nt" else "observer")
    built = run([binary, "build", fixture, "-o", output], directory, "observe-build", stdlib=stdlib)
    assert built[0] == 0 and not built[2], built
    native = run([output], directory, "observe-native")
    assert vm == native == (0, expected, b""), (vm, native, expected)
    print("file_stat_observer: both backends match all metadata fields and the followed link")


def check_long_relative_path(work, fixtures, binary, run):
    source = fixtures / "long_relative_realpath.xr"
    segment = "long-relative-component-with-forty-eight-letters"
    relative = Path(segment, segment, segment, segment, "found.txt")
    cwd = work / "long-relative"
    target = cwd / relative
    if os.name == "nt":
        assert len(str(relative).encode("utf-16-le")) // 2 < 248, relative
        assert len(str(target).encode("utf-16-le")) // 2 > 260, target
        if target.drive.startswith("\\\\"):
            target = Path("\\\\?\\UNC\\" + str(target)[2:])
        else:
            target = Path("\\\\?\\" + str(target))
    target.parent.mkdir(parents=True)
    target.write_bytes(b"found\0bytes")
    executable = work / ("long-relative-guest.exe" if os.name == "nt" else "long-relative-guest")
    vm = run([binary, "run", source], cwd, "realpath-vm")
    built = run([binary, "build", source, "-o", executable], work, "realpath-build")
    assert built[0] == 0 and not built[2] and executable.is_file(), built
    native = run([executable], cwd, "realpath-native")
    assert vm == native == (0, b"true\ntrue\n", b""), (vm, native)
    print("long relative realpath: both backends found the file and rejected the missing path")



def check_chmod(work, fixtures, binary, run):
    for name in ("chmod", "chmod_nul", "chmod_bad_mode", "chmod_unrelated"):
        source = fixtures / (name + ".xr")
        vm_dir, native_dir = work / (name + "-vm"), work / (name + "-native")
        for cwd in (vm_dir, native_dir):
            cwd.mkdir()
            first = cwd / "权限.txt"
            first.write_bytes(b"keep")
            first.chmod(0o600)
            second = cwd / "可写.txt"
            second.write_bytes(b"persist")
            second.chmod(0o400)
        output = native_dir / ("chmod-guest.exe" if os.name == "nt" else "chmod-guest")
        try:
            vm = run([binary, "run", source], vm_dir, "run")
            built = run([binary, "build", source, "-o", output], native_dir, "build")
            if name == "chmod_unrelated":
                assert vm == built and vm[0] == 1 and not vm[1] and not output.exists(), (vm, built)
                assert b"error: expression cannot satisfy its declared type" in vm[2], vm
                continue
            assert built[0] == 0 and not built[2] and output.is_file(), built
            native = run([output], native_dir, "native")
            assert vm == native, (name, vm, native)
            if name == "chmod":
                assert vm == (0, b"true\ntrue\nfalse\n", b""), vm
            else:
                assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
            expected = (0o400, 0o600) if name == "chmod" else (0o600, 0o400)
            for cwd in (vm_dir, native_dir):
                for leaf, mode, data in zip(("权限.txt", "可写.txt"), expected, (b"keep", b"persist")):
                    path = cwd / leaf
                    observed = path.stat()
                    if os.name == "nt":
                        readonly = bool(observed.st_file_attributes & stat.FILE_ATTRIBUTE_READONLY)
                        actual = 0o400 if readonly else 0o600
                    else:
                        actual = stat.S_IMODE(observed.st_mode)
                    assert actual == mode and path.read_bytes() == data, (name, leaf, actual, mode)
        finally:
            for cwd in (vm_dir, native_dir):
                for leaf in ("权限.txt", "可写.txt"):
                    (cwd / leaf).chmod(0o600)
    print("chmod: both backends agree on permission changes, refusal, and malformed Path or mode")


def check_symlink(work, fixtures, binary, run):
    names = ("symlink", "symlink_source_nul", "symlink_name_nul", "symlink_unrelated_target",
             "symlink_unrelated_name")
    for name in names:
        source = fixtures / (name + ".xr")
        vm_dir, native_dir = work / (name + "-vm"), work / (name + "-native")
        for cwd in (vm_dir, native_dir):
            cwd.mkdir()
            parent = cwd / "链接"
            parent.mkdir()
            (parent / "目标.txt").write_bytes(b"target\0bytes")
            (parent / "真实目录").mkdir()
            (parent / "真实目录" / "marker").write_bytes(b"directory target")
            (parent / "occupied").write_bytes(b"keep")
            # A caller-cwd lookup would misclassify the actual directory as a file.
            (cwd / "真实目录").write_bytes(b"decoy")
        output = native_dir / ("link-guest.exe" if os.name == "nt" else "link-guest")
        vm = run([binary, "run", source], vm_dir, "run")
        built = run([binary, "build", source, "-o", output], native_dir, "build")
        if name.startswith("symlink_unrelated"):
            assert vm == built and vm[0] == 1 and not vm[1] and not output.exists(), (name, vm, built)
            assert b"error: expression cannot satisfy its declared type" in vm[2], (name, vm)
            continue
        assert built[0] == 0 and not built[2] and output.is_file(), built
        native = run([output], native_dir, "native")
        assert vm == native, (name, vm, native)
        if name != "symlink":
            assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
            for cwd in (vm_dir, native_dir):
                assert not os.path.lexists(cwd / "链接" / "file-link")
            continue

        expected = (0, b"true\ntrue\ntrue\nfalse\nfalse\n", b"")
        if os.name == "nt" and vm != expected:
            try:
                os.symlink("目标.txt", vm_dir / "链接" / "host-capability-check")
            except OSError as error:
                raise AssertionError(("Windows could not independently create a real symbolic link",
                                      error.winerror, str(error), vm, native)) from error
        assert vm == expected, (vm, native)
        for cwd in (vm_dir, native_dir):
            parent = cwd / "链接"
            for entry, text in (("file-link", "目标.txt"), ("dir-link", "真实目录"), ("missing-link", "absent")):
                link = parent / entry
                assert link.is_symlink() and os.readlink(link) == text, (entry, link)
                if os.name == "nt":
                    attributes = link.lstat()
                    assert attributes.st_reparse_tag == stat.IO_REPARSE_TAG_SYMLINK, (entry, attributes)
                    assert bool(attributes.st_file_attributes & stat.FILE_ATTRIBUTE_DIRECTORY) == (entry == "dir-link")
            assert (parent / "file-link").read_bytes() == b"target\0bytes"
            assert (parent / "dir-link" / "marker").read_bytes() == b"directory target"
            assert not (parent / "missing-link").exists()
            assert (parent / "occupied").read_bytes() == b"keep"
            assert (cwd / "真实目录").read_bytes() == b"decoy"
            assert not (cwd / "missing-parent").exists()
    print("symlink: both backends agree on real relative file, directory and dangling links and refusal")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    sys.path.insert(0, str(root / "scripts"))
    sys.path.insert(0, str(root / "tests/lib"))
    from xraytest.diagnostics import fixture_stderr
    from xray_process import run_child

    fixtures = root / "tests/fixtures/lir_cli/host_path"
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    args.output.mkdir(parents=True, exist_ok=True)

    def run(command, cwd, stem, limit=False, stdlib=None):
        out, err = cwd / (stem + ".stdout"), cwd / (stem + ".stderr")
        env = dict(environment, XRAY_STDLIB_PATH=str(stdlib)) if stdlib is not None else environment
        with out.open("xb") as stdout, err.open("xb") as stderr:
            with file_descriptor_limit(limit):
                status = run_child(list(map(str, command)), cwd=cwd, env=env,
                                   stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=30)
        return status, out.read_bytes(), err.read_bytes()

    old_time_ns = 946684800 * 10**9

    def run_path_case(command, cwd, name, *, limit=False, stdlib=None):
        if name != "touch_nul":
            return run(command, cwd, "run", limit=limit, stdlib=stdlib)
        # Scope the timestamp observation to the rejected operation. In
        # particular the native compiler works in this same directory.
        sentinel = cwd / "file"
        os.utime(sentinel, ns=(old_time_ns, old_time_ns))
        result = run(command, cwd, "run", limit=limit, stdlib=stdlib)
        after = sentinel.stat()
        assert (after.st_atime_ns, after.st_mtime_ns) == (old_time_ns, old_time_ns), (
            name, cwd.name, old_time_ns, after.st_atime_ns, after.st_mtime_ns)
        return result

    with tempfile.TemporaryDirectory(prefix="host-path-", dir=args.output.resolve()) as directory:
        work = Path(directory)
        check_long_relative_path(work, fixtures, binary, run)
        check_chmod(work, fixtures, binary, run)
        check_symlink(work, fixtures, binary, run)
        stdlib = observer_stdlib(work, root, fixtures)
        private_types = ("file_storage_private", "file_stat_private")
        chdir_rejections = ("chdir_string", "chdir_unrelated")
        io_source = root / "stdlib/io/io.xr"
        io_lines = io_source.read_text(encoding="utf-8").splitlines()

        def mutation_failure(operation):
            site, = (f"{n}:{line.index('__' + operation + '(') + 1}"
                     for n, line in enumerate(io_lines, 1) if line.startswith(f"export fn {operation}("))
            return fixture_stderr(f"XR_RUN_6002: value operation rejected (status 1) at {{source}}:{site}-{site}\n",
                                  io_source)

        mutations = tuple("recovered_mutation_" + op for op in ("chdir", "chmod", "mkdir", "rename"))
        for name in ("mkdir", "mkdirp", "nul_path", "chdir", "chdir_nul", *chdir_rejections,
                     "rename", "rename_nul_source", "rename_nul_destination", "recovered_mutation", *mutations,
                     "remove", "remove_nul", "rmdir", "rmdir_nul", "touch", "touch_nul", "symlink_same_directory",
                     "file_open_write", "file_open_refused", "file_stat", "file_stat_nul",
                     "file_stat_public", "file_identity", *private_types):
            source = fixtures / (name + ".xr")
            mirrored = stdlib if name in ("rmdir", "rmdir_nul") else None
            vm_dir, native_dir = work / (name + "-vm"), work / (name + "-native")
            for cwd in (vm_dir, native_dir):
                cwd.mkdir()
                (cwd / "file").write_bytes(b"keep")
                if name in ("chdir", "chdir_nul"):
                    (cwd / "目录").mkdir()
                    (cwd / "目录" / "marker.txt").write_bytes(b"child-only")
                if name == "mkdirp":
                    (cwd / "occupied").write_bytes(b"sentinel")
                elif name == "rename":
                    (cwd / "起点.txt").write_bytes(b"old\x00bytes")
                    (cwd / "source").write_bytes(b"new")
                    (cwd / "occupied").write_bytes(b"existing")
                elif name in ("rename_nul_source", "rename_nul_destination", "remove_nul", "recovered_mutation", *mutations):
                    (cwd / "must-stay").write_bytes(b"untouched")
                if name in ("remove", "rmdir"):
                    (cwd / "nonempty").mkdir()
                    (cwd / "nonempty" / "child").write_bytes(b"nonempty")
                if name == "remove":
                    (cwd / "删除.txt").write_bytes(b"removed\x00file")
                    link_directory(cwd)
                    (cwd / "target-dir" / "sentinel").write_bytes(b"linked file")
                if name in ("rmdir", "rmdir_nul"):
                    (cwd / "空目录").mkdir()
                if name == "touch":
                    (cwd / "文件.txt").write_bytes(b"before\0after")
                    (cwd / "目录").mkdir()
                    for name_to_touch in ("文件.txt", "目录"):
                        os.utime(cwd / name_to_touch, ns=(old_time_ns, old_time_ns))
                if name == "file_open_write":
                    (cwd / "preserved").write_bytes(b"preserve")
                    (cwd / "truncated").write_bytes(b"truncate")
                if name in ("file_stat", "file_stat_public"):
                    (cwd / "数据.txt").write_bytes(b"snapshot")
                    (cwd / "目录").mkdir()
                if name == "file_identity":
                    identity_links(cwd)
            limited = name == "file_open_write"
            vm = run_path_case([binary, "run", source], vm_dir, name, limit=limited, stdlib=mirrored)
            output = native_dir / ("program.exe" if os.name == "nt" else "program")
            built = run([binary, "build", source, "-o", output], native_dir, "build", stdlib=mirrored)
            if name in chdir_rejections:
                assert vm == built and vm[0] == 1 and not vm[1] and not output.exists(), (name, vm, built)
                assert b"error: expression cannot satisfy its declared type" in vm[2], (name, vm)
            elif name == "unregistered" or name in private_types:
                assert vm == built, (name, vm, built)
                assert vm[0] == 1 and not vm[1] and not output.exists(), (name, vm)
                expected = (b"import requires an exported declaration" if name in private_types else
                            b"function without a scalar body is not supported by LIR lowering yet")
                assert expected in vm[2], vm
            else:
                assert built[0] == 0 and not built[2], (name, built)
                native = run_path_case([output], native_dir, name, limit=limited)
                assert vm == native, (name, vm, native)
                if name == "mkdir":
                    assert vm == (0, b"true\ntrue\nfalse\nfalse\n", b""), vm
                    assert all((cwd / "目录").is_dir() and not (cwd / "missing").exists()
                               for cwd in (vm_dir, native_dir)), name
                elif name == "mkdirp":
                    assert vm == (0, b"true\ntrue\nfalse\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "probe-root" / "child" / "grandchild").is_dir(), name
                        assert (cwd / "occupied").read_bytes() == b"sentinel", name
                        assert not (cwd / "occupied" / "child").exists(), name
                elif name == "chdir":
                    assert vm == (0, b"true\n" * 9, b""), vm
                elif name == "chdir_nul":
                    assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
                elif name in ("recovered_mutation", *mutations):
                    if name == "recovered_mutation":
                        assert vm == (0, b"retained\n", b""), vm
                    else:
                        expected = mutation_failure(name.removeprefix("recovered_mutation_"))
                        assert vm == (1, b"", expected), (name, vm, expected)
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "must-stay").read_bytes() == b"untouched"
                        assert not (cwd / "must-not-exist").exists()
                elif name in ("nul_path", "file_stat_nul"):
                    assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
                    assert all(not (cwd / "must-not-exist").exists() for cwd in (vm_dir, native_dir)), name
                elif name == "rename":
                    collision = b"false\n" if os.name == "nt" else b"true\n"
                    assert vm == (0, b"true\nfalse\n" + collision, b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert not (cwd / "起点.txt").exists() and not (cwd / "missing").exists(), name
                        assert (cwd / "到达.txt").read_bytes() == b"old\x00bytes"
                        if os.name == "nt":
                            assert (cwd / "source").read_bytes() == b"new"
                            assert (cwd / "occupied").read_bytes() == b"existing"
                        else:
                            assert not (cwd / "source").exists()
                            assert (cwd / "occupied").read_bytes() == b"new"
                elif name in ("rename_nul_source", "rename_nul_destination", "remove_nul", "rmdir_nul"):
                    assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
                    for cwd in (vm_dir, native_dir):
                        if name == "rmdir_nul":
                            assert (cwd / "空目录").is_dir(), name
                        else:
                            assert (cwd / "must-stay").read_bytes() == b"untouched", name
                        assert not (cwd / "must-not-exist").exists()
                elif name == "remove":
                    assert vm == (0, b"true\nfalse\nfalse\ntrue\nfalse\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert not (cwd / "删除.txt").exists() and not os.path.lexists(cwd / "link-dir"), name
                        assert (cwd / "nonempty" / "child").read_bytes() == b"nonempty", name
                        assert (cwd / "target-dir" / "sentinel").read_bytes() == b"linked file", name
                elif name == "rmdir":
                    assert vm == (0, b"true\nfalse\nfalse\nfalse\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert not (cwd / "空目录").exists(), name
                        assert (cwd / "nonempty" / "child").read_bytes() == b"nonempty", name
                elif name == "symlink_same_directory":
                    assert vm == (0, b"true\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        link = cwd / "missing"
                        assert link.is_symlink() and os.readlink(link) == "file"
                elif name == "touch":
                    assert vm == (0, b"true\ntrue\ntrue\nfalse\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        for name_to_touch in ("文件.txt", "目录"):
                            metadata = (cwd / name_to_touch).stat()
                            assert metadata.st_atime_ns > old_time_ns and metadata.st_mtime_ns > old_time_ns
                        assert (cwd / "文件.txt").read_bytes() == b"before\0after"
                        assert (cwd / "created").is_file() and (cwd / "created").stat().st_size == 0
                        assert not (cwd / "missing").exists()
                elif name == "touch_nul":
                    assert vm[0] == 1 and not vm[1] and b"XR_RUN_6002: value operation rejected (status 1)" in vm[2], vm
                elif name == "file_open_write":
                    assert vm == (0, b"true\n" * 5, b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "preserved").read_bytes() == b"preserve"
                        assert (cwd / "truncated").read_bytes() == b""
                        assert (cwd / "implicit").is_file()
                elif name == "file_stat":
                    expected = b"true\n8\ntrue\nfalse\ntrue\ntrue\nfalse\nfalse\n-1\nfalse\n"
                    assert vm == (0, expected, b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "数据.txt").read_bytes() == b"snapshot"
                        assert (cwd / "目录").is_dir() and not (cwd / "不存在").exists()
                elif name == "file_identity":
                    assert vm == (0, b"false\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "sample.txt").read_bytes() == b"sample", name
                        assert (cwd / "hard-link").read_bytes() == b"sample", name
                        assert (cwd / "copy.txt").read_bytes() == b"sample", name
                        assert (cwd / "other.txt").read_bytes() == b"sample", name
                        assert not (cwd / "不存在").exists(), name
                elif name == "file_stat_public":
                    assert vm == (0, b"8\ntrue\n-7\n0\n0\ntrue\ntrue\ntrue\n", b""), vm
                    for cwd in (vm_dir, native_dir):
                        assert (cwd / "数据.txt").read_bytes() == b"snapshot"
                        assert not (cwd / "不存在").exists()
                else:
                    assert vm == (0, b"true\n", b""), vm
                    assert all(not (cwd / "missing").exists() for cwd in (vm_dir, native_dir)), name
            assert all((cwd / "file").read_bytes() == b"keep" for cwd in (vm_dir, native_dir)), name
            print(f"{name}: VM and native agree on output, exit and filesystem effects")
        check_stat_observer(work, stdlib, binary, run)


if __name__ == "__main__":
    main()
