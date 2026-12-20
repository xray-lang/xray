"""Select the registered product gates for the host that produced a receipt."""

import json


def gate_tests(content, system, machine, execution64):
    groups = json.loads(content)
    required = {"common", "execution64", "native", "temporary_directory_hosts", "windows"}
    if (not isinstance(groups, dict)
            or set(groups) not in (required, required | {"posix"})
            or any(not isinstance(group, list) for group in groups.values())):
        raise ValueError("Invalid current gate inventory")
    names = [name for group in groups.values() for name in group]
    if any(not isinstance(name, str) or not name for name in names) or len(names) != len(set(names)):
        raise ValueError("Invalid or duplicate current gate name")
    selected = list(groups["common"])
    x64 = machine in {"amd64", "x86_64"}
    native_posix = execution64 and system in {"linux", "macos"} and (x64 or machine in {"arm64", "aarch64"})
    if execution64:
        selected.extend(groups["execution64"])
        if (system == "windows" and x64) or native_posix:
            selected.extend(groups["native"])
    if system in {"macos", "windows"} or (system == "linux" and native_posix):
        selected.extend(groups["temporary_directory_hosts"])
    if system == "windows":
        selected.extend(groups["windows"])
    if system in {"linux", "macos"}:
        selected.extend(groups.get("posix", ()))
    return selected


def gate_shard(names, index, count, *, owners=()):
    """Return shard `index` (1-based) of `count`: every count-th gate in name order.

    The shards of one inventory are disjoint and together hold every gate once;
    the sanitizer jobs and the receipt check both derive them from here.
    """
    if not isinstance(count, int) or not isinstance(index, int) or not 1 <= index <= count:
        raise ValueError("Invalid current gate shard")
    # Keep ordinary gates on their existing shards. A test owning multiple
    # refusals still runs once, even when it was already in the inventory.
    extra = set(owners).difference(names)
    return sorted(names)[index - 1::count] + sorted(extra)[index - 1::count]
