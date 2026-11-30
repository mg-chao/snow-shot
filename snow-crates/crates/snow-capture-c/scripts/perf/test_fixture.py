"""Offscreen tests for the screenshot fixture's startup signal."""

import json
import pathlib
import tempfile
import unittest
from unittest.mock import patch

from fixture import publish_ready_file


class FixtureReadinessTests(unittest.TestCase):
    def test_fixture_is_hidden_until_its_json_is_complete(self):
        with tempfile.TemporaryDirectory() as directory:
            ready = pathlib.Path(directory) / "trial.fixture.json"
            details = {"handle": 42, "width": 1188, "height": 672}
            dump = json.dump

            def inspect_partial_write(payload, output):
                output.write(" ")
                output.flush()
                self.assertFalse(ready.exists())
                dump(payload, output)

            with patch("fixture.json.dump", side_effect=inspect_partial_write) as write:
                publish_ready_file(ready, details)

            write.assert_called_once()
            self.assertEqual(json.loads(ready.read_text(encoding="utf-8")), details)
            self.assertEqual(list(ready.parent.iterdir()), [ready])

    def test_failed_write_does_not_publish_a_ready_file(self):
        with tempfile.TemporaryDirectory() as directory:
            ready = pathlib.Path(directory) / "trial.fixture.json"
            with self.assertRaises(TypeError):
                publish_ready_file(ready, {"handle": object()})

            self.assertEqual(list(ready.parent.iterdir()), [])
