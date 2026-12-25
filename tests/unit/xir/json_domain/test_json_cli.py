"""Exact folded JSON static domain and authentic prelude shadowing.

No parse/codec API or physical JSON execution is qualified by these checks.
"""
from __future__ import annotations
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def check(binary: Path, path: Path, source: str, success: bool) -> bytes:
    path.write_text(source,encoding="utf-8")
    result=subprocess.run([str(binary),"check",str(path)],capture_output=True,timeout=30,
                          env={**os.environ,"NO_COLOR":"1"})
    assert result.returncode==(0 if success else 1),(source,result.returncode,result.stdout,result.stderr)
    if not success:assert b"error:" in result.stderr,(source,result.stderr)
    return result.stderr


def check_capabilities(binary: Path, work: Path) -> None:
    fixtures = Path(__file__).resolve().parent
    expected = b"17\n23\n" * 5 + b"9\n9\n17\n17\n17\n23\n" + b"17\n" * 4
    source = fixtures / "capabilities.xr"
    image = work / ("capabilities.exe" if os.name == "nt" else "capabilities")
    env = {**os.environ, "NO_COLOR": "1"}

    def run(*args: Path | str) -> subprocess.CompletedProcess[bytes]:
        return subprocess.run(args, cwd=work, env=env, capture_output=True, timeout=30)

    vm = run(binary, "run", source)
    built = run(binary, "build", "--native", source, "-o", image)
    assert built.returncode == 0 and not built.stderr and image.is_file(), built
    native = run(image)
    for result in (vm, native):
        assert (result.returncode, result.stdout, result.stderr) == (0, expected, b""), result

    def reject(source: Path) -> None:
        destination = work / "refused.exe"
        vm = run(binary, "run", source)
        native = run(binary, "build", "--native", source, "-o", destination)
        for result in (vm, native):
            assert result.returncode == 1 and not result.stdout, result
            assert b"E0358: this type argument does not satisfy the constraint of its parameter" in result.stderr, result
        assert vm.stderr == native.stderr and not destination.exists()

    reject(fixtures / "capabilities_reject.xr")
    encode_only = (
        ("", "rune"),
        ("", "(i64, string)"),
        ("type Wire = i64 | string\n", "Wire"),
    )
    for index, (declaration, subject) in enumerate(encode_only):
        source = work / f"encode-only-{index}.xr"
        source.write_text(
            declaration + "fn decode<T>() -> i64 where T: JSON.Decodable {return 23}\n"
            f"print(decode<{subject}>())\n", encoding="utf-8"
        )
        reject(source)

    source = work / "tuple-with-callback.xr"
    source.write_text(
        "fn encode<T>() -> i64 where T: JSON.Encodable {return 17}\n"
        "print(encode<(i64, fn(i64)->i64)>())\n", encoding="utf-8"
    )
    reject(source)

    forms = (
        ("fn callback(value:i64)->i64{return value}\n", "fn(i64)->i64"),
        ("struct HasCallback{f:fn(i64)->i64}\n", "HasCallback"),
        ("class Plain{}\n", "Plain"),
        ("import {File} from io\n", "File"),
        ("", "Map<i64, string>"),
        ("", "Set<i64>"),
    )
    for index, (declaration, subject) in enumerate(forms):
        for marker in ("Encodable", "Decodable"):
            program = (f"{declaration}fn require<T>() -> i64 where T: JSON.{marker} {{return 7}}\n"
                       f"print(require<{subject}>())\n")
            diagnostic = check(binary, work / f"{marker}-{index}.xr", program, False)
            assert b"E0358: this type argument does not satisfy the constraint of its parameter" in diagnostic, diagnostic

    for marker in ("Encodable", "Decodable"):
        closure = (
            "const answer = fn() -> i64 {return 11}\n"
            f"fn admit<T>(value:T) -> i64 where T: JSON.{marker} {{return 42}}\n"
            "print(admit<fn() -> i64>(answer))\n"
        )
        diagnostic = check(binary, work / f"closure-{marker}.xr", closure, False)
        assert b"E0358: this type argument does not satisfy the constraint of its parameter" in diagnostic, diagnostic

        declaration = f"fn admit<T>() -> i64 where T: JSON.{marker} {{return 1}}\n"
        forward = "fn unbounded<U>() -> i64 {return admit<U>()}\n"
        diagnostic = check(binary, work / f"unbounded-{marker}.xr", declaration + forward, False)
        assert b"E0358: this type argument does not satisfy the constraint of its parameter" in diagnostic, diagnostic

        shadow = f"fn aliased<JSON,T>() -> i64 where T: JSON.{marker} {{return 0}}\n"
        diagnostic = check(binary, work / f"shadow-{marker}.xr", shadow, False)
        assert b"type alias cannot be used as a namespace in a qualified type name" in diagnostic, diagnostic

    projections = (
        "struct Phantom<T>{value:i64}\n"
        "struct Pair<K:Hashable&Copyable,V:Copyable>{values:Map<K,Array<V?>>}\n"
        "fn decode<T>() -> i64 where T: JSON.Decodable {return 23}\n"
    )
    check(binary, work / "parameters.xr", projections +
          "print(decode<Phantom<fn()->i64>>())\nprint(decode<Pair<string,i64>>())\n", True)
    for index, subject in enumerate(("Pair<i64,i64>", "Pair<string,Set<i64>>")):
        diagnostic = check(binary, work / f"invalid-parameter-{index}.xr",
                           projections + f"print(decode<{subject}>())\n", False)
        assert b"E0358: this type argument does not satisfy the constraint of its parameter" in diagnostic, diagnostic


