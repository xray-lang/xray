"""Prepare an isolated standard library for Net cross-task ownership tests."""
import shutil


def prepare_stdlib(root, stdlib):
    shutil.copytree(root / "stdlib", stdlib)
    module = stdlib / "net/net.xr"
    text = module.read_text(encoding="utf-8")
    for name in ("NetConn", "NetListener"):
        plain = f"export final class {name} {{\n"
        sendable = f"export final class {name} implements Sendable {{\n"
        if text.count(plain) + text.count(sendable) != 1:
            raise ValueError(f"expected one exported stdlib declaration for {name}")
        text = text.replace(plain, sendable)
    module.write_text(text, encoding="utf-8")
