#!/usr/bin/env python3
"""Tests for scripts/prusa_yaml: the YAML reader, the PrusaSlicer 3.0 preset evaluator and the
generator of Tinman presets (stdlib unittest, no external deps).

The fixture in data/prusa_yaml/TestVendor is a made-up vendor in PrusaSlicer 3.0's format;
data/prusa_yaml/expected holds what the generator writes for it. After an intended change,
regenerate it with
  python3 scripts/prusa_yaml/prusa_yaml_to_tinman.py generate --bundle scripts/tests/data/prusa_yaml/TestVendor \
      --printer-config tc-2t --suffix "" --out scripts/tests/data/prusa_yaml/expected
and review the diff.

Run from the repo root:  python3 -m unittest discover -s scripts/tests -t scripts
"""

import contextlib
import io
import json
import os
import re
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO_ROOT, "scripts", "prusa_yaml"))

import mini_yaml  # noqa: E402
import prusa_presets as pp  # noqa: E402
import prusa_yaml_to_tinman as gen  # noqa: E402

FIXTURE = os.path.join(HERE, "data", "prusa_yaml", "TestVendor")
EXPECTED = os.path.join(HERE, "data", "prusa_yaml", "expected")
TINMAN = gen.TinmanKeys(REPO_ROOT)


class MiniYamlTest(unittest.TestCase):
    def test_subset(self):
        docs = mini_yaml.load_all(
            "# comment\n"
            "a: 1\n"
            "b: 0.30  # trailing comment\n"
            "c: '0x0'\n"
            "d: 0x10\n"
            "e:\n"
            "f: [16x16/QOI, 'x y', 2]\n"
            "g: {}\n"
            "h:\n"
            "- tool: '0.4HF'\n"
            "  n: true\n"
            "i: |-\n"
            "  line 1\n"
            "    indented\n"
            "j: \"tab\\tquote\\\"\"\n"
            "---\n"
            "k: |\n"
            "  kept\n")
        self.assertEqual(docs[0], {"a": 1, "b": 0.3, "c": "0x0", "d": 16, "e": None, "f": ["16x16/QOI", "x y", 2],
                                   "g": {}, "h": [{"tool": "0.4HF", "n": True}], "i": "line 1\n  indented",
                                   "j": 'tab\tquote"'})
        self.assertEqual(docs[1], {"k": "kept\n"})

    def test_unsupported_construct_names_file_and_line(self):
        with self.assertRaisesRegex(mini_yaml.YamlError, r"^x\.yaml:2: "):
            mini_yaml.load_all("a: 1\nb: &anchor 2\n", "x.yaml")


class ConditionTest(unittest.TestCase):
    V = {"printer.model": "COREONE_INDX", "tool.nozzle_diameter": 0.4, "tool.nozzle_high_flow": True,
         "feeder.single_mode": True, "printer.tool_count": 8.0}

    def check(self, text, expected):
        self.assertEqual(pp.Condition(text).evaluate(self.V), expected, text)

    def test_operators(self):
        self.check('printer.model == "COREONE_INDX" and tool.nozzle_diameter == 0.4', True)
        self.check("tool.nozzle_high_flow && !feeder.single_mode || printer.tool_count > 4", True)
        self.check("not (tool.nozzle_diameter >= 0.25 and tool.nozzle_diameter < 0.4)", True)
        self.check("printer.tool_count / 2 == 4", True)
        self.check('printer.model == 1', False)  # values of different types are never equal

    def test_regex_matches_the_whole_string(self):
        self.check("printer.model =~ /COREONE/", False)
        self.check("printer.model =~ /COREONE.*/", True)
        self.check("printer.model !~ /.*MMU.*/", True)

    def test_errors(self):
        for text in ("tool.nozzle_diameter and true", "unknown.var == 1", "max(1, 2) == 2", "(true"):
            with self.assertRaises(pp.PresetError, msg=text):
                pp.Condition(text).evaluate(self.V)

    def test_derive_name(self):
        self.assertEqual(pp.derive_name("Generic PLA @COREONEINDX HF0.4", "Generic PLA @COREONEINDX 0.4"),
                         "Generic PLA @COREONEINDX HF0.4@COREONEINDX 0.4")
        self.assertEqual(pp.short_name("0.20mm Balanced ★ @COREONEINDX 0.4HF"), "0.20mm Balanced ★")


