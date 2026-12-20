"""Verify immutable derivation evidence without substituting product inputs."""
from pathlib import Path, PurePosixPath
import hashlib
import json
import re

HERE = Path(__file__).resolve().parent
COHORT = '8bbf31427772e0a9245a5126144ce421cd6b8e86'


def resolve(root: Path, relative: str, expected_lf_sha256: str) -> Path:
    return _resolve(root, relative, expected_lf_sha256, model_sources=False)


def resolve_model_input(root: Path, relative: str, expected_lf_sha256: str) -> Path:
    """Read original derivation evidence for the historical models."""
    return _resolve(root, relative, expected_lf_sha256, model_sources=True)


def _resolve(root: Path, relative: str, expected_lf_sha256: str, *, model_sources: bool) -> Path:
    path = PurePosixPath(relative)
    if (not relative or '\\' in relative or ':' in relative or path.is_absolute()
            or '..' in path.parts or str(path) != relative):
        raise ValueError('Derivation input requires a canonical repository path')
    raw_manifest = (HERE / 'frozen_derivation_inputs.json').read_bytes()
    if hashlib.sha256(raw_manifest).hexdigest() != '40d6c1079be4ef109c9d702a98d40651c937ff891de52eb9be9f9ce5e4a88e61':
        raise ValueError('Frozen provenance manifest changed')
    manifest = json.loads(raw_manifest)
    if manifest.get('schema') != 1 or manifest.get('source_commit') != COHORT:
        raise ValueError('Derivation evidence lost its fixed source identity')
    entry = manifest['entries'].get(relative)
    source_fixture = relative.endswith('.xr') and relative.startswith((
        'tests/regression/11_coroutine/', 'tests/diff/cases/semantics/coro/',
        'tests/diff/cases/semantics/stdlib/', 'tests/unit/xir/legacy_consumers/fixtures/'))
    if entry is None or (source_fixture and not model_sources):
        return root / relative
    if (not (source_fixture or relative.startswith(('spec/', 'stdlib/', 'src/'))
             or (relative.startswith('tests/unit/xir/legacy_consumers/') and relative.endswith('.py'))
             or relative == 'tests/unit/xir/product_consumers/legacy_responsibilities.json')
            or not re.fullmatch('[0-9a-f]{64}', expected_lf_sha256)
            or entry['lf_sha256'] != expected_lf_sha256
            or entry['scope'] != 'DERIVATION_EVIDENCE_ONLY_NOT_CURRENT_PRODUCT_INPUT_OR_COMPLIANCE'):
        raise ValueError('Derivation evidence cannot change an independent input expectation')
    snapshot = HERE / entry['snapshot']
    if (snapshot.is_symlink() or (hasattr(snapshot, 'is_junction') and snapshot.is_junction())
            or not snapshot.resolve(strict=True).is_relative_to((HERE.resolve(strict=True) / 'frozen_derivation_inputs'))):
        raise ValueError('Derivation evidence escaped its owned data directory')
    raw = snapshot.read_bytes()
    if (hashlib.sha256(raw).hexdigest() != entry['raw_sha256']
            or hashlib.sha256(raw.replace(b'\r\n', b'\n')).hexdigest() != expected_lf_sha256):
        raise ValueError('Frozen derivation evidence changed')
    return snapshot