def main() -> int:
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary",type=Path,required=True)
    args=parser.parse_args();binary=args.binary.resolve(strict=True)
    positives=[
        'struct User{name:string;age:i64}\nvar user=User{name:"Alice",age:30}\n'
        'var data:JSON.Object={"name":"Alice","age":30}\ndata["traceId"]="req-1"\n',
        'var object:JSON.Object={}\nvar map:Map<string,JSON.Value>=object\nvar same:JSON.Object=map\n',
        'var value:JSON.Value=null\nvar absent:JSON.Value?=null\nvar some:JSON.Value?=value\n',
        'var values:Array<JSON.Value>=[null,true,1,1.5,"text"]\n',
        'const values:Array<JSON.Value>=[JSON.value("雪"),7]\nconst root=JSON.value(values)\n',
        'const object:Map<string,JSON.Value>={"snow":JSON.value("雪")}\nconst root=JSON.value(object)\n',
        'var path:JSON.Path=["user",0,"name"]\nvar same:Array<string|i64>=path\n',
        'class Map{}\nclass Array{}\nvar object:JSON.Object={"x":1}\nvar path:JSON.Path=["x",0]\n',
        'class JSON{}\nvar user:JSON=JSON()\n',
        'fn f(){var value:JSON.Value=null;type JSON=i64}\n',
        'fn unrelated<T>(){type JSON=i64}\nvar object:JSON.Object={"x":1}\n',
        'type Saved=JSON.Value\nfn f(){type JSON=i64;var value:Saved=null}\n',
    ]
    negatives=[
        'var value:JSON=null\n',
        'var value:JSON.Value=()\n',
        'var n:i8=1\nvar value:JSON.Value=n\n',
        'var n:f32=1.5\nvar value:JSON.Value=n\n',
        'var values:Array<JSON.Value>=[1]\nvar value:JSON.Value=values\n',
        'const value=JSON.value(Map<i64,JSON.Value>())\n',
        'var object:JSON.Object={}\nvar value:JSON.Value=object\n',
        'struct Item{x:i64}\nvar item=Item{x:1}\nvar value:JSON.Value=item\n',
        'class JSON{}\nvar value:JSON.Value=null\n',
        'const JSON=1\nvar value:JSON.Value=null\n',
        'type JSON=i64\nvar value:JSON.Value=null\n',
        'fn f<JSON>(value:JSON){var bad:JSON.Value=null}\n',
        'var value:JSON.Value=1\nvar n=value.x\n',
        'var value:JSON.Value=1\nvar n=value[0]\n',
        'var value:JSON.Value=1\nvar n=len(value)\n',
        'var path:JSON.Path=[true]\n',
        'var values={"name":"Alice","age":30}\n',
    ]
    with tempfile.TemporaryDirectory(prefix="xray-json-static-") as temporary:
        folder=Path(temporary)
        check_capabilities(binary, folder)
        for i,source in enumerate(positives):check(binary,folder/f"positive-{i}.xr",source,True)
        for i,source in enumerate(negatives):check(binary,folder/f"negative-{i}.xr",source,False)
        alias_refusals=[
            'fn f(){type JSON=i64;var value:JSON.Value=null}\n',
            'fn f(){type JSON=i64;var value:JSON.Value?=null}\n',
            'fn f(){type JSON=i64;var object:JSON.Object={"x":1}}\n',
            'fn f(){type JSON=i64;var path:JSON.Path=["x",0]}\n',
            'fn f<T>(){type JSON=i64;var object:JSON.Object={}}\n',
            'fn f(){{type JSON=i64};var value:JSON.Value=null}\n',
            'type JSON=i64\nvar value:JSON.Value=null\n',
            'type JSON=i64\nvar object:JSON.Object={}\n',
            'type JSON=i64\nvar path:JSON.Path=[]\n',
            'fn f<JSON>(){var value:JSON.Value=null}\n',
            'type Other=i64\nvar value:Other.Value=null\n',
        ]
        for i,source in enumerate(alias_refusals):
            diagnostic=check(binary,folder/f"alias-root-{i}.xr",source,False)
            assert b"type alias cannot be used as a namespace in a qualified type name" in diagnostic,diagnostic
        (folder/"library.xr").write_text('export struct Value{name:string}\n',encoding="utf-8")
        diagnostic=check(binary,folder/"import.xr",'import "./library" as JSON\nvar value:JSON.Value=null\n',False)
        assert b"E0352: `null` needs a place whose type can be null" in diagnostic,diagnostic
    print(f"Folded JSON: {len(positives)} static positives and {len(negatives)+len(alias_refusals)+1} refusals PASS; codec/runtime unaccepted")
    return 0


if __name__=="__main__":raise SystemExit(main())
