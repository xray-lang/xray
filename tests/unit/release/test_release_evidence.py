from __future__ import annotations

import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).parents[3] / "scripts" / "generate_release_evidence.py"


class ReleaseEvidenceContractTest(unittest.TestCase):
    def test_evidence_names_the_archive_and_every_installed_file(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            contents = {
                "bin/xray": b"xray",
                "lib/xray/stdlib/io/io.xr": b"library",
                "share/xray/install/install-marker.json": json.dumps({
                    "version": "1.2.3", "commit": "a" * 40, "target": "linux-x86_64"}).encode(),
            }
            for name, content in contents.items():
                path = work / "package" / name
                path.parent.mkdir(parents=True)
                path.write_bytes(content)
            artifact = work / "xray-linux-x64.tar.gz"
            artifact.write_bytes(b"the archive of a release")
            subprocess.run([sys.executable, str(SCRIPT), "--root", str(work / "package"), "--artifact", str(artifact),
                            "--output-prefix", str(work / "xray-linux-x64"), "--commit", "a" * 40, "--builder", "test",
                            "--created", "2026-07-24T00:00:00Z"], check=True)
            archive_digest = hashlib.sha256(artifact.read_bytes()).hexdigest()
            self.assertEqual((work / "xray-linux-x64.sha256").read_text(encoding="utf-8"),
                             f"{archive_digest}  {artifact.name}\n")
            provenance = json.loads((work / "xray-linux-x64.provenance.json").read_text(encoding="utf-8"))
            self.assertEqual(provenance["subject"], [{"name": artifact.name, "digest": {"sha256": archive_digest}}])
            inventory = json.loads((work / "xray-linux-x64.spdx.json").read_text(encoding="utf-8"))
            self.assertEqual(inventory["name"], "xray-1.2.3-linux-x86_64")
            self.assertEqual({entry["fileName"]: entry["checksums"][0]["checksumValue"] for entry in inventory["files"]},
                             {f"./{name}": hashlib.sha256(content).hexdigest() for name, content in contents.items()})


if __name__ == "__main__":
    unittest.main()
