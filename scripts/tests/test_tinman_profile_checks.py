"""Tests for the profile checks Tinman adds to scripts/orca_profile_tool.py."""

import contextlib
import io
import os
import unittest

from tests.test_profile_tool import REAL_PROFILES, TreeCase, apt


class TestTinmanProfileChecks(TreeCase):
    def errors(self, check):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            errors = check(self.t.profiles)
        return errors, buf.getvalue()

    def test_a_clean_tree_reports_nothing(self):
        self.t.write("V", "filament/A.json", {
            "type": "filament", "name": "A", "instantiation": "true",
            "default_filament_colour": [""], "renamed_from": "Old A"})
        self.assertEqual(self.errors(apt.check_profile_artifacts)[0], 0)
        self.assertEqual(self.errors(apt.check_disallowed_keys_and_renames)[0], 0)

    def test_backup_and_scratch_files_are_errors(self):
        self.t.write("V", "filament/A.json", {"type": "filament", "name": "A"})
        for name in ("A.json.bak", "A.json~", ".DS_Store", "._A.json"):
            self.t.write_raw("V", "filament/" + name, b"{}")
        errors, out = self.errors(apt.check_profile_artifacts)
        self.assertEqual(errors, 4, out)
        self.assertIn("V/filament/A.json.bak", out)

    def test_a_filament_preset_may_not_carry_filament_colour(self):
        self.t.write("V", "filament/A.json", {
            "type": "filament", "name": "A", "filament_colour": ["#FFFFFF"]})
        errors, out = self.errors(apt.check_disallowed_keys_and_renames)
        self.assertEqual(errors, 1, out)
        self.assertIn('disallowed filament key "filament_colour"', out)

    def test_a_renamed_from_alias_names_one_instantiated_preset(self):
        for name in ("A", "B"):
            self.t.write("V", f"filament/{name}.json", {
                "type": "filament", "name": name, "instantiation": "true",
                "renamed_from": "Old;Other " + name})
        # A base profile is not a migration target, so it does not collide.
        self.t.write("W", "filament/Base.json", {
            "type": "filament", "name": "Base", "renamed_from": "Old"})
        errors, out = self.errors(apt.check_disallowed_keys_and_renames)
        self.assertEqual(errors, 1, out)
        self.assertIn('renamed_from alias "Old" is claimed by 2', out)


class TestExcludeObject(unittest.TestCase):
    """A print can only drop a failed part if its file was sliced with exclude_object on,
    which nobody remembers until the part has failed. These printers can all skip parts,
    from Tinman's Device tab or their own screen, so their stock processes keep it on."""

    PRINTERS = {
        "Prusa": ("CORE One",),
        "Qidi": ("Qidi X-Plus 4",),
        "Ratrig": ("RatRig V-Core 4",),
        "Snapmaker": ("Snapmaker U1",),
        "Sovol": ("Sovol SV08",),
    }

    def test_stock_processes_name_their_objects(self):
        for vendor, printers in self.PRINTERS.items():
            processes = apt.load_vendor_configs(REAL_PROFILES, vendor)["process"]
            cache, seen = {}, set()
            for name, (rel, data) in processes.items():
                config = apt.compose_config(name, processes, {}, cache)
                used_by = config.get("compatible_printers", ([], ()))[0]
                matches = {p for p in printers if any(p in printer for printer in used_by)}
                if data.get("instantiation") != "true" or not matches:
                    continue
                seen |= matches
                with self.subTest(process=rel):
                    self.assertEqual(config.get("exclude_object", ("unset",))[0], "1")
            self.assertEqual(seen, set(printers), vendor)


if __name__ == "__main__":
    unittest.main()
