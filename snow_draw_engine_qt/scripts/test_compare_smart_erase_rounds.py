#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

from contextlib import redirect_stdout
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import compare_smart_erase_rounds


class SmartEraseComparisonTests(unittest.TestCase):
    def test_compares_full_composite(self):
        for candidate_composite, expected_exit_status in ((b"original", 0), (b"changed", 1)):
            with self.subTest(candidate_composite=candidate_composite):
                with tempfile.TemporaryDirectory() as directory:
                    arguments = ["compare_smart_erase_rounds.py", "before", "--candidate",
                                 "candidate", "--output", directory, "--repetitions", "1",
                                 "texture"]

                    def sample(binary, scenario, options, output):
                        output.mkdir()
                        composite = candidate_composite if binary == Path("candidate") else b"original"
                        (output / f"{scenario}-result.png").write_bytes(composite)
                        (output / f"{scenario}.png").write_bytes(b"same preview")
                        return [{"checksum": "same patch"}], {"p50_ms": 1.0}

                    with (patch("sys.argv", arguments),
                          patch.object(compare_smart_erase_rounds, "sample", side_effect=sample),
                          redirect_stdout(io.StringIO())):
                        self.assertEqual(compare_smart_erase_rounds.main(), expected_exit_status)


if __name__ == "__main__":
    unittest.main()
