"""Task373 fatal exits and Task362 returning failures. Each emitted program selects a single experiment by environment."""
from dataclasses import dataclass
from itertools import product


FAULTS = ("division", "bounds", "unwrap", "assert", "force", "allocation", "refcount", "cancel", "host_output", "error")
SITES = ("body", "defer", "deep", "task", "host_callback", "vm_native", "native_vm")
OWNERS = ("string", "array", "map", "class", "union", "task", "channel")


@dataclass(frozen=True)
class Cell:
    fault: str
    site: str
    owner: str

    @property
    def key(self):
        return ".".join((self.fault, self.site, self.owner))


def cells():
    return [Cell(*keys) for keys in product(FAULTS, SITES, OWNERS)]


@dataclass(frozen=True)
class Owner:
    helpers: str
    create: str
    read: str


RESOURCE = {
    "string": Owner("", 'const resource = "v=${n}"', "len(resource)"),
    "array": Owner("", "const resource = [n + 3, n + 1]", "resource[0]"),
    "map": Owner("", 'const resource = {"held": n + 3}', 'resource["held"]'),
    "class": Owner("""class Box {
    const value: i64
    init(n: i64) { this.value = n }
}
""", "const resource = Box(n + 3)", "resource.value"),
    "union": Owner("""enum Payload { Empty, Held { text: string } }
fn observe(item: Payload) -> i64 {
    match (item) {
        Payload.Empty => { return -1 },
        Payload.Held { text } => { return len(text) },
    }
}
""", 'const resource = Payload.Held { text: "v=${n}" }', "observe(resource)"),
    "task": Owner("fn value(n: i64) -> i64 { return n + 3 }\n", "const resource = go value(n)", "await resource"),
    "channel": Owner("", "const (tx, resource) = Channel<i64>(1)\n    tx.send(n + 3)", "resource.recvOr(-1)"),
}


SUPPORT = """enum Failure { Bad }
fn refusing(n: i64) throws(Failure) -> i64 {
    if (n == 0) { throw Failure.Bad }
    return n
}
fn maybe(n: i64) -> i64? {
    if (n == 0) { return null }
    return n
}
"""

FAULT = """if (kind == 1) { print(100 / n) }
    if (kind == 2) { const a = [41, 42]; print(a[2 + n]) }
    if (kind == 3) { print(maybe(n)!) }
    if (kind == 4) { assert(n != 0, "matrix assertion") }"""
FORCE = "if (kind == 5) { print(try! refusing(n)) }"


PHYSICAL = ("allocation", "refcount", "host_output")
INJECT = """if (kind == 6) { print("matrix:allocate"); const big = Array<i64>(2000, n); print(big[1]) }
    if (kind == 7) { const text = "owner-${n}"; print("matrix:retain"); const values = [text, text]; print(values[0]) }
    if (kind == 9) { print("matrix:write") }"""
FAMILIES = {"panic": FAULTS[:4], "force": ("force",), "cancel": ("cancel",), "physical": PHYSICAL, "error": ("error",)}


def native_source(site, family):
    return site == "vm_native" or (site in ("native_vm", "host_callback") and family == "cancel")


def resource_for(site, owner):
    if site == "host_callback" and owner == "task":
        # A main callback cannot drive the scheduler recursively. Observe
        # the Task without waiting. Either it is pending or its only legal
        # outcome is Success.
        return Owner(RESOURCE[owner].helpers + """fn inspect(job: Task<i64, Never>) -> i64 {
    var handle = job
    const observation = handle.poll()
    if (observation != null) { assert(observation!.ordinal == 0) }
    return 3
}
""", RESOURCE[owner].create, "inspect(resource)")
    if site == "host_callback" and owner == "channel":
        return Owner("", "const (tx, resource) = Channel<i64>(1)\n    assert(tx.trySend(n + 3) == SendResult.Sent)",
                     "match (resource.tryRecv()) { Recv.Value { value: v } => v, _ => -1 }")
    return RESOURCE[owner]