class EvaluatorTest(unittest.TestCase):
    def test_fixture(self):
        res = pp.resolve(pp.Bundle(FIXTURE), "tc-2t")
        self.assertEqual(res["printer"]["name"], "Test Changer")
        self.assertEqual(res["printer"]["values"]["printer_model"], "TESTCHANGER2T")
        self.assertEqual([p["name"] for p in res["prints"]], ["0.15mm", "0.20mm"])
        self.assertEqual([[t["name"] for t in p["tool_prints"]] for p in res["prints"]],
                         [["0.15mm Fine @TC 0.4HF"], ["0.20mm Normal ★ @TC 0.4HF"]])
        # Test PETG is for 0.6 mm nozzles only; nil values stay None.
        (pla,) = res["filaments"]
        self.assertEqual(pla["name"], "Test PLA @TC HF")
        self.assertIsNone(pla["values"]["idle_temperature"])
        self.assertEqual(pla["values"]["retract_length"], 0.8)

    def test_unknown_printer_config(self):
        with self.assertRaisesRegex(pp.PresetError, "no printer_config 'c1lindx-4t'.*tc-2t"):
            pp.resolve(pp.Bundle(FIXTURE), "c1lindx-4t")

    def test_slicer_version_from_the_vendor_index(self):
        self.assertIsNone(pp.Bundle(FIXTURE).slicer_version)  # no TestVendor.idx
        index = ("# comment\n"
                 "min_slic3r_version = 3.0.0-alpha14\n"
                 "0.0.2 Newer\n"
                 "max_slic3r_version = 3.0.0-alpha13\n"
                 "min_slic3r_version = 2.9.0\n"
                 "0.0.1 The fixture's version\n"
                 "0.0.0 Older\n")
        with bundle_copy(index) as folder:
            self.assertEqual(pp.Bundle(folder).slicer_version, "2.9.0")
        with bundle_copy(index.replace("0.0.1 The", "0.0.3 Not the")) as folder:
            self.assertIsNone(pp.Bundle(folder).slicer_version)


@contextlib.contextmanager
def bundle_copy(index):
    """The fixture bundle in a temporary folder, with `index` as its TestVendor.idx."""
    with tempfile.TemporaryDirectory() as tmp:
        folder = os.path.join(tmp, "TestVendor")
        shutil.copytree(FIXTURE, folder)
        with open(folder + ".idx", "w", encoding="utf-8") as fh:
            fh.write(index)
        yield folder


class GenerateTest(unittest.TestCase):
    def test_fixture_matches_expected_json(self):
        with tempfile.TemporaryDirectory() as out:
            with contextlib.redirect_stdout(io.StringIO()):
                gen.main(["generate", "--bundle", FIXTURE, "--printer-config", "tc-2t", "--suffix", "",
                          "--out", out])
            for sub in ("machine", "process", "filament"):
                names = sorted(os.listdir(os.path.join(EXPECTED, sub)))
                self.assertEqual(sorted(os.listdir(os.path.join(out, sub))), names)
                for name in names:
                    with open(os.path.join(out, sub, name), encoding="utf-8") as a, \
                            open(os.path.join(EXPECTED, sub, name), encoding="utf-8") as b:
                        self.assertEqual(json.load(a), json.load(b), name)
            with open(os.path.join(out, "report.json"), encoding="utf-8") as a, \
                    open(os.path.join(EXPECTED, "report.json"), encoding="utf-8") as b:
                self.assertEqual(json.load(a), json.load(b))

    def test_percentage_widths_follow_the_prusaslicer_version(self):
        # The fixture's first_layer_extrusion_width is 125%; the first layer is 0.2 mm on a 0.4 mm nozzle.
        def first_layer_width(presets):
            (process,) = [p for p in presets if p["name"].startswith("0.20mm Normal")]
            return process["initial_layer_line_width"]

        presets, report = gen.generate(pp.Bundle(FIXTURE), "tc-2t", TINMAN)
        self.assertEqual((first_layer_width(presets), report["percent_widths_of"]), ("0.5", "nozzle diameter"))
        with bundle_copy("min_slic3r_version = 2.9.0\n0.0.1 Made for PrusaSlicer 2.9\n") as folder:
            presets, report = gen.generate(pp.Bundle(folder), "tc-2t", TINMAN)
        self.assertEqual((first_layer_width(presets), report["prusaslicer_version"], report["percent_widths_of"]),
                         ("0.25", "2.9.0", "layer height"))
        presets, _ = gen.generate(pp.Bundle(FIXTURE), "tc-2t", TINMAN, slicer_version="2.8.1")
        self.assertEqual(first_layer_width(presets), "0.25")

    def test_every_written_key_is_a_tinman_key(self):
        presets, _ = gen.generate(pp.Bundle(FIXTURE), "tc-2t", TINMAN)
        kinds = {"machine": "machine", "process": "process", "filament": "filament"}
        for p in presets:
            extra = set(p) - TINMAN.kinds[kinds[p["type"]]] - set(gen.ID_KEY.values()) - {
                "type", "name", "inherits", "from", "instantiation", "version"}
            self.assertEqual(extra, set(), p["name"])


