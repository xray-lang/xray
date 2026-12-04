"""Execute the authenticated leaf from a fresh MSVC artifact receipt."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess

from probe_native_package_msvc import bounded_read, inspect_pair, ProbeError


IMAGE_SHA = 'c18655fe492c1558223625f8a899fd3dbc00a1dbac815679f9e6481c43fdea94'
TEXT_SHA = '8a21b651ad363972d7d74157bf505f20e2123060e695ed4503987aa748fc3742'
IMAGE_BYTES, TEXT_RVA, TEXT_OFFSET, TEXT_BYTES = 2048, 0x1000, 1024, 35
NEGATIVE = {'unwind': 'image_unwind', 'relocation': 'image_relocations', 'import': 'image_imports',
            'entry': 'image_entry', 'forwarder': 'image_forwarder', 'directives': 'object_directives'}


def same_case(actual, recorded):
    return json.dumps(actual, sort_keys=True) == json.dumps(recorded, sort_keys=True)


def verified_inputs(root, *, require_preflight=False):
    receipt = json.loads(bounded_read(root / 'receipt.json'))
    if (receipt['status'], receipt['msvc_execution'], receipt['dll_execution'], receipt['identical_images']) != (
            'PASS', 'PASS', 'NOT_RUN', True):
        raise ProbeError('the execution requires a passing real MSVC artifact receipt')
    if require_preflight and receipt.get('coff_preflight') != {
            'leaf first': 'ACCEPTED', 'leaf second': 'ACCEPTED', 'directives': 'REFUSED'}:
        raise ProbeError('missing C prelink verification of the MSVC objects')
    cases = receipt['cases']
    for name in ('leaf first', 'leaf second'):
        image = root / name / 'package.dll'
        facts = inspect_pair(root / name / 'package.obj', image)
        expected = (IMAGE_SHA, TEXT_SHA, TEXT_RVA, 0, [])
        if (facts['image_sha256'], facts['object_code_sha256'], facts['export_rva'],
                facts['image_entry'], facts['rejections']) != expected or not same_case(facts, cases[name]):
            raise ProbeError(f'{name} differs from the verified MSVC fixture')
        payload = bounded_read(image)
        if (len(payload) != IMAGE_BYTES or
                sha256(payload[TEXT_OFFSET:TEXT_OFFSET + TEXT_BYTES]).hexdigest() != TEXT_SHA):
            raise ProbeError(f'{name} shifted the authenticated executable section')
    first = root / 'leaf first' / 'package.dll'
    second = root / 'leaf second' / 'package.dll'
    if bounded_read(first) != bounded_read(second):
        raise ProbeError('fresh MSVC builds did not reproduce exact bytes')
    negative_paths = {}
    for name, reason in NEGATIVE.items():
        obj = root / name / 'package.obj'
        image = None if name == 'directives' else root / name / 'package.dll'
        facts = inspect_pair(obj, image)
        if not same_case(facts, cases[name]) or reason not in facts['rejections']:
            raise ProbeError(f'{name} differs from its real MSVC rejection evidence')
        negative_paths[name] = (obj, image or first)
    return (first.with_suffix('.obj'), first), negative_paths


def run_proof(driver, artifacts, output):
    positive, refused = verified_inputs(artifacts, require_preflight=True)
    data = bytearray(bounded_read(positive[1]))
    data[TEXT_OFFSET] ^= 1
    modified = output / 'changed-text.dll'
    modified.write_bytes(data)
    refused['changed-text'] = (positive[0], modified)
    result = subprocess.run([str(driver), *map(str, positive),
                             *(str(path) for pair in refused.values() for path in pair)],
                            capture_output=True, timeout=30)
    (output / 'driver.log').write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise ProbeError(f'Windows execution proof returned {result.returncode}, see driver.log')
    expected = {'rejected_before_map': len(refused), 'code_bytes': TEXT_BYTES, 'mapped': 1, 'published_rx': 1,
                'typed_calls': 3, 'retired': 1, 'result': -42}
    if json.loads(result.stdout) != expected:
        raise ProbeError('unexpected Windows execution or lifetime evidence')
    return {'status': 'PASS', 'image_sha256': IMAGE_SHA, 'object_code_sha256': TEXT_SHA,
            'rejected_inputs': list(refused), 'execution': expected}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--driver', type=Path, required=True)
    parser.add_argument('--artifact-dir', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True)
    try:
        report = run_proof(args.driver.resolve(), args.artifact_dir.resolve(), args.output_dir.resolve())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError, ProbeError) as error:
        report = {'status': 'FAIL', 'error': str(error)}
    rendered = json.dumps(report, indent=2) + '\n'
    (args.output_dir / 'execution.json').write_text(rendered, encoding='utf-8')
    print(rendered, end='')
    return 0 if report['status'] == 'PASS' else 1


if __name__ == '__main__':
    raise SystemExit(main())
