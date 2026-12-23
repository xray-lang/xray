"""Real Source/native builds must respect a private persisted selection."""
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile

exe, compiler, parent = map(Path, sys.argv[1:4])
host = sys.argv[4]
assert exe.is_file() and compiler.is_absolute() and compiler.is_file(), sys.argv
parent = parent.resolve()
windows = os.name == "nt"
provider, foreign = ("msvc", "gcc") if windows else ("host", "msvc")
other = "aarch64-linux-gnu" if windows else "aarch64-windows-msvc"
parent.mkdir(parents=True, exist_ok=True)
records = []
with tempfile.TemporaryDirectory(prefix="selection-中-", dir=parent) as directory:
    root = Path(directory)
    variable, product = ("LOCALAPPDATA", "Xray") if windows else ("XDG_CONFIG_HOME", "xray")
    environment = dict(os.environ, **{variable: str(root / "用户配置")})
    config = Path(environment[variable]) / product / "toolchains.toml"
    config.parent.mkdir(parents=True)
    source = root / "main.xr"
    source.write_text("print(42)\n", encoding="utf-8")

    def run(name, text, expected, diagnostic=None, options=()):
        if text is None:
            config.unlink(missing_ok=True)
        else:
            config.write_text(text, encoding="utf-8", newline="\n")
        output = root / f"{name}.exe"
        if expected:
            output.write_bytes(b"preserved original output")
        command = [str(exe), "build", str(source), "-o", str(output), *options]
        result = subprocess.run(command, env=environment, capture_output=True, timeout=90)
        records.append({"case": name, "argv": command, "exit": result.returncode,
                        "stdout": result.stdout.decode("utf-8", errors="replace"),
                        "stderr": result.stderr.decode("utf-8", errors="replace")})
        assert result.returncode == expected, records[-1]
        if diagnostic:
            assert diagnostic.encode() in result.stderr, records[-1]
        if expected == 0 and "--verbose" in options:
            named = [line[11:] for line in records[-1]["stderr"].splitlines() if line.startswith("C compiler ")]
            assert len(named) == 1 and compiler.samefile(named[0]), records[-1]
        if expected:
            assert output.read_bytes() == b"preserved original output"
        else:
            observed = subprocess.run([str(output)], capture_output=True, timeout=10)
            assert (observed.returncode, observed.stdout, observed.stderr) == (0, b"42\n", b""), records[-1]
        if text is not None:
            assert config.read_text(encoding="utf-8") == text
        print(name, result.returncode, flush=True)

    run("missing-default", None, 0)
    run("valid-other-target-does-not-block-native", f'schema = 1\n[target."{other}"]\nprovider = "zig"\n', 0)
    run("host-triple-comes-first", 'schema = 1\n[native]\nprovider = "zig"\n'
        f'[target."{host}"]\nprovider = "{provider}"\ncompiler = {json.dumps(str(compiler))}\n', 0)
    run("unsupported-stored-provider", 'schema = 1\n[native]\nprovider = "zig"\n', 1,
        "Zig automatic native compilation is temporarily unavailable")
    run("foreign-stored-provider", f'schema = 1\n[native]\nprovider = "{foreign}"\n', 1,
        "is unavailable on this host")
    run("corrupt-preserved", 'schema = 1\n[native]\nprovider = 42\n', 1,
        "cannot resolve native compiler preferences")
    missing = root / "does-not-exist" / "cl.exe"
    stored = f'schema = 1\n[native]\nprovider = "{provider}"\ncompiler = '
    run("stored-path-is-used", stored + json.dumps(str(compiler)) + '\n', 0, options=("--verbose",))
    broken = stored + json.dumps(str(missing)) + '\n'
    run("explicit-stored-path-no-fallback", broken, 1, "host compiler discovery failed")
    run("caller-path-overrides-stored-path", broken, 0, options=("--native", "--cc", str(compiler), "--verbose"))
    run("retired-caller-provider-rejected", 'schema = 1\n[native]\nprovider = "zig"\n',
        2, "unknown option '--toolchain'", options=("--toolchain", "msvc", "--cc", str(compiler)))
    for name, stored_provider in (("unsupported", "zig"), ("foreign", foreign)):
        run(f"caller-path-replaces-{name}-stored-provider",
            f'schema = 1\n[native]\nprovider = "{stored_provider}"\n', 0,
            options=("--cc", str(compiler), "--verbose"))
output = parent / "records.json"
output.write_text(json.dumps(records, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