class MappingTest(unittest.TestCase):
    CTX = {"nozzle_diameter": 0.4, "m572": False}

    def map(self, kind, values, ctx=None):
        return gen.map_preset(TINMAN, kind, values, ctx or self.CTX)

    def test_percentages_become_absolute(self):
        values = {"layer_height": 0.2, "first_layer_height": 0.3, "extrusion_width": "112.5%",
                  "first_layer_extrusion_width": "150%", "perimeter_speed": 120, "small_perimeter_speed": "25%",
                  "support_material_xy_spacing": "50%"}
        # PrusaSlicer 3.0: a width is a percentage of the nozzle diameter.
        out, _ = self.map("print", values)
        self.assertEqual(out["process"]["line_width"], 0.45)
        self.assertEqual(out["process"]["initial_layer_line_width"], 0.6)
        self.assertEqual(out["process"]["small_perimeter_speed"], 30)
        self.assertEqual(out["process"]["support_object_xy_distance"], 0.225)  # of the 1.125 x nozzle outer wall
        # PrusaSlicer 2.x: of the layer height, the first layer's for the first layer width.
        out, _ = self.map("print", dict(values, external_perimeter_extrusion_width="200%"),
                          dict(self.CTX, widths_of_nozzle=False))
        self.assertEqual(out["process"]["line_width"], 0.225)
        self.assertEqual(out["process"]["initial_layer_line_width"], 0.45)
        self.assertEqual(out["process"]["support_object_xy_distance"], 0.2)

    def test_widths_of_nozzle_from_3_0(self):
        for version, of_nozzle in (("3.0.0-alpha14", True), ("3.1.2", True), ("2.9.0", False), ("2.6.0-beta1", False),
                                   (None, True), ("", True)):
            self.assertEqual(gen.widths_of_nozzle(version), of_nozzle, version)

    def test_retraction_goes_to_the_machine_or_the_filament_override(self):
        out, _ = self.map("print", {"retract_length": 0.7, "retract_lift": 0.4, "travel_ramping_lift": 0})
        self.assertEqual(out["machine"], {"retraction_length": 0.7, "z_hop": 0.4, "z_hop_types": "Normal Lift"})
        out, _ = self.map("filament", {"retract_length": 0.8, "deretract_speed": None, "wipe": True})
        self.assertEqual(out["filament"], {"filament_retraction_length": 0.8, "filament_wipe": True})

    def test_pressure_advance(self):
        values = {"pressure_advance": "enabled", "pressure_advance_value": 0.04, "start_filament_gcode": "G4"}
        out, _ = self.map("filament", values)
        self.assertEqual(out["filament"], {"enable_pressure_advance": True, "pressure_advance": 0.04,
                                           "filament_start_gcode": "G4"})
        out, _ = self.map("filament", values, dict(self.CTX, m572=True))
        self.assertFalse(out["filament"]["enable_pressure_advance"])
        self.assertTrue(out["filament"]["filament_start_gcode"].endswith("; Pressure advance{endif}\nG4"))

    def test_unmapped_keys_are_listed(self):
        _, unmapped = self.map("print", {"max_print_speed": 200, "infill_extruder": 1, "seam_position": "rear"})
        self.assertEqual([k for k, _ in unmapped], ["infill_extruder", "max_print_speed"])
        _, unmapped = self.map("print", {"fill_pattern": "no-such-pattern"})
        self.assertIn("has no value 'no-such-pattern'", unmapped[0][1])

    def test_renames_agree_with_the_3mf_importer(self):
        """PRUSA3_RENAMED_KEYS in 3mf.cpp maps PrusaSlicer 3 object settings; the generator must agree."""
        with open(os.path.join(REPO_ROOT, "src", "libslic3r", "Format", "3mf.cpp"), encoding="utf-8") as fh:
            text = fh.read()
        if "PRUSA3_RENAMED_KEYS" not in text:
            self.skipTest("this Tinman has no PRUSA3_RENAMED_KEYS table")
        table = text[text.index("PRUSA3_RENAMED_KEYS"):]
        pairs = re.findall(r'\{\s*"(\w+)",\s*"(\w+)"\s*\}', table[:table.index("};")])
        self.assertTrue(pairs)
        grouped = {k for keys, _ in gen.GROUPS for k in keys}
        for prusa, tinman in pairs:
            if prusa in grouped:  # converted with other keys; the target must be among the group's outputs
                out, _ = self.map("print", {"support_material": "everywhere", "support_material_style": "grid"})
                self.assertIn(tinman, out["process"], prusa)
            else:
                self.assertEqual(gen.RENAMED.get(prusa, prusa), tinman, prusa)


