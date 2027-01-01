"""What the operations on paths and files do to the file system, seen from outside of the program."""

from __future__ import annotations

import os
import stat
import subprocess
from pathlib import Path

from guest import WINDOWS, Checks, Guest, lines, same

CHECKS = Checks()
SUPERUSER = not WINDOWS and os.geteuid() == 0
OLD_NS = 946684800 * 10**9


def junction(directory: Path, link: str, target: str) -> None:
    """A link to a directory, which needs no privilege on Windows."""
    if WINDOWS:
        subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", link, target], cwd=directory, capture_output=True,
                       check=True, timeout=30)
    else:
        (directory / link).symlink_to(target, target_is_directory=True)


def writable(path: Path) -> bool:
    return bool(path.stat().st_mode & stat.S_IWUSR)


@CHECKS.of("chmod")
def permission_bits(guest: Guest) -> None:
    cwd = guest.directory()
    first, second = cwd / "权限.txt", cwd / "可写.txt"
    first.write_bytes(b"keep")
    first.chmod(0o600)
    second.write_bytes(b"persist")
    second.chmod(0o400)
    try:
        same(guest.run(cwd=cwd), (0, lines(
            "done", "done", "no such file: absent", "cannot change 可写.txt: invalid argument",
            "cannot change 可写.txt: invalid argument", "cannot change 可写.txt\0ignored: path contains a NUL byte"), ""))
        same((writable(first), writable(second)), (False, True))
        if not WINDOWS:
            same([stat.S_IMODE(path.stat().st_mode) for path in (first, second)], [0o400, 0o600])
        same((first.read_bytes(), second.read_bytes()), (b"keep", b"persist"))
    finally:
        first.chmod(0o600)


@CHECKS.of("symlink")
def links(guest: Guest) -> None:
    cwd = guest.directory()
    parent = cwd / "链接"
    (parent / "真实目录").mkdir(parents=True)
    (parent / "目标.txt").write_bytes(b"target\0bytes")
    (parent / "真实目录/marker").write_bytes(b"directory target")
    (parent / "occupied").write_bytes(b"keep")
    # The target of a link belongs to its folder: one that looked here would find a file.
    (cwd / "真实目录").write_bytes(b"decoy")
    same(guest.run(cwd=cwd), (0, lines(
        "done", "done", "done", "cannot create 链接/occupied: already exists", "no such file: missing-parent/link",
        "cannot create 链接/nul-link: path contains a NUL byte",
        "cannot create 链接/nul-link\0ignored: path contains a NUL byte", "done"), ""))
    for link, text, folder in ((parent / "file-link", "目标.txt", False), (parent / "dir-link", "真实目录", True),
                               (parent / "missing-link", "absent", False), (cwd / "beside", "真实目录", False)):
        assert link.is_symlink() and os.readlink(link) == text, link
        if WINDOWS:
            facts = link.lstat()
            same((facts.st_reparse_tag, bool(facts.st_file_attributes & stat.FILE_ATTRIBUTE_DIRECTORY)),
                 (stat.IO_REPARSE_TAG_SYMLINK, folder))
    same((parent / "file-link").read_bytes(), b"target\0bytes")
    same((parent / "dir-link/marker").read_bytes(), b"directory target")
    same((parent / "occupied").read_bytes(), b"keep")
    same((cwd / "真实目录").read_bytes(), b"decoy")
    assert not (parent / "missing-link").exists() and not os.path.lexists(parent / "nul-link")
    assert not (cwd / "missing-parent").exists()


@CHECKS.of("rename")
def moved_names(guest: Guest) -> None:
    cwd = guest.directory()
    for name, data in (("起点.txt", b"old\0bytes"), ("source", b"new"), ("occupied", b"existing"),
                       ("must-stay", b"untouched")):
        (cwd / name).write_bytes(data)
    replaced = "cannot rename source: already exists" if WINDOWS else "done"
    same(guest.run(cwd=cwd), (0, lines(
        "done", "no such file: 起点.txt", "no such file: missing/child", replaced,
        "cannot rename must-stay: path contains a NUL byte",
        "cannot rename must-stay\0suffix: path contains a NUL byte"), ""))
    left = {"source": b"new", "occupied": b"existing"} if WINDOWS else {"occupied": b"new"}
    same({path.name: path.read_bytes() for path in cwd.iterdir()},
         {"到达.txt": b"old\0bytes", "must-stay": b"untouched", **left})


