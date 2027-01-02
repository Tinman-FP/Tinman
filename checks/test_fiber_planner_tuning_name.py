#!/usr/bin/env python3
"""The tuning name a fiber payload selects must not smuggle commands into G-code.

The name of the chosen material tuning is emitted into output comment lines
(``; fiber_material_tuning = ...``) and into the report metadata. The payload
it arrives in is JSON inside one config-line comment, which escapes newlines,
so a key like "CF\\nM118 X1" survives the round trip and the second line lands
in the sliced file as a real command. Selection itself works on the normalized
key, so the stored name can be made print-safe without changing which tuning
wins.

Needs shapely (the planner imports it), same as the planner itself:
    python3 checks/test_fiber_planner_tuning_name.py
"""

from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
import unittest


REPO_ROOT = Path(__file__).resolve().parents[1]
COPIES = {
    "resources": REPO_ROOT / "resources" / "orcaslicer_codex" / "fiber_planner" / "orcaslicer_codex_native_fiber_planner.py",
    "source-helpers": REPO_ROOT / "scripts" / "source-helpers" / "orcaslicer_codex_native_fiber_planner.py",
}


def load_copy(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(f"fiber_planner_{name}", path)
    if spec is None or spec.loader is None:
        raise SystemExit(f"unable to load planner copy {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


class TuningNameTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.planners = {name: load_copy(name, path) for name, path in COPIES.items()}

    def select(self, planner, key: str, comment_value: str):
        payload = {"material_tuning": {key: {"default": {"min_radius": 0.123}}}}
        comments = {"fiber_name": comment_value}
        return planner.selected_material_tuning(payload, comments, "default")

    def test_smuggled_command_line_is_not_kept_in_the_name(self):
        for name, planner in self.planners.items():
            with self.subTest(copy=name):
                tuning_name, tuning = self.select(planner, "CF\nM118 pwned", "CF M118 pwned")
                # The tuning still wins and its settings still apply.
                self.assertEqual(tuning.get("min_radius"), 0.123)
                # No line break or control character can reach the emitted comment.
                self.assertNotIn("\n", tuning_name)
                self.assertNotIn("\r", tuning_name)
                for ch in tuning_name:
                    self.assertFalse(ord(ch) < 32 or ord(ch) == 127, f"control character {ord(ch):#x} kept")

    def test_carriage_return_only_smuggling_is_caught(self):
        for name, planner in self.planners.items():
            with self.subTest(copy=name):
                tuning_name, tuning = self.select(planner, "CF\rM104 S500", "CF M104 S500")
                self.assertTrue(tuning)
                self.assertNotIn("\r", tuning_name)

    def test_ordinary_name_is_kept_as_is(self):
        for name, planner in self.planners.items():
            with self.subTest(copy=name):
                tuning_name, _ = self.select(planner, "PA-CF Black", "PA-CF Black")
                self.assertEqual(tuning_name, "PA-CF Black")

    def test_non_ascii_name_is_kept_as_is(self):
        # The sanitizer folds control characters, not printable non-ASCII text.
        for name, planner in self.planners.items():
            with self.subTest(copy=name):
                tuning_name, _ = self.select(planner, "碳纤维-CF6", "碳纤维-CF6")
                self.assertEqual(tuning_name, "碳纤维-CF6")


if __name__ == "__main__":
    unittest.main(verbosity=2)
