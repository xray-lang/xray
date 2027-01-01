"""A failed first step must retire its own frame before its caller resumes."""
import os
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory

from programs import program
from run import ROOT, proc


def landing_text(body, label):
    """A landing's text up to the shared exit. Its cleanup may go on in more blocks."""
    blocks = dict(re.findall(r"^(bb\d+): ;\n(.*?)(?=^(?:bb\d+|xrl_pending):)", body, re.M | re.S))
    path = [label]
    for name in path:
        path += [target for target in dict.fromkeys(re.findall(r"goto (bb\d+);", blocks[name])) if target not in path]
    return "".join(blocks[name] for name in path)


def verify(text):
    candidates = re.findall(r"^static XrtTaskStep (xrl_f\d+)\([^\n]+\) \{\n(.*?)^\}", text, re.M | re.S)
    (name, body), = [(name, body) for name, body in candidates if "xrt_native_channel_new(" in body]
    if not re.search(rf"XrtTaskStep child = {name}\(NULL,.*\n\s*if \(child.failed\)", text):
        raise AssertionError("the caller must handle an immediate failed child step")
    sending = body.index("xrt_native_channel_i64_send_begin_status(")
    receiving = body.index("xrt_native_channel_i64_recv_begin_status(")
    printed = body[sending:receiving]
    direct = re.findall(r"^\s*xrt_print_line\(xrl_print_pieces, UINT32_C\(\d+\), UINT32_C\(\d+\)\);$", printed, re.M)
    if len(direct) != 5 or printed.count("xrt_print_line(") != len(direct):
        raise AssertionError("printing with live channel owners must not publish a pending failure")
    # Send and receive are actual cancellation points. Both failed child
    # paths must relinquish their live owners before the common frame exit.
    for start, operation in ((sending, body[sending:receiving]), (receiving, body[receiving:])):
        # The operation's own answer selects the edge; only a failed one reads the status.
        edge = re.search(r"(v\d+) = xrl_i64_answer\.tag == XRT_CHANNEL_ANSWER_FAILED \? [^;]*->status : 0;"
                         r"[^}]*\}\s+if \(\1 == 0\).*?\} else \{.*?goto (bb\d+);", operation, re.S)
        if not edge:
            raise AssertionError("a channel operation must select its cancellation edge")
        landing = landing_text(body, edge.group(2))
        if not re.search(r"xrt_managed_home_clear\(.*?goto xrl_pending;", landing, re.S):
            raise AssertionError("a cancelled operation must release the channel before the shared exit")
        if start == receiving and not re.search(r"xrt_unwind_begin\(.*?xrt_unwind_end\(", landing, re.S):
            raise AssertionError("the receive cancellation must run deferred cleanup")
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