@CHECKS.of("touch")
def times(guest: Guest) -> None:
    cwd = guest.directory()
    (cwd / "目录").mkdir()
    (cwd / "文件.txt").write_bytes(b"before\0after")
    (cwd / "file").write_bytes(b"keep")
    for name in ("文件.txt", "目录", "file"):
        os.utime(cwd / name, ns=(OLD_NS, OLD_NS))
    same(guest.run(cwd=cwd), (0, lines("done", "done", "done", "no such file: missing/child",
                                       "cannot touch file\0suffix: path contains a NUL byte"), ""))
    for name in ("文件.txt", "目录"):
        facts = (cwd / name).stat()
        assert facts.st_atime_ns > OLD_NS and facts.st_mtime_ns > OLD_NS, (name, facts)
    # Another reader of the host may move an access time, so only the other one is stated.
    same((cwd / "file").stat().st_mtime_ns, OLD_NS)
    same([(cwd / name).read_bytes() for name in ("文件.txt", "created", "file")], [b"before\0after", b"", b"keep"])
    assert not (cwd / "missing").exists()


@CHECKS.of("retire")
def descriptors_are_given_back(guest: Guest) -> None:
    """The program opens more files than it may hold at once."""
    cwd = guest.directory()
    (cwd / "preserved").write_bytes(b"preserve")
    (cwd / "truncated").write_bytes(b"truncate")
    same(guest.run(cwd=cwd, limits="" if WINDOWS else "NOFILE=64"), (0, "closed\nretired\n", ""))
    same({path.name: path.read_bytes() for path in cwd.iterdir()},
         {"preserved": b"preserve", "truncated": b"", "implicit": b""})


@CHECKS.of("identity")
def one_file_with_many_names(guest: Guest) -> None:
    cwd = guest.directory()
    (cwd / "sample.txt").write_bytes(b"sample")
    (cwd / "other.txt").write_bytes(b"old other")
    os.link(cwd / "sample.txt", cwd / "hard-link")
    if WINDOWS:
        (cwd / "linked-dir").mkdir()
        junction(cwd, "link", "linked-dir")
        junction(cwd, "dangling", "missing-dir")
    else:
        (cwd / "link").symlink_to("sample.txt")
        (cwd / "dangling").symlink_to("missing-target")
    through_link = "is a directory: link" if WINDOWS else \
        "cannot copy to sample.txt: source and target are the same file"
    same(guest.run(cwd=cwd), (0, lines(
        "cannot copy to sample.txt: source and target are the same file",
        "cannot copy to hard-link: source and target are the same file", through_link,
        "done", "done", "true", "true", "false", "false"), ""))
    for name in ("sample.txt", "hard-link", "copy.txt", "other.txt"):
        same((name, (cwd / name).read_bytes()), (name, b"sample"))


@CHECKS.of("realpath")
def long_relative_path(guest: Guest) -> None:
    """The relative path fits into the old limit of Windows, and the whole one does not."""
    cwd = guest.directory()
    relative = "/".join(["long-relative-component-with-forty-eight-letters"] * 4)
    folder = cwd / relative
    assert len(relative) < 248 and len(str(folder)) + len("/found.txt") > 260, folder
    if WINDOWS:
        folder = Path("\\\\?\\" + str(folder))
    folder.mkdir(parents=True)
    (folder / "found.txt").write_bytes(b"found\0bytes")
    same(guest.run(cwd=cwd), (0, f"true\nno such file: {relative}/absent.txt\n", ""))


@CHECKS.of("stat")
def facts_of_the_host(guest: Guest) -> None:
    cwd = guest.directory()
    data = cwd / "元数据.txt"
    data.write_bytes(b"measure\0size")
    (cwd / "target-dir").mkdir()
    junction(cwd, "link-dir", "target-dir")

    def observed(path: Path, is_link: bool) -> list:
        facts = path.stat()
        mode, created, ids = facts.st_mode & 0o7777, facts.st_ctime_ns, [True, facts.st_uid, True, facts.st_gid]
        if WINDOWS:
            mode = stat.S_IRUSR | (facts.st_mode & stat.S_IWUSR) | (stat.S_IXUSR if path.is_dir() else 0)
            created, ids = getattr(facts, "st_birthtime_ns", facts.st_ctime_ns), [False, False]
        return [True, facts.st_size, mode, facts.st_mtime_ns // 10**6, facts.st_atime_ns // 10**6, created // 10**6,
                *ids, path.is_file(), path.is_dir(), is_link]

    def snapshot() -> list[str]:
        return [str(value).lower() for value in [*observed(data, False), *observed(cwd / "link-dir", True), False]]

    # An indexer of the host may read a new file at any moment and move its access time.
    # Every other fact is the same in both snapshots.
    before = snapshot()
    code, output, errors = guest.run(cwd=cwd)
    after, rows = snapshot(), output.splitlines()
    assert (code, errors, len(rows)) == (0, "", len(before)), (code, rows, errors)
    assert all(row in pair for row, pair in zip(rows, zip(before, after))), (rows, before, after)


