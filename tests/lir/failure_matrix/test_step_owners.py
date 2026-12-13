"""A failed first step must retire its own frame before its caller resumes."""
import os
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from programs import program
from run import ROOT, proc


def verify(text):
    candidates = re.findall(r"^static XrtTaskStep (xrl_f\d+)\([^\n]+\) \{\n(.*?)^\}", text, re.M | re.S)
    (name, body), = [(name, body) for name, body in candidates if "xrt_native_channel_new(" in body]
    if not re.search(rf"XrtTaskStep child = {name}\(NULL,.*\n\s*if \(child.failed\)", text):
        raise AssertionError("the caller must handle an immediate failed child step")
    sending = body.index("xrt_native_channel_i64_send_begin_status(")
    receiving = body.index("xrt_native_channel_i64_recv_begin_status(")
    printing = re.findall(r"if \(xrt_print_line\([^\n]+\) \{\s*([^}]+)\}", body[sending:receiving])
    if not printing or any(branch.strip() != "goto xrl_pending;" for branch in printing):
        raise AssertionError("a failed write with live channel owners must reach the shared exit")
    failed = "return (XrtTaskStep){.failed=true};"
    if body.count(failed) != 1 or body.count("xrl_pending: ;") != 1:
        raise AssertionError("the managed child needs a single failed return")
    cleanup = ("xrl_pending: ; if (xrl_frame && xrt_managed_frame_leave(xrl_root, xrl_frame) "
               "!= XRT_MANAGED_OK) abort(); " + failed)
    if cleanup not in " ".join(body.split()):
        raise AssertionError("the active child frame must leave before publishing the failed step")


if __name__ == "__main__":
    cli = Path(sys.argv[1]).resolve(strict=True)
    with TemporaryDirectory() as directory:
        source = Path(directory) / "owners.xr"
        generated = source.with_suffix(".c")
        source.write_bytes(program("body", "channel", "physical").encode())
        proc.run([cli, "build", source, "--c-only", "-o", generated], cwd=source.parent,
                 env=dict(os.environ, XRAY_STDLIB_PATH=str(ROOT / "stdlib")), timeout=30, check=True)
        verify(generated.read_text(encoding="utf-8"))
