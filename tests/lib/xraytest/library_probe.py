"""A program that is a part of a library module, to use names that the module keeps to itself."""
import re
import shutil
from pathlib import Path


class LibraryProbe:
    """A copy of the library in DIRECTORY, where PROGRAM stands behind the text of MODULE.

    The program says what it checks in an exported function `probe`, which `script`
    calls, on the main thread if it is a `main fn`. `environment` selects the copy.
    """

    def __init__(self, directory: Path, library: Path, module: str, program: Path):
        copy = directory / "stdlib"
        shutil.copytree(library, copy)
        self.program, self.module = program, copy / module / f"{module}.xr"
        text = self.module.read_bytes() + b"\n"
        self.lines = text.count(b"\n")
        self.module.write_bytes(text + program.read_bytes())
        self.script = directory / program.name
        mark = "@entry(main)\n" if b"export main fn probe(" in program.read_bytes() else ""
        self.script.write_bytes(f"{mark}import {{ probe }} from {module}\nprobe()\n".encode())
        self.environment = {"XRAY_STDLIB_PATH": str(copy)}

    def own_places(self, errors: bytes) -> bytes:
        """Name each place in the program's part by the file and the line of the program."""
        def line(text: bytes) -> bytes:
            return b"%d" % (int(text) - self.lines)

        def place(match: re.Match) -> bytes:
            if int(match[1]) <= self.lines:
                return match[0]
            end = b"-" + line(match[3]) + match[4] if match[3] else b""
            return str(self.program).encode("utf-8") + b":" + line(match[1]) + match[2] + end

        module = re.escape(str(self.module).encode("utf-8"))
        return re.sub(module + rb":(\d+)(:\d+)(?:-(\d+)(:\d+))?", place, errors)
