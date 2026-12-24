"""A program that runs `probe`, a function that a test adds to a library module."""
from pathlib import Path


def library_probe(directory: Path, name: str, library: bytes, probe: bytes) -> Path:
    """Write LIBRARY with PROBE behind it, and next to it the script that calls `probe`.

    The names that the library keeps to itself are in reach of PROBE, which is
    part of the module and says what it checks in an exported function `probe`.
    """
    (directory / f"{name}_library.xr").write_bytes(library + b"\n" + probe)
    script = directory / f"{name}.xr"
    script.write_bytes(f'import {{ probe }} from "./{name}_library"\nprobe()\n'.encode())
    return script
