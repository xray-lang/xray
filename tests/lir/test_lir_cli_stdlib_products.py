"""Run unmodified examples of public standard library modules on both products."""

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
    cases = root / "tests/diff/cases/semantics/stdlib"
    # None requires the original .xr.expected oracle to be present.
    expected = {
        "record_arrays": {
            "cluster_typed_control_surface": b"true\n",
            "cluster_record_snapshot": None,
        },
        "sync": {
            "sync_cache_padded": b"42\nhot\n",
            "sync_fence_alias": b"1\nnamespace-ok\nnamed-ok\n42\nok\n",
            "sync_result_group_partial_batch": None,
        },
        "parallel": {
            "parallel_for_each_vm_batch": b"1000\n",
            "parallel_map_vm_batch": b"256\n1\n128\n256\n6\n6\n16\n",
            "parallel_reduce_vm_batch": b"500500\n32\n",
        },
        "sys": {
            "sys_condvar_direct": b"false\ntrue\n",
            "sys_mutex_direct": b"true\ntrue\ntrue\n",
            "sys_once_direct": b"1\n",
            "sys_rwlock_direct": b"true\ntrue\n",
        },
        "embedded_formats": {
            "encoding_hex_encode": None,
            "toml_value_tree_direct": None,
            "url_decode_invalid_utf8": None,
            "url_parse_reference_forms": None,
            "url_resolve_rfc_examples": None,
            "xml_markup_positions": None,
        },
        "portable": {
            "compress_gzip_members": None,
            "compress_output_limit": None,
            "csv_quoted_empty_field": None,
            "http_cookie_pure_direct": (
                b"session\nabc123\nexample.com\n/account\ntrue\ntrue\nsession=abc123\n"
                b"true\ntrue\nNone\ntrue\ntrue\ntrue\ntrue\n2\nsession=abc123\nnull\n"
                b"false\ndomain=d\nnull\n3\nsession=def\n3\n4\n3\n0\n"
            ),
            "http_redirect_status_direct": b"false\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\n",
            "mem_fence_shared_core": b"7\n42\n41\nfenced\n",
            "parallel_default_options": None,
            "simd_top_level_shared_vectors": b"OK simd top-level shared vectors\n",
            "ws_close_code_fastpath_direct": b"false\ntrue\nfalse\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\n",
            "ws_connect_options_type_surface": None,
            "ws_registered_close_payload": None,
        },
        "temp": {
            "http_formdata_pure_direct": b"true\n" * 10 + b"false\n0\ntrue\n4\nfalse\n0\n",
            "io_path_result_shared_core": (b"true\nnot found\nnot found\nread: not a symbolic link\n" +
                                           b"true\n" * 6),
        },
    }[sys.argv[3]]
    with TemporaryDirectory(prefix="xray-stdlib-products-") as directory:
        work = Path(directory)
        empty = work / "empty" if sys.argv[3] == "embedded_formats" else None
        if empty is not None:
            # Resolve the complete import graph from this binary's embedded sources.
            empty.mkdir()
            env["XRAY_STDLIB_PATH"] = str(empty)
        if sys.argv[3] == "temp":
            # Multipart creates upload fixtures in a temporary directory.
            env["TMPDIR"] = directory

        def run(command):
            result = proc.run(command, cwd=work, env=env, timeout=30)
            if empty is not None and any(empty.iterdir()):
                raise AssertionError(f"Standard library root populated by {command}")
            return result

        for name, stdout in expected.items():
            source = cases / (name + ".xr")
            if stdout is None:
                stdout = source.with_suffix(".xr.expected").read_bytes()
                if not stdout:
                    raise AssertionError(f"Empty stdout oracle for {source}")
            native = work / (name + (".exe" if os.name == "nt" else ""))
            build = run([cli, "build", "--native", source, "-o", native])
            if not build.ok or not native.is_file():
                raise AssertionError((name, build.returncode, build.timed_out, build.stdout, build.stderr))
            for command in ([cli, "run", source], [native]):
                result = run(command)
                if not result.ok or result.stdout != stdout or result.stderr:
                    raise AssertionError((result.argv, result.returncode, result.timed_out,
                                          result.stdout, result.stderr, stdout))


if __name__ == "__main__":
    main()
