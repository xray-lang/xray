#!/usr/bin/env bash
# The product and the measuring tools are separate read-only checkouts.
set -euo pipefail
[[ $# == 2 && $1 =~ ^[0-9a-f]{40}$ && $2 =~ ^[0-9a-f]{40}$ ]]
[[ $EUID != 0 && ! -w /xray && ! -w /tools && -w /results && -w /tmp ]]
[[ -x /xray/build/xray && -x /xray/build/tests/lir/lir_test_suite_vm ]]
[[ -s /xray/build/src/runtime/native/libxray_native_runtime.a && -x /usr/bin/clang-18 ]]
test "$(git -C /xray rev-parse HEAD)" = "$1"
test "$(git -C /tools rev-parse HEAD)" = "$2"

python3 -B - "$1" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, "/tools/scripts")
from acceptance_corpus import encoded, product
from acceptance_usage import check_limits

check_limits()
cli = product(Path("/xray"), Path("/xray/build/xray"))
identity = cli["identity"]
if identity["commit"] != sys.argv[1] or identity["buildProfile"] != "Release":
    raise SystemExit("wrong product revision or build profile")
Path("/results/compiler.json").write_bytes(encoded(cli))
PY

# The logs of a passing smoke run are part of the uploaded evidence.
export XRAY_TEST_KEEP_OUTPUT=1
python3 -B /tools/tests/smoke/run_smoke.py --root /xray --binary /xray/build/xray \
  --suite-vm /xray/build/tests/lir/lir_test_suite_vm --compiler /usr/bin/clang-18 \
  --kind gnu --include /xray/include --library /xray/build/src/runtime/native/libxray_native_runtime.a \
  --timeout 30 --output /results/smoke
status=0
# Keep each side's measured compiler alone in its container under the same timeout.
python3 -B /tools/scripts/acceptance_corpus.py measure \
  --root /xray --xray /xray/build/xray --smoke-report /results/smoke/results.json \
  --output /results/report --jobs 1 --scratch /tmp || status=$?
# A complete observation can contain pre-existing regression failures.
# Never treat an abnormal exit or a progress journal as a complete report.
if (( status > 1 )); then
  exit "$status"
fi
python3 -B - "$status" <<'PY'
import json
from pathlib import Path
import sys

output = Path("/results")
report = json.loads((output / "report/report.json").read_bytes())
compiler = json.loads((output / "compiler.json").read_bytes())
if report["compiler"] != compiler or report["regression"]["gate"] != int(sys.argv[1]):
    raise SystemExit("measurement does not match the product or its regression exit")
PY
printf '%s\n' "$status" > /results/regression-exit.txt

python3 -B /tools/scripts/check_generated_c_size.py measure \
  --root /xray --xray /xray/build/xray --jobs 1 --output /results/generated-c
