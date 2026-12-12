"""Check that a named type re-export preserves its owner and its visibility."""

import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    env.pop("XRAY_WORKERS", None)
    with TemporaryDirectory(prefix="xray-reexports-") as directory:
        work = Path(directory)

        def invoke(argv, *, expected=None, rejected=None):
            result = proc.run(argv, cwd=work, env=env, timeout=30)
            if rejected is not None:
                if result.returncode == 1 and not result.timed_out and not result.stdout and rejected in result.stderr:
                    return
            elif result.ok and not result.stderr and (expected is None or expected == result.stdout):
                return
            raise AssertionError((result.argv, result.returncode, result.timed_out,
                                  result.stdout, result.stderr, expected, rejected))

        def exercise(source, expected=None, rejected=None):
            native = work / (source.stem + (".exe" if os.name == "nt" else ""))
            invoke([cli, "check", source], expected=b"", rejected=rejected)
            invoke([cli, "run", source], expected=expected, rejected=rejected)
            invoke([cli, "build", "--native", source, "-o", native], rejected=rejected)
            if rejected is None:
                invoke([native], expected=expected)
            elif native.exists():
                raise AssertionError(f"unexpected artifact for {source}")

        exercise(root / "tests/diff/cases/semantics/stdlib/simd_intrinsic_identity_alias.xr",
                 b"OK simd intrinsic identity alias\n")
        (work / "owner.xr").write_bytes(
            b"export struct Box { value:i64 init(v:i64){this.value=v} }\n"
            b"struct Private { value:i64 }\nexport struct Other { value:i64 }\n"
            b"export enum Marker { Some, Other }\n"
            b"export class Cell { value:i64 init(v:i64){this.value=v} }\n"
            b"export interface Drawable { area()->i64 }\n")
        (work / "bridge.xr").write_bytes(b'export { Public as Second } from "./facade"\n')
        facade = work / "facade.xr"
        alias = b'export { Box as Public } from "./owner"\n'
        facade.write_bytes(alias +
                           b'export { Cell as Ref, Marker as Tag, Drawable as Surface } from "./owner"\n')
        direct = b'import {Box} from "./owner"\n'
        indirect = b'import {Public} from "./facade"\n'
        entry = work / "positive.xr"
        entry.write_bytes(direct + indirect +
                          b'import "./bridge" as chain\n'
                          b'import { Marker, Cell } from "./owner"\n'
                          b'import { Tag, Ref, Surface } from "./facade"\n'
                          b"class Tile implements Surface { area()->i64{return 11} }\n"
                          b"fn read(value: Box)->i64{return value.value}\n"
                          b"fn readCell(value: Cell)->i64{return value.value}\n"
                          b"fn matches(x: Marker)->bool{return x==Tag.Some}\n"
                          b"print(read(Public(7)))\nprint(read(chain.Second(9)))\n"
                          b"print(readCell(Ref(10)))\nprint(matches(Tag.Some))\nprint(Tile().area())\n")
        exercise(entry, b"7\n9\n10\ntrue\n11\n")

        entry = work / "negative.xr"
        for source, declarations, diagnostic in (
            (indirect, alias, b"direct dependency on the type owner"),
            (direct + indirect, alias + alias, b"duplicate declaration name"),
            (direct + indirect, alias + b"export struct Public { b:i64 }\n", b"duplicate declaration name"),
            (direct + indirect + indirect, alias, b"duplicate declaration name"),
            (direct + indirect, b'export { Private as Public } from "./owner"\n', b"exported nominal type"),
            (direct + b'import {Other} from "./facade"\n', alias, b"import requires an exported declaration"),
            (direct + indirect, b'export { Second as Public } from "./bridge"\n', b"module graph ordering failed"),
            (direct + indirect, alias + b"fn local()->i64{return Public(7).value}\n", b"name is not an initialized value"),
        ):
            facade.write_bytes(declarations)
            entry.write_bytes(source)
            exercise(entry, rejected=diagnostic)


if __name__ == "__main__":
    main()