def program(site: str, owner: str, family: str) -> str:
    resource = resource_for(site, owner)
    imports = "import os\n"
    head = SUPPORT + resource.helpers
    fault = {"error": "", "panic": FAULT, "physical": INJECT, "force": FORCE, "cancel": (
        "var job = go blocked(kind)\n"
        "    if (kind == 8) { job.cancel() }\n"
        "    print(await job)")}[family]
    if family == "error":
        return error_program(site, resource)
    if family == "cancel" and native_source(site, family):
        imports += "import time\n"
        fault = "if (kind == 8) { time.sleep(1) }"
    elif native_source(site, family):
        head += "nosuspend fn query(kind: i64) { if (os.uptime() < 0) { print(kind) } }\n"
        fault = "query(kind)"
    elif family == "cancel":
        imports += "import time\n"
        head += """fn blocked(kind: i64) -> i64 {
    if (kind == 8) { time.sleep(86400000) }
    return kind
}
"""
    action = fault
    create = resource.create
    consume = f'print("alive", {resource.read})'
    wrapper = ""
    signature = "fn exercise(n: i64, kind: i64, twice: i64)"
    setup = ""
    finish = ""
    entry = "exercise(0, kind, twice)"
    arg = 'const kind = len((try! os.env("XR_MATRIX"))!)\n    const twice = len((try! os.env("XR_DOUBLE"))!)'
    if site == "defer":
        action = "if (n == 0) { defer {\n    " + fault + "\n    } }"
    elif site == "deep":
        head += """fn third(n: i64, kind: i64) {
    defer { print("third") }
    """ + fault + """
}
fn second(n: i64, kind: i64) {
    defer { print("second") }
    third(n, kind)
}
fn first(n: i64, kind: i64) {
    defer { print("first") }
    second(n, kind)
}
"""
        action = "first(n, kind)"
    elif site == "task":
        action = "Task.yieldNow()\n    " + fault
        entry = "const t = go exercise(0, kind, twice)\n        await t"
    elif site == "native_vm":
        imports += "import parallel\n"
        if family == "cancel":
            # Only the caller may suspend. The native callback selects the
            # cancellation site by returning its lane result to that caller.
            return f"""{imports}{head}nosuspend fn exercise(n: i64) -> i64 {{
    const kind = len((try! os.env("XR_MATRIX"))!)
    return n + kind
}}
fn visit() -> i64 {{
    const result = try! parallel.map(0..1, exercise, parallel.Options(2))
    return result[0]
}}
fn call(n: i64) {{
    {arg}
    {resource.create}
    defer {{ print("outer") }}
    defer {{ print("inner"); if (twice == 2) {{ print(42 / n) }} }}
    const outcome = visit()
    if (outcome == 8) {{ time.sleep(1) }}
    print("mapped", outcome)
    print("alive", {resource.read})
}}
print("entered")
call(0)
print("done")
"""
        signature = "nosuspend fn exercise(n: i64) -> i64"
        setup = arg + "\n    "
        arg = ""
        finish = "\n    return -1"
        # A nosuspend worker cannot create tasks or block on a channel.
        # Own the value in the suspended caller across the foreign call.
        create = consume = ""
        wrapper = f"""fn visit() {{
    const result = try! parallel.map(0..1, exercise, parallel.Options(2))
    print("mapped", result[0])
}}
fn call(n: i64) {{
    {resource.create}
    visit()
    print("alive", {resource.read})
}}
"""
        entry = "call(0)"
    elif site not in ("body", "host_callback", "vm_native"):
        raise ValueError(site)
    return f"""{imports}{head}{signature} {{
    {setup}{create}
    defer {{ print("outer") }}
    defer {{ print("inner"); if (twice == 2) {{ print(42 / n) }} }}
    {action}
    {consume}{finish}
}}
{wrapper}fn run() {{
    {arg}
    print("entered")
    {entry}
    print("done")
}}
run()
""".replace("\n    \n", "\n")


def error_program(site, resource):
    """Propagate an actual declared error through each available call boundary."""
    imports = "import os\n"
    head = SUPPORT + resource.helpers
    args = 'const kind = len((try! os.env("XR_MATRIX"))!)\n    const twice = len((try! os.env("XR_DOUBLE"))!)'
    fault = "if (kind == 10) { throw Failure.Bad }"
    if site == "vm_native":
        # os.uptime has a scalar ABI. Translate the injected host sentinel at
        # the typed wrapper, without manufacturing an error in the OS ABI.
        fault = "if (os.uptime() < 0) { throw Failure.Bad }"
    head += """nosuspend fn attempt(n: i64, kind: i64, twice: i64) throws(Failure) {
    defer { print("retire"); if (twice == 2) { print(42 / n) } }
    """ + fault + """
}
"""
    action = "attempt(n, kind, twice)"
    if site == "deep":
        for label in ("third", "second", "first"):
            head += f"""fn {label}(n: i64, kind: i64, twice: i64) throws(Failure) {{
    defer {{ print("{label}") }}
    {action}
}}
"""
            action = f"{label}(n, kind, twice)"
    catch = 'catch (e: Failure) { assert(e == Failure.Bad); print("caught") }'
    if site == "native_vm":
        # The lane signature is nosuspend and nonthrowing. Catch the real
        # throws call in the lane while its suspended caller owns the value.
        imports += "import parallel\n"
        return f"""{imports}{head}nosuspend fn lane(n: i64) -> i64 {{
    {args}
    defer {{ print("outer") }}
    defer {{ print("inner") }}
    try {{ {action} }} {catch}
    return -1
}}
fn call(n: i64) {{
    {resource.create}
    const result = try! parallel.map(0..1, lane, parallel.Options(2))
    print("mapped", result[0])
    print("alive", {resource.read})
}}
print("entered")
call(0)
print("done")
"""
    entry = "exercise(0, kind, twice)"
    if site == "task":
        action = "Task.yieldNow()\n    " + action
        entry = "const t = go exercise(0, kind, twice)\n        await t"
    if site == "defer":
        action = f"if (n == 0) {{ defer {{ try {{ {action} }} {catch} }} }}"
    return f"""{imports}{head}fn exercise(n: i64, kind: i64, twice: i64) throws(Failure) {{
    {resource.create}
    defer {{ print("outer") }}
    defer {{ print("inner") }}
    {action}
    print("alive", {resource.read})
}}
fn run() {{
    {args}
    print("entered")
    try {{
        {entry}
    }} {catch}
    print("done")
}}
run()
"""
