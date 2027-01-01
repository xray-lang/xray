#!/usr/bin/env python3
"""ParamMode display coverage for generated tooling surfaces."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))

import gen_mcp_knowledge as mcp_knowledge  # noqa: E402


PARAM_MODE_SIGNATURE = "(view: Slice<u8>, sink: ref Array<u8>, job: move Buffer): i64"


class ParamModeToolingDisplayTest(unittest.TestCase):
    def test_mcp_knowledge_api_table_preserves_param_modes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-param-mode-tooling.") as tmp:
            inventory_path = Path(tmp) / "api_inventory.json"
            inventory_path.write_text(
                json.dumps(
                    {
                        "schema": 1,
                        "items": [
                            {
                                "category": "stdlib",
                                "namespace": "modes",
                                "name": "borrow",
                                "qualified": "modes.borrow",
                                "kind": "function",
                                "signature": PARAM_MODE_SIGNATURE,
                                "summary": "Read, mutate, and transfer values.",
                                "source": "stdlib/modes/modes.xr",
                                "line": 1,
                                "doc_surface": "stdlib",
                                "doc_module": "modes",
                            }
                        ],
                    },
                    indent=2,
                ),
                encoding="utf-8",
            )

            symbols = mcp_knowledge.load_api_inventory(inventory_path)["modes"]

        body = mcp_knowledge.render_stdlib_body(
            "modes",
            "Mode helpers.\n",
            symbols,
        )

        self.assertIn(
            f"| `modes.borrow` | `{PARAM_MODE_SIGNATURE}` | Read, mutate, and transfer values. |",
            body,
        )


if __name__ == "__main__":
    unittest.main()
