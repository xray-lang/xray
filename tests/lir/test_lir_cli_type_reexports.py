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

        exercise(root / "tests/fixtures/class_reexports/through_index.xr", b"meow\n")
        (work / "token.xr").write_bytes(
            b"class Token { value:i64 = 7 }\n"
            b"export open class Holder { private item:Token = Token() "
            b"read()->i64{return this.item.value} }\n")
        (work / "public.xr").write_bytes(b'export { Holder as Base } from "./token"\n')
        entry = work / "hidden_parent_field.xr"
        prefix = b'import { Base } from "./public"\nclass Child extends Base '
        entry.write_bytes(prefix + b"{}\nprint(Child().read())\n")
        exercise(entry, b"7\n")
        entry = work / "invalid_parent_field.xr"
        entry.write_bytes(prefix + b"{ readItem()->i64{return this.item.value} }\n")
        exercise(entry, rejected=b"E0377: field 'item' is private: only 'Holder' itself can use it")
        entry.write_bytes(prefix + b"{ own:Token = Token() }\n")
        exercise(entry, rejected=b"E0351: there is no type with this name here: `Token`")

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
            b"export open class Parent { private value:i64 init(v:i64){this.value=v} "
            b"protected read()->i64{return this.value} private hidden()->i64{return this.value} }\n"
            b"class Hidden {}\n"
            b"export fn secret()->i64{return 42}\n"
            b"export interface Drawable { area()->i64 }\n")
        (work / "bridge.xr").write_bytes(b'export { Public as Second } from "./facade"\n')
        facade = work / "facade.xr"
        alias = b'export { Box as Public } from "./owner"\n'
        facade.write_bytes(alias +
                           b'export { Cell as Ref, Marker as Tag, Drawable as Surface, Parent as Base } from "./owner"\n')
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

        (work / "parent.xr").write_bytes(b'export { Base as Animal } from "./facade"\n')
        entry = work / "child.xr"
        entry.write_bytes(b'import "./parent" as api\n'
                          b"class Child extends api.Animal {\n"
                          b"    init() { super(42) }\n"
                          b"    valueOf() -> i64 { return this.read() }\n"
                          b"}\nprint(Child().valueOf())\n")
        exercise(entry, b"42\n")

        (work / "far.xr").write_bytes(b"export open class Far { protected get()->i64{return 33} }\n")
        (work / "ancestor.xr").write_bytes(
            b'import {Far} from "./far"\n'
            b"export class Root { protected read(by:i64=42)->i64{return by} "
            b"peek()->i64{return 21} weight(by:i64=9)->i64{return by} "
            b"take<T>(x:move T)->T{return x} protected echo<T>(x:move T)->T{return x} }\n"
            b"export open class Branch extends Root { count(by:i64=7)->i64{return by} "
            b"other()->Other{return Other()} repeatValue<T>(x:move T)->T{return x} }\n"
            b"export open class Near extends Far {}\n"
            b"export open class Other { read()->i64{return 0} take<T>(x:move T)->T{return x} }\n")
        (work / "branch.xr").write_bytes(b'export { Branch as Base, Near } from "./ancestor"\n')
        entry = work / "public_default.xr"
        entry.write_bytes(b'import {Base} from "./branch"\nclass Leaf extends Base {}\nprint(Leaf().count())\n')
        exercise(entry, b"7\n")

        entry = work / "inherited.xr"
        entry.write_bytes(b'import {Base} from "./branch"\n'
                          b"class Leaf extends Base {\n"
                          b"    protected override read(by:i64)->i64 { return super.read(by) + 1 }\n"
                          b"    valueOf()->i64 { return this.read() }\n"
                          b"}\nconst x=Leaf()\nconst peek=x.peek\nprint(x.valueOf(), x.peek(), peek(), x.weight())\n")
        exercise(entry, b"43 21 21 9\n")

        entry = work / "direct_call.xr"
        entry.write_bytes(b'import {Base} from "./branch"\n'
                          b"class Leaf extends Base { valueOf()->i64{return this.take<i64>(this.echo<i64>(10))} }\n"
                          b"print(Base().take<i64>(11), Leaf().take<i64>(12), Leaf().valueOf(), "
                          b"Leaf().repeatValue<i64>(13))\n")
        exercise(entry, b"11 12 10 13\n")

        entry = work / "negative.xr"
        for source, declarations, diagnostic in (
            (b'import {Other} from "./branch"\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import {Root} from "./branch"\n', alias, b"E0503: the module exports nothing with the name"),
            (b'import {Base} from "./branch"\nprint(Base().other().read())\n',
             alias, b"method requires importing the module that declares its receiver type"),
            (b'import {Base} from "./branch"\nprint(Base().other().take<i64>(42))\n',
             alias, b"method requires importing the module that declares its receiver type"),
            (b'import {Base} from "./branch"\nprint(Base().echo<i64>(42))\n',
             alias, b"E0377: method 'echo' is protected"),
            (b'import {Near} from "./branch"\nclass Leaf extends Near { valueOf()->i64{return this.get()} }\n',
             alias, b"method requires importing the module that declares it"),
            (b'import {Base} from "./branch"\nprint(Base().read())\n', alias, b"E0377: method 'read' is protected"),
            (b'import {Ref as Base} from "./facade"\nclass Child extends Base { init(){super(1)} }\n',
             b'export { Cell as Ref } from "./owner"\n',
             b"E0350: class 'Cell' can only be extended in 'owner.xr'. To extend it here, declare it as 'export open class Cell'"),
            (b'import {Base} from "./facade"\nclass Child extends Base {}\n',
             b'export { Hidden as Base } from "./owner"\n',
             b"E0503: only a type that the other module exports can be exported again, and `Hidden` is not one"),
            (b'import {Base} from "./facade"\nclass Child extends Base { init(){super(1)} '
             b'bad()->i64{return this.hidden()} }\n', b'export { Parent as Base } from "./owner"\n',
             b"E0377: method 'hidden' is private: only 'Parent' itself can use it"),
            (b'import {Base} from "./facade"\nprint(Base(1).read())\n',
             b'export { Parent as Base } from "./owner"\n', b"E0377: method 'read' is protected"),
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
