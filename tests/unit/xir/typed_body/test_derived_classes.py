"""Implicit derived construction must retain one definition-owned parent stage."""

import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "lib"))
from xraytest import proc


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    with TemporaryDirectory(prefix="xray-derived-") as directory:
        work = Path(directory)

        def invoke(argv, expected=None, denial=None):
            result = proc.run(argv, cwd=work, env=env, timeout=45)
            if denial is not None:
                if result.returncode == 1 and not result.timed_out and not result.stdout and denial in result.stderr:
                    return
            elif result.ok and not result.stderr and (expected is None or expected == result.stdout):
                return
            raise AssertionError((result.argv, result.returncode, result.timed_out,
                                  result.stdout, result.stderr, expected, denial))

        def exercise(source, expected=None, denial=None):
            executable = work / (source.stem + (".exe" if os.name == "nt" else ".bin"))
            invoke([cli, "check", source], b"", denial)
            invoke([cli, "run", source], expected, denial)
            invoke([cli, "build", "--native", source, "-o", executable], denial=denial)
            if denial is None:
                invoke([executable], expected)
            elif executable.exists():
                raise AssertionError(f"unexpected native artifact for {source}")

        oop = root / "tests/diff/cases/semantics/oop"
        for name in ("class_field_default_initializers", "class_synth_constructor_super",
                     "derived_constructor_branches", "derived_constructor_branching_arguments",
                     "derived_constructor_nested_code", "constructor_without_fields"):
            exercise(oop / f"{name}.xr", (oop / f"{name}.xr.expected").read_bytes())
        exercise(oop / "override_checked_valid.xr", b"auto-override-ok\n")

        # The original also uses a recursive Node layout. Its entire source
        # must pass type checking. Exercise the conversion independently on
        # both execution paths without relaxing any layout proof.
        invoke([cli, "check", oop / "optional_chain_class_field.xr"], b"")
        exercise(Path(__file__).with_name("nullable_ancestor.xr"),
                 b"3 1\n8 13 2\n3 3\n3 4\n3 5\n-1 5 3 6\n3 7\n3 17 8\n")
        hierarchy = (b'class Root{n:i64=1}\nclass Leaf extends Root{}\n'
                     b'class Peer{n:i64=1}\n')
        for name, expression in {
            "other": b'var bad:Root?=Peer()',
            "down": b'var bad:Leaf?=Root()',
            "nested": b'var bad:Root??=Leaf()',
            "wrapped": b'fn bad(x:Leaf?)->Root?{return x}',
            "numbers": b'var x:i8=3\nvar bad:i64?=x',
            "arrays": b'var list:Array<Leaf>=[Leaf()]\nvar bad:Array<Root>?=list',
        }.items():
            source = work / f"{name}.xr"
            source.write_bytes(hierarchy + expression + b'\n')
            exercise(source, denial=b'expression cannot satisfy its declared type')
        source = work / "moving.xr"
        source.write_bytes(hierarchy + b'fn wide(){var x=Leaf()\nx.n=7\nvar y:Root?=move x\nprint(y!.n)}\nwide()\n')
        exercise(source, b"7\n")
        source = work / "interface.xr"
        source.write_bytes(b'interface Marker{bit()->i64}\nclass Leaf implements Marker{bit()->i64{return 1}}\n'
                           b'var bad:Marker?=Leaf()\n')
        exercise(source, denial=b'name does not resolve to an admitted nominal type')

        # Two children must reuse the same stage and a fresh set of owned
        # fields per instance. The inherited Record has no implicit zero value.
        parent = work / "owner.xr"
        parent.write_bytes(b'export class Record{value:i64=42}\n'
                           b'export class Base{const rec:Record\n'
                           b' init(){print("begin");this.rec=Record()}}\n')
        chain = work / "chain.xr"
        chain.write_bytes(b'import {Base,Record} from "./owner"\n'
                          b'fn mark(name:string,value:i64)->i64{print(name);return value}\n'
                          b'class Leaf extends Mid{end:i64=mark("end",7)}\n'
                          b'class Also extends Mid{}\n'
                          b'class Mid extends Base{step:i64=mark("step",3)}\n'
                          b'fn run(){var leaf=Leaf()\n print(leaf.rec.value,leaf.step,leaf.end)\n'
                          b' leaf.rec.value=0\n var other=Also()\n print(other.rec.value,other.step)}\nrun()\n')
        exercise(chain, b"begin\nstep\nend\n42 3 7\nbegin\nstep\n42 3\n")

        parent.write_bytes(b'fn mark()->i64{print("parent");return 41}\n'
                           b'export class Base{const n:i64=mark()}\n')
        child = work / "child.xr"
        child.write_bytes(b'import {Base} from "./owner"\n'
                          b'class Mid extends Base{value:i64}\nclass Leaf extends Mid{init(){super()}}\n'
                          b'const result=Leaf()\nprint(result.n,result.value)\n')
        exercise(child, b"parent\n41 0\n")

        empty = work / "empty.xr"
        empty.write_bytes(b'class Base{}\nclass Empty extends Base{}\n'
                          b'const child=Empty()\nprint("empty")\n')
        exercise(empty, b"empty\n")

        refusals = {
            "final_base": (b'final class Base{}', b'parent requires a non-final'),
            "throwing": (b'enum Failure{Bad}\nclass Base{init() throws(Failure){throw Failure.Bad}}',
                         b'parent constructor has no owned field transaction'),
            "private": (b'class Base{private init(){}}', b'parent constructor is not publicly callable'),
            "argument": (b'class Base{init(n:i64){}}', b'requires a zero-parameter parent constructor'),
            "missing": (b'class Item{}\nclass Base{child:Item}', b'no available constructor'),
            "hidden": (b'class Base{private n:i64=2}', b'non-public inherited fields are not admitted'),
            "fallible": (b'enum Failure{Bad}\nfn fail() throws(Failure)->i64{throw Failure.Bad}\n'
                         b'class Base{n:i64=fail()}', b'field transaction requires non-throwing initialization'),
        }
        for name, (declarations, denial) in refusals.items():
            source = work / f"{name}.xr"
            source.write_bytes(declarations + b'\nclass Child extends Base{}\n')
            exercise(source, denial=denial)

        source = work / "fallible_child.xr"
        source.write_bytes(b'enum Failure{Bad}\nfn fail() throws(Failure)->i64{throw Failure.Bad}\n'
                           b'class Base{}\nclass Child extends Base{n:i64=fail()}\n')
        exercise(source, denial=b'field transaction requires non-throwing initialization')

        # Explicit constructors still need a first super() call.
        source = work / "missing_super.xr"
        source.write_bytes(b'class Base{}\nclass Child extends Base{init(){}}\n')
        exercise(source, denial=b'derived construction requires one initial super call')

        # A branch behind it keeps to the rules of any constructor.
        base = b'class Base{const n:i64\ninit(){this.n=1}}\n'
        for name, body, denial in (
                ("unset", b'if(k){this.m=2}', b'read requires storage initialized on every incoming path'),
                ("early", b'if(k){return}\nthis.m=2', b'read requires storage initialized on every incoming path'),
                ("twice", b'this.m=2\nif(k){this.n=3}', b'write may overwrite already initialized const storage')):
            source = work / f"branch_{name}.xr"
            source.write_bytes(base + b'class Child extends Base{m:i64\ninit(k:bool){super()\n' + body +
                               b'}}\nprint(Child(true).m)\n')
            exercise(source, denial=denial)

        # Code inside of the constructor runs behind the super call, and it
        # cannot hold on to an object that is not complete yet.
        for name, body, denial in (
                ("late", b'super()\ndefer{super()}', b'super requires the initial parent field transaction'),
                ("nested", b'super()\nconst f=fn(){super()}', b'super requires the initial parent field transaction'),
                ("deferred", b'defer{super()}', b'super must be the first derived constructor statement'),
                ("cleanup", b'super()\ndefer{print(this.m)}', b'constructor cleanup cannot capture unpublished this'),
                ("captured", b'super()\nconst f=fn()->i64{return this.m}',
                 b'captured declaration binding receive failed'),
                ("method", b'super()\nthis.m=this.two()', b'class this cannot escape before constructor completion'),
                ("unread", b'super()\nthis.k+=1', b'read requires storage initialized on every incoming path')):
            source = work / f"code_{name}.xr"
            source.write_bytes(base + b'class Child extends Base{k:i64\nm:i64=1\ninit(){' + body +
                               b'}\ntwo()->i64{return 2}}\nprint(Child().m)\n')
            exercise(source, denial=denial)


if __name__ == "__main__":
    main()
