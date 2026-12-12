"""Run the canonical private TCP accept and cancellation through both product CLIs."""
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

from test_lir_cli_net_connect import ipv6_loopback_available, proc, run_product
from test_lir_cli_net_tcp_read import confirm_binary


def check_connection_deadlines(xray, root, fixture, governed_module, workspace, env):
    shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    wrappers = shipped[shipped.index("export fn setReadDeadline"):shipped.index("export fn setAcceptDeadline")]
    directions = "".join(line + "\n" for line in shipped.splitlines() if line.startswith("const _DIRECTION_"))
    probe = fixture.with_name("connection_deadlines.xr").read_text(encoding="utf-8")
    governed_module.write_text(fixture.read_text(encoding="utf-8") + "\n" + directions + wrappers + probe,
                               encoding="utf-8", newline="\n")
    source = workspace / "deadline.xr"
    inputs = ["import net", 'net.deadlineExercise("127.0.0.1", 1)']
    expected = b"true\ntrue\ntrue\ntrue\ntrue\ntrue\n0\n"
    if ipv6_loopback_available():
        inputs.append('net.deadlineExercise("::1", 0)')
        expected += expected
    source.write_text("\n".join(inputs) + "\n", encoding="utf-8", newline="\n")
    register = run_product([xray, "run", source], workspace, env)
    executable = workspace / ("deadline.exe" if os.name == "nt" else "deadline")
    run_product([xray, "build", source, "-o", executable], workspace, env)
    native = run_product([executable], workspace, env)
    assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
    assert register.stdout == native.stdout == expected, (register.stdout, native.stdout)


def check_public_last_error(xray, root, fixture, governed_module, workspace, env):
    shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    codes = "".join(line + "\n" for line in shipped.splitlines() if line.startswith("const _CODE_"))
    definitions = (
        shipped[shipped.index("export enum NetError"):shipped.index("// Public socket identities")],
        shipped[shipped.index("fn _classify("):shipped.index("export final class IpAddress")],
        shipped[shipped.index("fn _orderResolvedAddresses("):shipped.index("export fn lookup(")],
        shipped[shipped.index("fn _dialTcp("):shipped.index("fn _dialTls(")],
        shipped[shipped.index("export fn lastError("):shipped.index("export fn lastErrno(")],
    )
    # Exercise the unmodified public implementation with the real accept provider.
    governed_module.write_text(fixture.read_text(encoding="utf-8") + codes + "".join(definitions) + """
export fn lastErrorExercise() {
    const listener = NetListener(__listenFd(0, 8, true)!)
    assert(lastError(listener) == null)
    assert(__setAcceptDeadline(listener, time.monotonic() + 40))
    assert(__accept(listener) == null)
    assert(lastError(listener)! == NetError.Timeout)
    assert(__setAcceptDeadline(listener, 0))
    // Resolving a hostname parks the caller before the connect result is returned.
    const client = try! _dialTcp("localhost", __listenerPort(listener), time.monotonic() + 5000)
    assert(lastError(client) == null)
    const accepted = __accept(listener)!
    assert(lastError(listener) == null)
    __closeConn(NetConn(accepted))
    __closeConn(client)
    assert(lastError(client)! == NetError.Closed)
    __closeListener(listener)
    assert(lastError(listener) == null)
    assert(__accept(listener) == null)
    assert(lastError(listener)! == NetError.Closed)
    print("portable Net errors match")
}
""", encoding="utf-8", newline="\n")
    source = workspace / "last_error.xr"
    source.write_text("import net\nnet.lastErrorExercise()\n", encoding="utf-8", newline="\n")
    executable = workspace / ("last_error.exe" if os.name == "nt" else "last_error")
    register = run_product([xray, "run", source], workspace, env)
    run_product([xray, "build", source, "-o", executable], workspace, env)
    confirm_binary(executable)
    native = run_product([executable], workspace, env)
    assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
    expected = b"portable Net errors match\n"
    assert register.stdout == native.stdout == expected, (register.stdout, native.stdout)
    print(register.stdout.decode("ascii"), end="", flush=True)


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    fixture = root / "tests/fixtures/lir_cli/net_accept/net.xr"
    with TemporaryDirectory(prefix="xray-net-accept-") as temp:
        workspace = Path(temp)
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        governed_module = stdlib / "net/net.xr"
        shutil.copyfile(fixture, governed_module)
        source = workspace / "main.xr"
        inputs = ['import net', 'net.exercise("127.0.0.1", 1)']
        expected = b"true\ntrue\ntrue\ntrue\ntrue\n0\ntrue\n3\ntrue\ntrue\n0\n"
        if ipv6_loopback_available():
            inputs.append('net.exercise("::1", 0)')
            expected += expected
        inputs.extend(["net.capturesExercise()", "net.cancelExercise()"])
        expected += b"37\n1\ntrue\n3\n1\n0\n"
        source.write_text("\n".join(inputs) + "\n", encoding="utf-8", newline="\n")
        # The single worker enters accept before the parent can act on the
        # published port. The native provider still runs on its own thread.
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), XRAY_WORKERS="1", NO_COLOR="1")
        register = run_product([xray, "run", source], workspace, env)
        executable = workspace / ("accept.exe" if os.name == "nt" else "accept")
        run_product([xray, "build", source, "-o", executable], workspace, env)
        with executable.open("rb") as stream:
            magic = stream.read(4)
        if os.name == "nt":
            assert magic.startswith(b"MZ"), magic
        elif sys.platform == "darwin":
            assert magic == b"\xcf\xfa\xed\xfe", magic
        else:
            assert magic == b"\x7fELF", magic
        native = run_product([executable], workspace, env)
        assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
        assert register.stdout == native.stdout == expected, (register.stdout, native.stdout)

        # A same-named wrapper with a writable field cannot authenticate the
        # listener. No product may execute the altered module.
        governed_module.write_text(fixture.read_text(encoding="utf-8").replace(
            "private const _storage: __NetListenerStorage", "private _storage: __NetListenerStorage"),
            encoding="utf-8", newline="\n")
        for command in ([xray, "run", source], [xray, "build", source, "-o", executable]):
            refused = proc.run(command, cwd=workspace, env=env, timeout=30)
            assert refused.returncode != 0 and not refused.timed_out, refused
            assert not refused.stdout and b"net native declaration differs from its contract" in refused.stderr, refused

        check_connection_deadlines(xray, root, fixture, governed_module, workspace, env)
        check_public_last_error(xray, root, fixture, governed_module, workspace, env)


if __name__ == "__main__":
    main()
