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

        (work / "options.xr").write_bytes(b'export { Base64Options as Options, Base64Padding as Padding } from base64\n')
        entry = work / "options_only.xr"
        entry.write_bytes(b'import { Base64Options as Aliased } from base64\n'
                          b'import { Options as Alias, Padding } from "./options"\n'
                          b"var x=Alias{}\nx.padding=Padding.Forbidden\nvar y=Aliased{}\n"
                          b"print(x.padding==Padding.Required, y.padding==Padding.Required)\n")
        exercise(entry, b"false true\n")
        (work / "owner.xr").write_bytes(
            b"export struct Box { value:i64 init(v:i64){this.value=v} }\n"
            b"struct Private { value:i64 }\nexport struct Other { value:i64 }\n"
            b"export enum Marker { Some, Other }\n"
            b"export class Cell { value:i64 init(v:i64){this.value=v} "
            b"private hidden()->i64{return this.value} read()->i64{return this.hidden()} }\n"
            b"export fn secret()->i64{return 42}\n"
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

        # No direct dependency on owner.xr. Neither the original spelling
        # nor a different facade spelling may escape through bridge.xr.
        entry = work / "indirect.xr"
        entry.write_bytes(b'import { Second as Local } from "./bridge"\n'
                          b'import "./bridge" as api\n'
                          b'import { Tag, Ref, Surface } from "./facade"\n'
                          b"class Shape implements Surface { area()->i64{return 11} }\n"
                          b"fn read(v: Local)->i64{return v.value}\n"
                          b"print(read(api.Second(8)))\nprint(Ref(10).read())\n"
                          b"print(Tag.Some==Tag.Other)\nprint(Shape().area())\n")
        exercise(entry, b"8\n10\nfalse\n11\n")

        entry = work / "negative.xr"
        for source, declarations, diagnostic in (
            (b'import {Box} from "./bridge"\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import {Public} from "./bridge"\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import "./bridge" as f\nprint(f.secret())\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import {Other} from "./facade"\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import {Ref} from "./facade"\nprint(Ref(1).hidden())\n',
             b'export { Cell as Ref } from "./owner"\n', b"E0377: method 'hidden' is private: only 'Cell' itself can use it"),
            (direct + indirect, alias + alias, b"E0302: this name is declared twice"),
            (direct + indirect, alias + b"export struct Public { b:i64 }\n", b"E0302: this name is declared twice"),
            (direct + indirect + indirect, alias, b"E0302: this name is declared twice"),
            (direct + indirect, b'export { Private as Public } from "./owner"\n', b"E0503: only a type that the other module exports can be exported again, and `Private` is not one"),
            (direct + b'import {Other} from "./facade"\n', alias, b"E0503: the module exports nothing with the name"),
            (direct + indirect, b'export { Second as Public } from "./bridge"\n', b"E0504: circular dependency: "),
            (direct + indirect, alias + b"fn local()->i64{return Public(7).value}\n", b"E0351: there is no value with this name here"),
        ):
            facade.write_bytes(declarations)
            entry.write_bytes(source)
            exercise(entry, rejected=diagnostic)


if __name__ == "__main__":
    main()
