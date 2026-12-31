"""Decode JSON with every allocation failing once, and read what the program reports."""
import json
import subprocess
import sys

result = subprocess.run([sys.argv[1]], capture_output=True, text=True, encoding="utf-8", errors="strict", timeout=60)
assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
rows = [json.loads(line) for line in result.stdout.splitlines() if line.startswith("{")]
assert [row["case"] for row in rows] == list(range(11)), rows
for row in rows:
    assert row["sites"] > 0 and row["checked"] == row["sites"] and row["producer_dead"] and row["physical0_0"], row
for expected in ("Decode invalid=74 grammar23 control32 UTF8_value_and_key18 depth1 physical0/0",
                 "Decode bad_arguments=4 untouched_output=1 allocation0"):
    assert expected in result.stdout, result.stdout
