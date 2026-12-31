"""Copy JSON values with every allocation failing once, and read what the program reports."""
import json
import re
import subprocess
import sys

result = subprocess.run([sys.argv[1]], capture_output=True, text=True, encoding="utf-8", errors="strict", timeout=60)
assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
rows = [json.loads(line) for line in result.stdout.splitlines() if line.startswith("{")]
assert [row["case"] for row in rows] == list(range(8)), rows
for row in rows:
    assert row["sites"] > 0 and row["producer_dead"] and not row["physical_live"] and not row["physical_bytes"], row
match = re.search(r"Clone cases8 FI_checked=(\d+) parser_depth=256 physical0/0 PASS", result.stdout)
assert match and int(match[1]) == sum(row["sites"] for row in rows), result.stdout