class GcodeTest(unittest.TestCase):
    def translate(self, text, literals=None):
        return gen.translate_gcode(text, TINMAN, literals or {}, {"tool_init"})

    def test_placeholders_are_renamed_only_inside_expressions(self):
        text, unknown, _ = self.translate(
            '; temperature [temperature]\n{local t = temperature[next_extruder]}'
            '{if filament_type[0] =~ /.*temperature.*/ and "temperature" != ""}M104 S{t}{endif}'
            '{tool_init[retract_length[0] > 0 ? 1 : 0] = 1}')
        self.assertEqual(text, '; temperature [nozzle_temperature]\n{local t = nozzle_temperature[next_extruder]}'
                               '{if filament_type[0] =~ /.*temperature.*/ and "temperature" != ""}M104 S{t}{endif}'
                               '{tool_init[retraction_length[0] > 0 ? 1 : 0] = 1}')
        self.assertEqual(unknown, set())

    def test_tool_features_and_unknown_names(self):
        text, unknown, used = self.translate("{nozzle_high_flow[0] ? 1 : 0}{no_such_thing}", {"nozzle_high_flow": "true"})
        self.assertEqual(text, "{true ? 1 : 0}{no_such_thing}")
        self.assertEqual((unknown, used), ({"no_such_thing"}, {"nozzle_high_flow": "true"}))

    def test_is_nil_and_per_tool_values(self):
        # A filament override is nil in Tinman's filament_* key; idle_temperature is never nil, 0 is unset;
        # Tinman has one outer wall width, which can't be indexed.
        text, unknown, used = self.translate(
            "{if !is_nil(retract_length_toolchange[next_extruder])}{if is_nil(idle_temperature[0])}"
            "{external_perimeter_extrusion_width[1]}{endif}{endif}")
        self.assertEqual(text, "{if !is_nil(filament_retract_length_toolchange[next_extruder])}"
                               "{if (idle_temperature[0] == 0)}{outer_wall_line_width}{endif}{endif}")
        self.assertEqual(unknown, set())
        self.assertEqual(sorted(used), ["external_perimeter_extrusion_width[]", "is_nil(idle_temperature)",
                                        "is_nil(retract_length_toolchange)"])


class CompareTest(unittest.TestCase):
    def test_rows(self):
        presets, _ = gen.generate(pp.Bundle(FIXTURE), "tc-2t", TINMAN, suffix=" - gen")
        generated = {(p["type"], p["name"]): p for p in presets}
        machine = dict(next(p for p in presets if p["type"] == "machine"), name="Bundled 2T")
        machine.pop("retraction_speed")
        bundled = {
            ("machine", "base"): {"type": "machine", "name": "base", "retraction_speed": ["40", "40"]},
            ("machine", "Bundled 2T"): dict(machine, inherits="base"),
            ("filament", "Test PLA @Bundled"): {"type": "filament", "name": "Test PLA @Bundled",
                                                "compatible_printers": ["Bundled 2T"], "nozzle_temperature": ["205"]},
        }
        rows = gen.compare(generated, bundled, "Bundled 2T", TINMAN.defaults, "Test Changer 2T HF 0.4 nozzle - gen")
        self.assertIn(("Bundled 2T", "retraction_speed", "45", "40"), rows)
        self.assertIn(("Test PLA @Bundled", "nozzle_temperature", "210", "205"), rows)
        self.assertIn(("0.20mm Normal @Test Changer 2T HF 0.4 - gen", "(preset)", "generated", "not bundled"), rows)
        self.assertFalse([r for r in rows if r[0] == "Bundled 2T" and r[1] != "retraction_speed"])


if __name__ == "__main__":
    unittest.main()
