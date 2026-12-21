"""Check the historical explicit propagation spelling against the same workload."""
from __future__ import annotations

import re
from pathlib import Path

import task362_workloads as workload

EXPLICIT = "e86d3d1646b7aaf283d97953665a1b63f3c74fbc"
FUNCTION = re.compile(
    r"^static uint8_t (xrl_f\d+)\(int64_t p0, int64_t \*xrl_success, XrlValue_\d+ \*xrl_error\) \{\n(.*?)^\}",
    re.M | re.S)
CALL = re.compile(
    r"volatile uint8_t xrl_status = (xrl_f\d+)\((v\d+), &(v\d+), &(v\d+)\);\s+"
    r"if \(xrl_status == UINT8_C\(0\)\)[\s{]*goto (bb\d+);[{}\s]*goto (bb\d+);")
ARGUMENT = re.compile(
    r"(v\d+) = \(int64_t\)UINT64_C\((\d+)\);\s+"
    r"(v\d+) = \(\(uint64_t\)p0 - \(uint64_t\)\1\) & UINT64_C\(18446744073709551615\);\s+"
    r"memcpy\(&(v\d+), &\3, sizeof\(\4\)\);")
EXIT = re.compile(r"\bgoto (bb\d+|xrl_rung\d+);|return UINT8_C\((\d+)\);")
COPY = re.compile(r"(\*xrl_error|xrl_raised|v\d+) = (xrl_raised|v\d+);")


def explicit_input(path: Path, depth: int, points: int) -> Path:
    source = path.read_bytes().decode("utf-8")
    name = "divisor" if depth else "fib"
    sites = depth * points if depth else 2
    calls = re.findall(rf"{name}\(n - \d+\)", source)
    if calls != [f"{name}(n - {k})" for k in range(1, sites + 1)]:
        raise ValueError(f"Unexpected calls in {path}")
    adapted = re.sub(rf"{name}\(n - \d+\)", r"(try \g<0>)", source)
    if re.sub(rf"\(try ({name}\(n - \d+\))\)", r"\1", adapted) != source:
        raise ValueError(f"Input changed beyond the propagation spelling in {path}")
    return workload.write(path.parent / "explicit" / path.name, adapted)


def error_path(body, labels, label, error):
    """Follow cleanup jumps and track the value returned to the caller."""
    path, live = [], {error}
    clears = 0
    while True:
        if label not in labels or label in path:
            raise ValueError(f"Broken failure path at {label}")
        path.append(label)
        start = labels[label]
        end = EXIT.search(body, start)
        if not end:
            raise ValueError(f"Missing failure exit at {label}")
        block = body[start:end.start()]
        if "xrl_status =" in block:
            raise ValueError(f"Unexpected propagation call at {label}")
        clears += block.count("xrt_managed_home_clear(") + block.count("xrt_managed_slot_drop(")
        for target, source in COPY.findall(block):
            if source in live:
                live.add(target)
            else:
                live.discard(target)
        if end[1]:
            label = end[1]
            continue
        if end[2] != "1" or "*xrl_error" not in live:
            raise ValueError(f"Lost the propagated error at {label}")
        return path, clears


def check_calls(source: str, depth: int, points: int) -> list[dict]:
    functions = FUNCTION.findall(source)
    if len(functions) != (2 if depth else 1):
        raise ValueError("Unexpected number of throwing functions")
    body = functions[0][1]
    calls = list(CALL.finditer(body))
    expected = depth * points if depth else 2
    if len(calls) != expected or source.count("volatile uint8_t xrl_status = xrl_f") != expected + 1:
        raise ValueError("Unexpected number of throwing calls")
    labels = {m[1]: m.end() for m in re.finditer(r"^(bb\d+|xrl_rung\d+): ;", body, re.M)}
    previous, records = 0, []
    for index, call in enumerate(calls):
        callee, argument, _, error, success, failure = call.groups()
        if callee != functions[-1][0] or success == failure or success not in labels:
            raise ValueError(f"Invalid call or status branch at call {index + 1}")
        values = ARGUMENT.findall(body, previous, call.start())
        if len(values) != 1 or values[0][3] != argument or int(values[0][1]) != index + 1:
            raise ValueError(f"Unexpected argument at call {index + 1}")
        previous = call.end()
        path, clears = error_path(body, labels, failure, error)
        if clears != (index // points + 1 if depth else 0):
            raise ValueError(f"Unexpected cleanup count at call {index + 1}")
        records.append(dict(callee=callee, subtract=index + 1, success=success, failure=path, clears=clears))
    return records