@CHECKS.of("copy")
def mode_goes_along(guest: Guest) -> None:
    cwd = guest.directory()
    (cwd / "folder").mkdir()
    (cwd / "target.txt").write_bytes(b"target")
    script, copied = cwd / "script.sh", cwd / "copied.sh"
    script.write_bytes(b"#!/bin/sh\n")
    script.chmod(stat.S_IREAD if WINDOWS else 0o4750)
    mode = stat.S_IMODE(script.stat().st_mode)
    same(guest.run(cwd=cwd), (0, lines("is a directory: folder", "no such file: missing", "is a directory: folder",
                                       "target", "done", "true"), ""))
    same((stat.S_IMODE(copied.stat().st_mode), copied.read_bytes()), (mode, b"#!/bin/sh\n"))
    for path in (script, copied):
        path.chmod(stat.S_IREAD | stat.S_IWRITE)


def without_permission(guest: Guest) -> None:
    cwd = guest.directory()
    closed = cwd / "tree/closed"
    closed.mkdir(parents=True)
    (closed / "inner").write_bytes(b"inner")
    locked = cwd / "kept/locked"
    locked.mkdir(parents=True)
    (cwd / "kept/zone").mkdir()
    for name in ("locked/inner", "other", "zone/inner"):
        (cwd / "kept" / name).write_bytes(b"inner")
    for name in ("closed.txt", "readonly.txt", "target.txt"):
        (cwd / name).write_bytes(name.encode())
    (cwd / "closed.txt").chmod(0)
    (cwd / "readonly.txt").chmod(0o400)
    closed.chmod(0o100)
    locked.chmod(0o500)
    try:
        same(guest.run(cwd=cwd), (0, lines(
            "permission denied: closed.txt", "permission denied: readonly.txt", "permission denied: closed.txt",
            "permission denied: tree/closed", "permission denied: tree/closed", "permission denied: tree/closed",
            "true", "permission denied: kept/locked/inner", "true false false"), ""))
    finally:
        closed.chmod(0o700)
        locked.chmod(0o700)
    same([(cwd / name).read_bytes() for name in ("target.txt", "readonly.txt")], [b"target.txt", b"readonly.txt"])


def no_descriptor_left(guest: Guest) -> None:
    cwd = guest.directory()
    (cwd / "data.txt").write_bytes(b"still readable")
    same(guest.run(cwd=cwd, limits="NOFILE=64"),
         (0, "cannot open data.txt: too many open files\nstill readable\n", ""))


def no_room_left(guest: Guest) -> None:
    """Every step that could lose bytes reports it, and so does the close after it."""
    def outcome(reason: str) -> tuple:
        return 0, lines(*(f"{step}: cannot write full.bin: {reason}" for step in
                          ("write", "flush", "write after it", "close", "close")), "goes on"), ""

    # Each write arrives in part. Darwin counts an append from the start of that write,
    # so it accepts a part of every one.
    limit, cwd = 30000, guest.directory()
    same(guest.run(cwd=cwd, limits=f"FSIZE={limit} SIGXFSZ=ignored"), outcome("file is too large"))
    assert (cwd / "full.bin").read_bytes() in (b"A" * limit, b"A" * limit * 3)
    if Path("/dev/full").exists():
        cwd = guest.directory()
        (cwd / "full.bin").symlink_to("/dev/full")
        same(guest.run(cwd=cwd), outcome("no space left"))


def no_pipe_left(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory(), limits="NOFILE=64"),
         (0, "open a pipe: the host has no handle left\ntrue\ntrue\n", ""))


if not WINDOWS:
    CHECKS.of("descriptors")(no_descriptor_left)
    CHECKS.of("full")(no_room_left)
    CHECKS.of("pipes")(no_pipe_left)
    if not SUPERUSER:
        CHECKS.of("permission")(without_permission)
