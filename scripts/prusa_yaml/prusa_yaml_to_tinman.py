#!/usr/bin/env python3
"""Generates Tinman machine, process and filament presets from PrusaSlicer 3.0's YAML vendor presets.

    prusa_yaml_to_tinman.py list --bundle <PrusaResearch folder>
    prusa_yaml_to_tinman.py generate --bundle <PrusaResearch folder> --printer-config c1indx-4t c1indx-8t --out <folder>
    prusa_yaml_to_tinman.py compare --generated <folder> --machine "Prusa CORE One INDX 8T HF 0.4 nozzle"

The bundle is resources/presets/prusa-research-fff/PrusaResearch/ of a PrusaSlicer 3.0 source tree
or app. Generated presets are standalone user presets (inherits ""), ready for File > Import >
Import Configs. Tinman's key list is read from this source tree (src/libslic3r/PrintConfig.cpp and
Preset.cpp), so a key Tinman gains later maps without changes here. See README.md.
"""

import argparse
import difflib
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import prusa_presets  # noqa: E402

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
PRESET_VERSION = "2.5.1.0"
# Tinman's extruder-variant keys, one entry per extruder in a machine preset.
VARIANT_KEYS = {"extruder_type", "default_nozzle_volume_type", "printer_extruder_variant", "extruder_variant_list"}
ID_KEY = {"machine": "printer_settings_id", "process": "print_settings_id", "filament": "filament_settings_id"}
# A PrusaSlicer preset kind may fill these Tinman preset kinds: per-tool print settings such as
# retraction and layer-height limits are machine settings in Tinman.
TARGETS = {"printer": ("machine",), "print": ("process", "machine"), "tool_print": ("process", "machine"),
           "filament": ("filament",)}

# --- Key mapping ---------------------------------------------------------------------------------
# PrusaSlicer key -> Tinman key where only the name differs. The print and support entries match
# PRUSA3_RENAMED_KEYS, the PrusaSlicer 3 project import table in src/libslic3r/Format/3mf.cpp
# (PR #111); the tests check that when the table is there. A key missing here maps to the Tinman
# key of the same name, when Tinman has one.
RENAMED = {
    # print and tool_print
    "perimeters": "wall_loops", "top_solid_layers": "top_shell_layers", "bottom_solid_layers": "bottom_shell_layers",
    "top_solid_min_thickness": "top_shell_thickness", "bottom_solid_min_thickness": "bottom_shell_thickness",
    "fill_density": "sparse_infill_density", "fill_pattern": "sparse_infill_pattern",
    "top_fill_pattern": "top_surface_pattern", "bottom_fill_pattern": "bottom_surface_pattern",
    "fill_angle": "infill_direction", "solid_infill_below_area": "minimum_sparse_infill_area",
    "overhangs": "detect_overhang_wall", "thin_walls": "detect_thin_wall",
    "only_one_perimeter_first_layer": "only_one_wall_first_layer", "perimeter_generator": "wall_generator",
    "bridge_flow_ratio": "bridge_flow", "extrusion_width": "line_width",
    "perimeter_extrusion_width": "inner_wall_line_width", "external_perimeter_extrusion_width": "outer_wall_line_width",
    "infill_extrusion_width": "sparse_infill_line_width", "solid_infill_extrusion_width": "internal_solid_infill_line_width",
    "top_infill_extrusion_width": "top_surface_line_width", "support_material_extrusion_width": "support_line_width",
    "first_layer_extrusion_width": "initial_layer_line_width", "brim_separation": "brim_object_gap",
    "wipe_into_infill": "flush_into_infill", "wipe_into_objects": "flush_into_objects",
    "fuzzy_skin_point_dist": "fuzzy_skin_point_distance", "ironing_flowrate": "ironing_flow",
    "support_material_buildplate_only": "support_on_build_plate_only",
    "support_material_threshold": "support_threshold_angle", "support_material_contact_distance": "support_top_z_distance",
    "support_material_bottom_contact_distance": "support_bottom_z_distance",
    "support_material_interface_layers": "support_interface_top_layers",
    "support_material_bottom_interface_layers": "support_interface_bottom_layers",
    "support_material_spacing": "support_base_pattern_spacing",
    "support_material_interface_spacing": "support_interface_spacing", "support_material_angle": "support_angle",
    "support_material_enforce_layers": "enforce_support_layers", "support_material_pattern": "support_base_pattern",
    "support_material_interface_pattern": "support_interface_pattern",
    "support_material_interface_contact_loops": "support_interface_loop_pattern",
    "support_material_xy_spacing": "support_object_xy_distance", "dont_support_bridges": "bridge_no_support",
    "support_material_extruder": "support_filament", "support_material_interface_extruder": "support_interface_filament",
    "wipe_tower_extruder": "wipe_tower_filament",
    "support_tree_angle": "tree_support_branch_angle_organic", "support_tree_angle_slow": "tree_support_angle_slow",
    "support_tree_tip_diameter": "tree_support_tip_diameter",
    "support_tree_branch_diameter": "tree_support_branch_diameter_organic",
    "support_tree_branch_diameter_angle": "tree_support_branch_diameter_angle",
    "support_tree_branch_distance": "tree_support_branch_distance_organic", "support_tree_top_rate": "tree_support_top_rate",
    "first_layer_height": "initial_layer_print_height", "skirts": "skirt_loops",
    "external_perimeter_speed": "outer_wall_speed", "perimeter_speed": "inner_wall_speed",
    "infill_speed": "sparse_infill_speed", "solid_infill_speed": "internal_solid_infill_speed",
    "top_solid_infill_speed": "top_surface_speed", "gap_fill_speed": "gap_infill_speed",
    "first_layer_speed": "initial_layer_speed", "first_layer_solid_infill_speed": "initial_layer_infill_speed",
    "support_material_speed": "support_speed", "support_material_interface_speed": "support_interface_speed",
    "external_perimeter_acceleration": "outer_wall_acceleration", "perimeter_acceleration": "inner_wall_acceleration",
    "infill_acceleration": "sparse_infill_acceleration", "solid_infill_acceleration": "internal_solid_infill_acceleration",
    "top_solid_infill_acceleration": "top_surface_acceleration", "first_layer_acceleration": "initial_layer_acceleration",
    # PrusaSlicer counts overhang speeds by overlap (0 = bridge), Tinman by overhang (4/4 = bridge).
    "overhang_speed_0": "overhang_4_4_speed", "overhang_speed_1": "overhang_3_4_speed",
    "overhang_speed_2": "overhang_2_4_speed", "overhang_speed_3": "overhang_1_4_speed",
    "enable_dynamic_overhang_speeds": "enable_overhang_speed", "wipe_tower": "enable_prime_tower",
    "wipe_tower_width": "prime_tower_width", "wipe_tower_brim_width": "prime_tower_brim_width",
    "gcode_resolution": "resolution", "infill_overlap": "infill_wall_overlap", "infill_first": "is_infill_first",
    "output_filename_format": "filename_format", "arc_fitting": "enable_arc_fitting", "spiral_vase": "spiral_mode",
    "max_volumetric_extrusion_rate_slope_positive": "max_volumetric_extrusion_rate_slope",
    "travel_short_distance_acceleration": "short_travel_acceleration",
    "retract_length": "retraction_length", "retract_speed": "retraction_speed", "deretract_speed": "deretraction_speed",
    "retract_before_travel": "retraction_minimum_travel", "retract_layer_change": "retract_when_changing_layer",
    # printer
    "bed_shape": "printable_area", "max_print_height": "printable_height", "start_gcode": "machine_start_gcode",
    "end_gcode": "machine_end_gcode", "before_layer_gcode": "before_layer_change_gcode",
    "layer_gcode": "layer_change_gcode", "toolchange_gcode": "change_filament_gcode",
    "filament_change_time": "machine_tool_change_time", "extruder_clearance_height": "extruder_clearance_height_to_lid",
    "machine_max_feedrate_x": "machine_max_speed_x", "machine_max_feedrate_y": "machine_max_speed_y",
    "machine_max_feedrate_z": "machine_max_speed_z", "machine_max_feedrate_e": "machine_max_speed_e",
    "machine_limits_usage": "emit_machine_limits_to_gcode", "remaining_times": "disable_m73",
    # filament
    "temperature": "nozzle_temperature", "first_layer_temperature": "nozzle_temperature_initial_layer",
    "max_fan_speed": "fan_max_speed", "min_fan_speed": "fan_min_speed", "bridge_fan_speed": "overhang_fan_speed",
    "disable_fan_first_layers": "close_fan_the_first_x_layers", "fan_below_layer_time": "fan_cooling_layer_time",
    "slowdown_below_layer_time": "slow_down_layer_time", "min_print_speed": "slow_down_min_speed",
    "cooling": "slow_down_for_layer_cooling", "fan_always_on": "reduce_fan_stop_start_freq",
    "extrusion_multiplier": "filament_flow_ratio", "start_filament_gcode": "filament_start_gcode",
    "end_filament_gcode": "filament_end_gcode", "filament_colour": "default_filament_colour",
    "pressure_advance": "enable_pressure_advance", "pressure_advance_value": "pressure_advance",
    "filament_shrinkage_compensation_xy": "filament_shrink",
}

# Keys with a Tinman counterpart of different meaning; they are reported, not mapped.
NOT_MAPPED = {k: "PrusaSlicer's 1 is the object's own extruder; Tinman's *_filament_id 1 would force filament 1"
              for k in ("perimeter_extruder", "infill_extruder", "solid_infill_extruder")}
NOT_MAPPED["gap_fill_enabled"] = ("PrusaSlicer's switch is for gaps between perimeters, which Tinman always fills; "
                                  "Tinman's gap_fill_target is for solid infill")

# Enumerations whose value names differ. Booleans become "1"/"0" when written.
VALUES = {
    "seam_position": {"rear": "back"},
    "fill_pattern": {"stars": "tri-hexagon"},
    "top_fill_pattern": {"monotoniclines": "monotonicline"},
    "bottom_fill_pattern": {"monotoniclines": "monotonicline"},
    "arc_fitting": {"emit_center": "enabled"},
    "toolchange_ordering": {"optimized": "default"},
    "gcode_flavor": {"prusabuddy": "marlin2"},
    "gcode_label_objects": {"disabled": False, "octoprint": True, "firmware": True},
    "external_perimeters_first": {False: "inner wall/outer wall", True: "outer wall/inner wall"},
    "top_one_perimeter_type": {"none": False, "top": True, "topmost": True},
    "machine_limits_usage": {"emit_to_gcode": True, "time_estimate_only": False, "ignore": False},
    "remaining_times": {True: False, False: True},
    "pressure_advance": {"disabled": False, "enabled": True, "automatic_calibration": False},
}
RENAMED.update({"external_perimeters_first": "wall_sequence", "top_one_perimeter_type": "only_one_wall_top"})

# Placeholders in G-code: like RENAMED, except where Tinman's G-code generator sets its own variable.
GCODE_RENAMED = dict(RENAMED, bed_temperature="bed_temperature",
                     first_layer_bed_temperature="bed_temperature_initial_layer", filament_colour="filament_colour",
                     retract_lift="z_hop", travel_max_lift="z_hop")
# PrusaSlicer 3 filament placeholders Tinman lacks, written as Tinman expressions ("{0}" is the
# index), as the bundled INDX profile does. Tool features such as nozzle_high_flow become literals.
GCODE_EXPRESSIONS = {
    "filament_abrasive": "(required_nozzle_HRC[{0}] > 0)",
    # mm/s of filament; Tinman stores the volumetric speed.
    "filament_flush_speed": "(filament_flush_volumetric_speed[{0}] / (3.14159 * filament_diameter[{0}] * filament_diameter[{0}] / 4))",
    # Tinman takes flush volumes from its flush matrix; 0 is PrusaSlicer's default (no override).
    "filament_flush_volume": "0",
}


# PrusaSlicer sheet types with a Tinman plate type; the bundled CORE One INDX uses Textured PEI for satin.
BED_TYPES = {"satin": "Textured PEI Plate", "pei_textured": "Textured PEI Plate", "pei_smooth": "High Temp Plate"}


class Unmapped(Exception):
    pass


def _number(v):
    if isinstance(v, str) and v.endswith("%"):
        raise Unmapped("a percentage where an absolute value is needed")
    return float(v)


def _pct_of(v, base, what):
    """An absolute value from a PrusaSlicer value that may be a percentage of `base`."""
    if isinstance(v, str) and v.endswith("%"):
        if base is None:
            raise Unmapped(f"a percentage of {what}, which is not set")
        return round(float(v[:-1]) / 100.0 * _number(base), 4)
    return v


def widths_of_nozzle(slicer_version):
    """Whether a percentage extrusion width is of the nozzle diameter, as in PrusaSlicer 3.0
    (Flow::new_from_config_width), and not of the layer height, as in 2.x (Flow::extrusion_width).
    YAML presets are a 3.0 format, so an unknown version counts as 3.0."""
    major = re.match(r"\s*(\d+)", slicer_version or "")
    return major is None or int(major.group(1)) >= 3


def _width_base(key, values, ctx):
    """(base, description) for _pct_of() of a percentage extrusion width."""
    if ctx.get("widths_of_nozzle", True):
        return ctx["nozzle_diameter"], "the nozzle diameter"
    return values.get("first_layer_height" if key.startswith("first_layer") else "layer_height"), "the layer height"


def _lift(values, ctx):
    """retract_lift, travel_ramping_lift and travel_max_lift become z_hop and z_hop_types."""
    ramp, prefix = values.get("travel_ramping_lift"), ctx["prefix"]
    height = values.get("travel_max_lift") if ramp else values.get("retract_lift")
    out = {}
    if height is not None:
        out[prefix + "z_hop"] = height
    if ramp is not None:
        out[prefix + "z_hop_types"] = "Slope Lift" if ramp else "Normal Lift"
    return out


def _pressure_advance(values, ctx):
    """PrusaSlicer sends M572 S<pressure_advance_value> after each tool change, and M573 R for
    automatic calibration. Tinman's marlin2 flavor would send M900, which Prusa firmware does not
    take, so for Prusa firmware the filament start G-code sends M572, as the bundled INDX profile does."""
    mode, value = values.get("pressure_advance"), values.get("pressure_advance_value")
    start = values.get("start_filament_gcode")
    out = {k: v for k, v in (("pressure_advance", value), ("filament_start_gcode", start)) if v is not None}
    if mode is not None:
        on = mode != "disabled"
        out["enable_pressure_advance"] = on and not ctx["m572"]
        if on and ctx["m572"]:
            lines = ["{if pressure_advance[filament_extruder_id] > 0}"
                     "M572 S{pressure_advance[filament_extruder_id]} ; Pressure advance{endif}"]
            if mode == "automatic_calibration":
                lines.append("M573 R ; Pressure advance calibration")
            out["filament_start_gcode"] = "\n".join(lines + ([start] if start else []))
    return out


def _support(values, ctx):
    mode, style = values.get("support_material"), values.get("support_material_style")
    out = {}
    if style is not None:
        out["support_style"] = style
    if mode is not None:
        out["enable_support"] = mode != "none"
        if mode != "none":
            out["support_type"] = ("tree" if style == "organic" else "normal") + (
                "(auto)" if mode == "everywhere" else "(manual)")
    return out


def _ironing(values, ctx):
    kind = values.get("ironing_type")
    return {"ironing_type": kind if values.get("ironing") and kind else "no ironing"}


def _plates(values, ctx):
    out = {}
    for src, suffix in (("bed_temperature", ""), ("first_layer_bed_temperature", "_initial_layer")):
        if values.get(src) is not None:
            for plate in ("hot_plate_temp", "textured_plate_temp"):
                out[plate + suffix] = values[src]
    return out


# Keys converted together. Each function gets all values of the preset and the context.
GROUPS = [
    (("travel_ramping_lift", "travel_max_lift", "retract_lift"), _lift),
    (("pressure_advance", "pressure_advance_value", "start_filament_gcode"), _pressure_advance),
    (("support_material", "support_material_style"), _support),
    (("ironing", "ironing_type"), _ironing),
    (("bed_temperature", "first_layer_bed_temperature"), _plates),
]


def convert(key, value, values, ctx):
    """{tinman_key: value} for one PrusaSlicer key; raises Unmapped."""
    if key in NOT_MAPPED:
        raise Unmapped(NOT_MAPPED[key])
    if key == "infill_every_layers":
        return {"infill_combination": int(value) > 1}
    if key == "support_material_synchronize_layers":
        return {"independent_support_layer_height": not value}
    if key in ("filament_shrinkage_compensation_xy", "filament_shrinkage_compensation_z"):
        # PrusaSlicer: shrinkage in % (0.4% = the part shrinks 0.4%); Tinman: size after cooling (99.6%).
        return {RENAMED.get(key, key): f"{100 - float(str(value).rstrip('%')):g}%"}
    if key.endswith("_extrusion_width") or key == "extrusion_width":
        value = _pct_of(value, *_width_base(key, values, ctx))
    elif key == "small_perimeter_speed":
        value = _pct_of(value, values.get("perimeter_speed"), "perimeter_speed")
    elif key == "support_material_interface_speed":
        value = _pct_of(value, values.get("support_material_speed"), "support_material_speed")
    elif key == "support_material_xy_spacing":
        width = values.get("external_perimeter_extrusion_width") or 1.125 * ctx["nozzle_diameter"]
        width = _pct_of(width, *_width_base("external_perimeter_extrusion_width", values, ctx))
        value = _pct_of(value, width, "the external perimeter width")
    elif key == "filament_colour" and not value:
        return {}
    elif key == "thumbnails" and isinstance(value, list):
        value = ",".join(value)
    if key in VALUES:
        value = VALUES[key].get(value, value)
    return {RENAMED.get(key, key): value}


# --- Tinman's key list --------------------------------------------------------------------------

def _block(text, start):
    body = text[text.index(start):]
    body = body[body.index("{") + 1:body.index("};")]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    return re.findall(r'"([A-Za-z0-9_]+)"', re.sub(r"//[^\n]*", "", body))


def _default_value(body, enum_names):
    """The first default value of an option definition, as written in a preset, when it is a literal
    or an enumerator (enum_names maps enumerators such as gftNowhere to their preset values)."""
    m = re.search(r"set_default_value\(new ConfigOption(\w+?)(?:<\w+>)?\s*[({]\s*\{?\s*(.*?)\s*[,)}]", body)
    if not m:
        return None
    kind, v = m.group(1), m.group(2)
    if kind.startswith("Enum"):
        return enum_names.get(v, enum_names.get(v.split("::")[-1]))
    fop = re.match(r"FloatOrPercent\(\s*([-0-9.]+)", v)
    if fop:
        pct = re.search(r"FloatOrPercent\(\s*[-0-9.]+\s*,\s*true", body)
        return fmt(float(fop.group(1))) + ("%" if pct else "")
    if v in ("true", "false"):
        return "1" if v == "true" else "0"
    if re.fullmatch(r'"[^"]*"', v):
        return v[1:-1]
    if re.fullmatch(r"-?[0-9.]+f?", v):
        return fmt(float(v.rstrip("f"))) + ("%" if kind.startswith("Percent") else "")
    return None


class TinmanKeys:
    """Preset keys, option types and enum values from Tinman's source, and the G-code variables."""

    def __init__(self, root=REPO):
        lib = os.path.join(root, "src", "libslic3r")

        def read(name):
            with open(os.path.join(lib, name), encoding="utf-8", errors="replace") as fh:
                return fh.read()

        config, preset, parser = read("PrintConfig.cpp"), read("Preset.cpp"), read("PlaceholderParser.cpp")
        self.kinds = {
            "process": set(_block(preset, "static std::vector<std::string> s_Preset_print_options")),
            "filament": set(_block(preset, "static std::vector<std::string> s_Preset_filament_options")),
            "machine": set(_block(preset, "static std::vector<std::string> s_Preset_printer_options")
                           + _block(preset, "static std::vector<std::string> s_Preset_machine_limits_options")),
        }
        self.extruder_keys = set(_block(config, "    m_extruder_option_keys = {"))
        self.kinds["machine"] |= self.extruder_keys
        self.types, self.enums = {}, {}
        self.nullable = set(re.findall(r'this->add_nullable\("([A-Za-z0-9_]+)"', config))
        defs = list(re.finditer(r'this->add(?:_nullable)?\("([A-Za-z0-9_]+)",\s*(co\w+)\)', config))
        enum_names = {}
        for block in re.findall(r"t_config_enum_values s_keys_map_\w+\s*=?\s*\{(.*?)\};", config, re.S):
            for value, name in re.findall(r'\{\s*"([^"]+)",\s*(?:int\()?([\w:]+)\)?\s*\}', block):
                enum_names.setdefault(name, value)  # the first spelling, as maps list aliases after it
        self.defaults = {}
        for i, m in enumerate(defs):
            self.types[m.group(1)] = m.group(2)
            body = config[m.end():defs[i + 1].start() if i + 1 < len(defs) else len(config)]
            enum = re.findall(r'enum_values\.(?:push|emplace)_back\("([^"]*)"\)', body)
            if enum and "enum_open" not in body:  # an open enum's values are suggestions
                self.enums[m.group(1)] = set(enum)
            default = _default_value(body, enum_names)
            if default is not None:
                self.defaults[m.group(1)] = default
        for key in _block(config, "const std::vector<std::string> filament_extruder_override_keys"):
            self.types.setdefault(key, self.types.get(key[len("filament_"):], "coFloats"))
            self.nullable.add(key)
        self.variables = set(self.types)
        for name in os.listdir(lib):
            if name.endswith(".cpp"):
                self.variables |= set(re.findall(r'(?:\.set|set_key_value)\(\s*"([A-Za-z_]\w*)"', read(name)))
        kw = parser[parser.index("keywords.add"):]
        self.keywords = set(re.findall(r'\("([a-z_]+)"\)', kw[:kw.index(";")]))

    def kind_of(self, key, allowed):
        return next((k for k in allowed if key in self.kinds[k]), None)

    def is_vector(self, key):
        return self.types.get(key, "coFloats" if key.startswith("machine_max_") else "coString").endswith("s")


def fmt(v):
    if v is None:
        return "nil"
    if isinstance(v, bool):
        return "1" if v else "0"
    if isinstance(v, float):
        return f"{v:.10g}"
    return str(v)


def check_value(tinman, key, value):
    t = tinman.types.get(key, "")
    for v in value if isinstance(value, list) else [value]:
        if isinstance(v, str) and re.fullmatch(r"-?[0-9.]+%", v) and "Percent" not in t:
            raise Unmapped(f"{v} is a percentage; Tinman's {key} takes an absolute value")
        if key in tinman.enums and isinstance(v, str) and v not in tinman.enums[key]:
            raise Unmapped(f"Tinman's {key} has no value {v!r}")


def map_preset(tinman, source_kind, values, ctx, skip=()):
    """Maps one evaluated PrusaSlicer preset: ({tinman_kind: {key: value}}, [(prusa_key, reason)])."""
    allowed = TARGETS[source_kind]
    out, unmapped, done = {k: {} for k in allowed}, [], set(skip)
    prefix = "filament_" if source_kind == "filament" else ""
    ctx = dict(ctx, prefix=prefix)

    def put(prusa_key, pairs):
        for key, value in pairs.items():
            if prefix and key in tinman.kinds["machine"] and prefix + key in tinman.kinds["filament"]:
                key = prefix + key  # a filament override of a per-extruder machine setting
            kind = tinman.kind_of(key, allowed)
            if kind is None:
                other = tinman.kind_of(key, ("machine", "process", "filament"))
                reason = (f"Tinman keeps {key} in {other} presets" if other else "no Tinman key" if key == prusa_key
                          else f"no Tinman key (would map to {key})")
                unmapped.append((prusa_key, reason))
                continue
            try:
                check_value(tinman, key, value)
            except Unmapped as e:
                unmapped.append((prusa_key, str(e)))
                continue
            out[kind][key] = value

    for keys, fn in GROUPS:
        present = [k for k in keys if k in values and k not in done]
        if present:
            if source_kind == "filament" and all(values[k] is None for k in present):
                done.update(present)
                continue
            put("+".join(present), fn(values, ctx))
            done.update(present)
    for key in sorted(values):
        if key in done:
            continue
        value = values[key]
        if value is None and source_kind == "filament":
            continue  # nil: the filament does not override the print setting
        try:
            put(key, convert(key, value, values, ctx))
        except (Unmapped, ValueError, TypeError) as e:
            unmapped.append((key, str(e) or type(e).__name__))
    return out, unmapped


# --- G-code placeholders ------------------------------------------------------------------------

_BLOCK = re.compile(r"\{[^{}]*\}")
_CODE_PARTS = re.compile(r'("(?:\\.|[^"\\])*"|(?<=~)\s*/(?:\\.|[^/\\])*/)')
_IDENT = re.compile(r"(?<![\w.])([A-Za-z_]\w*)(?:\[([^\[\]]*)\])?")


def _is_gcode(prusa_key):
    return prusa_key.endswith("gcode") or prusa_key == "output_filename_format"


def declared_variables(texts):
    """Names a G-code template declares with local or global; globals are shared by all templates."""
    return set(re.findall(r"\b(?:local|global)\s+([A-Za-z_]\w*)", "\n".join(texts)))


def translate_gcode(text, tinman, literals, declared=()):
    """Renames PrusaSlicer placeholders to Tinman's; returns (text, unknown names, {replaced name: replacement})."""
    unknown, replaced, local = set(), {}, set(declared) | declared_variables([text])

    def ident(m):
        name, index = m.group(1), m.group(2)
        if name in tinman.keywords or name in local:
            return m.group(0)
        if name in literals and name not in tinman.variables:
            replaced[name] = literals[name]
            return literals[name]
        if name in GCODE_EXPRESSIONS and name not in tinman.variables:
            replaced[name] = GCODE_EXPRESSIONS[name]
            return GCODE_EXPRESSIONS[name].format(index if index is not None else "current_extruder")
        new = GCODE_RENAMED.get(name, name)
        if new not in tinman.variables:
            unknown.add(name)
        if index is not None and new in tinman.types and not tinman.is_vector(new):
            replaced[f"{name}[]"] = new  # per tool in PrusaSlicer 3, one value in Tinman, which can't be indexed
            return new
        return new + (f"[{_IDENT.sub(ident, index)}]" if index is not None else "")

    def is_nil(m):
        # PrusaSlicer 3 reads nil as "the filament does not override this". Tinman keeps such
        # overrides in nullable filament_* keys; its other keys are never nil and use 0 for unset.
        name, index = m.group(1), m.group(2)
        new = GCODE_RENAMED.get(name, name)
        if new in tinman.nullable or name in local:
            return m.group(0)
        if "filament_" + new in tinman.nullable:
            replaced[f"is_nil({name})"] = f"is_nil(filament_{new}[{{0}}])"
            return f"is_nil(filament_{new}[{index}])"
        replaced[f"is_nil({name})"] = f"({new}[{{0}}] == 0)"
        return f"({name}[{index}] == 0)"

    def code(part):
        return _IDENT.sub(ident, re.sub(r"\bis_nil\(\s*([A-Za-z_]\w*)\s*\[([^\[\]]*)\]\s*\)", is_nil, part))

    def block(m):
        parts = _CODE_PARTS.split(m.group(0))
        return "".join(p if i % 2 else code(p) for i, p in enumerate(parts))

    def legacy(m):
        name = m.group(1)
        new = GCODE_RENAMED.get(name, name)
        return f"[{new}]" if new in tinman.variables else m.group(0)

    pieces = []
    pos = 0
    for m in _BLOCK.finditer(text):
        pieces.append(re.sub(r"\[([A-Za-z_]\w*)\]", legacy, text[pos:m.start()]))
        pieces.append(block(m))
        pos = m.end()
    pieces.append(re.sub(r"\[([A-Za-z_]\w*)\]", legacy, text[pos:]))
    return "".join(pieces), unknown, replaced


# --- Generation ----------------------------------------------------------------------------------

def _label(tool_features):
    d = tool_features.get("nozzle_diameter")
    return ("HF " if tool_features.get("nozzle_high_flow") else "") + (f"{d:g}" if d is not None else "")


def _clean(name):
    return re.sub(r"\s+", " ", prusa_presets.short_name(name).replace("\u2605", "")).strip()


def _preset(tinman, kind, name, values, count=1):
    d = {"type": kind, "name": name, "inherits": "", "from": "User", "instantiation": "true",
         "version": PRESET_VERSION}
    for key in sorted(values):
        v = values[key]
        if tinman.is_vector(key):
            v = [fmt(x) for x in (v if isinstance(v, list) else [v])]
            if (key in tinman.extruder_keys or key in VARIANT_KEYS) and len(v) == 1:
                v *= count
        else:
            v = fmt(v)
        d[key] = v
    d[ID_KEY[kind]] = [name] if kind == "filament" else name
    return d


def generate(bundle, config_id, tinman, tool=None, suffix="", slicer_version=None):
    """Tinman presets for one PrusaSlicer printer configuration: (presets, report). slicer_version is the
    PrusaSlicer version the presets are for, by default the bundle's (Bundle.slicer_version)."""
    res = prusa_presets.resolve(bundle, config_id, tool)
    hw = res["hardware"]
    count = len(hw["tools"])
    tool_vars = {k[5:]: v for k, v in hw["variables"][0].items() if k.startswith("tool.")}
    label = f"{hw['name']} {_label(tool_vars)}".strip()
    machine_name = f"{label} nozzle{suffix}"
    printer = res["printer"]["values"]
    flavor = printer.get("gcode_flavor")
    # PrusaSlicer's GCodeWriter::set_pressure_advance sends M572 for these.
    m572 = flavor == "prusabuddy" or flavor == "marlin2" and bundle.vendor.get("id") == "PrusaResearch"
    slicer_version = slicer_version or bundle.slicer_version
    ctx = {"nozzle_diameter": tool_vars.get("nozzle_diameter") or 0.4, "m572": m572,
           "widths_of_nozzle": widths_of_nozzle(slicer_version)}
    report = {"printer_config": config_id, "vendor_version": bundle.version, "prusaslicer_version": slicer_version,
              "percent_widths_of": "nozzle diameter" if ctx["widths_of_nozzle"] else "layer height",
              "printer_preset": res["printer"]["name"],
              "tool": hw["tools"][0], "tool_count": count, "unmapped": {}, "unknown_gcode_variables": {}, "notes": []}

    def note_unmapped(kind, items):
        for key, reason in items:
            report["unmapped"].setdefault(kind, {}).setdefault(key, reason)

    # G-code is translated before mapping, so text the mapping adds is already Tinman's.
    literals = {k: ("true" if v else "false") if isinstance(v, bool) else fmt(v) for k, v in tool_vars.items()}
    sources = [printer] + [p["values"] for p in res["prints"]] + [t["values"] for p in res["prints"]
                                                                  for t in p["tool_prints"]]
    sources += [f["values"] for f in res["filaments"]]
    declared = declared_variables(v for s in sources for k, v in s.items() if _is_gcode(k) and isinstance(v, str))
    replaced = {}

    def translated(values):
        values = dict(values)
        for key, text in values.items():
            if _is_gcode(key) and isinstance(text, str):
                values[key], unknown, used = translate_gcode(text, tinman, literals, declared)
                replaced.update(used)
                for u in unknown:
                    report["unknown_gcode_variables"].setdefault(u, set()).add(key)
        return values

    mapped, unmapped = map_preset(tinman, "printer", translated(printer), ctx, skip=("printer_model", "default_print"))
    note_unmapped("printer", unmapped)
    machine = mapped["machine"]
    machine.update({
        "printer_model": hw["name"], "printer_variant": f"{ctx['nozzle_diameter']:g}",
        "printer_notes": f"Generated from PrusaSlicer 3.0 vendor presets {bundle.vendor.get('id', '')} {bundle.version}, "
                         f"printer configuration {config_id} ({printer.get('printer_model', '')}).",
        "nozzle_diameter": ctx["nozzle_diameter"],
        "extruder_type": "Direct Drive",
        "default_nozzle_volume_type": "High Flow" if tool_vars.get("nozzle_high_flow") else "Standard",
        "printer_extruder_id": [str(i + 1) for i in range(count)],
    })
    bed_type = BED_TYPES.get(hw["variables"][0].get("sheet.type"))
    if bed_type:
        machine["default_bed_type"] = bed_type
    variant = f"Direct Drive {machine['default_nozzle_volume_type']}"
    machine["printer_extruder_variant"] = machine["extruder_variant_list"] = variant

    processes, default = [], None
    for p in res["prints"]:
        tp = next((t for t in p["tool_prints"] if t["values"]), None)
        values = translated(dict(p["values"], **(tp["values"] if tp else {})))
        name = f"{_clean(tp['name'] if tp else p['name'])} @{label}{suffix}"
        mapped, unmapped = map_preset(tinman, "print", values, ctx,
                                      skip=("default_material", "default_tool_print", "printer_model"))
        note_unmapped("print", unmapped)
        processes.append((name, mapped["process"], mapped["machine"], values))
        if p["name"] == printer.get("default_print") or default is None:
            default = processes[-1]
    if default:
        # Per-tool print settings (retraction, layer-height limits) go to the machine preset.
        machine.update(default[2])
        machine["default_print_profile"] = default[0]
        for name, _, per_tool, _ in processes:
            diff = sorted(k for k in per_tool if fmt(per_tool[k]) != fmt(machine.get(k)))
            if diff:
                report["notes"].append(f"{name}: PrusaSlicer sets {', '.join(diff)} per print preset; Tinman keeps "
                                       f"them in the machine preset, which has the values of {default[0]}.")

    presets = []
    for name, values, _, _ in processes:
        # PrusaSlicer measures the brim gap from the first layer after elephant foot compensation; Tinman does
        # that only with brim_use_efc_outline. Without it, gap 0.1 and compensation 0.2 leave the brim 0.3 mm off.
        values = dict(values, compatible_printers=[machine_name], compatible_printers_condition="",
                      print_extruder_id=["1"], print_extruder_variant=[variant], brim_use_efc_outline=True)
        presets.append(_preset(tinman, "process", name, values))
    for f in res["filaments"]:
        name = f"{_clean(f['name'])} @{label}{suffix}"
        mapped, unmapped = map_preset(tinman, "filament", translated(f["values"]), ctx)
        note_unmapped("filament", unmapped)
        values = dict(mapped["filament"], compatible_printers=[machine_name], compatible_printers_condition="",
                      filament_extruder_variant=[variant])
        if default and _clean(f["name"]) == default[3].get("default_material"):
            machine["default_filament_profile"] = [name]
        presets.append(_preset(tinman, "filament", name, values))
    presets.insert(0, _preset(tinman, "machine", machine_name, machine, count))

    report["unknown_gcode_variables"] = {k: sorted(v) for k, v in sorted(report["unknown_gcode_variables"].items())}
    report["gcode_replacements"] = dict(sorted(replaced.items()))
    report["unmapped"] = {k: dict(sorted(v.items())) for k, v in report["unmapped"].items()}
    report["presets"] = [p["name"] for p in presets]
    return presets, report


def write_presets(presets, folder):
    sub = {"machine": "machine", "process": "process", "filament": "filament"}
    for p in presets:
        path = os.path.join(folder, sub[p["type"]], p["name"].replace("/", "-") + ".json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as fh:
            json.dump(p, fh, indent=4, ensure_ascii=False)
            fh.write("\n")


# --- Comparison with bundled profiles ------------------------------------------------------------

def load_presets(*folders):
    """{(type, name): preset} for the JSON presets in machine/, process/ and filament/ of each folder."""
    presets = {}
    for folder in folders:
        for sub in ("machine", "process", "filament"):
            for d, _, files in sorted(os.walk(os.path.join(folder, sub))):
                for fname in sorted(f for f in files if f.endswith(".json")):
                    with open(os.path.join(d, fname), encoding="utf-8") as fh:
                        p = json.load(fh)
                    presets[(p.get("type"), p.get("name", fname[:-5]))] = p
    return presets


def flatten(presets, kind, name, seen=()):
    """A bundled preset with its inherits chain and includes applied."""
    p = presets.get((kind, name))
    if p is None or name in seen:
        raise KeyError(f"{kind} preset {name!r} not found or circular")
    out = flatten(presets, kind, p["inherits"], seen + (name,)) if p.get("inherits") else {}
    for inc in p.get("include", []):
        out.update(flatten(presets, kind, inc, seen + (name,)))
    out.update({k: v for k, v in p.items() if k not in ("include", "inherits", "instantiation", "setting_id")})
    return out


def _norm(v):
    """A value for comparison: numbers as numbers ("20%" == "20"), and a vector of equal values as one value."""
    out = []
    for x in v if isinstance(v, list) else [v]:
        x = {"enabled": "1", "disabled": "0"}.get(x, x)
        try:
            out.append(f"{float(str(x).rstrip('%')):g}")
        except (TypeError, ValueError):
            out.append(x)
    return out[0] if len(set(map(str, out))) == 1 else out


def _gcode_diff(new, old):
    lines = list(difflib.unified_diff(old.splitlines(), new.splitlines(), lineterm="", n=0))
    added = sum(1 for x in lines if x.startswith("+") and not x.startswith("+++"))
    removed = sum(1 for x in lines if x.startswith("-") and not x.startswith("---"))
    s = f"differs: +{added}/-{removed} lines"
    fw = [re.search(r"M115 U(\S+)", t) for t in (new, old)]
    if fw[0] and fw[1] and fw[0].group(1) != fw[1].group(1):
        s += f"; firmware check U{fw[0].group(1)} vs U{fw[1].group(1)}"
    return s


SKIP_COMPARE = {"name", "inherits", "from", "version", "type", "instantiation", "compatible_printers",
                "compatible_printers_condition", "printer_settings_id", "print_settings_id", "filament_settings_id",
                "printer_notes", "filament_notes", "default_print_profile", "default_filament_profile",
                "filament_extruder_variant", "print_extruder_variant", "print_extruder_id"}


def compare(generated, bundled, machine_name, defaults=None, generated_machine=None):
    """Rows (preset, key, generated value, bundled value) where generated presets differ from the
    bundled ones for one bundled machine, paired with the generated machine `generated_machine`
    (default: the one whose name starts with machine_name). Processes and filaments are paired by
    the name before " @". A key only one side sets is compared with Tinman's default from
    `defaults`, when known."""
    defaults = defaults or {}
    gm = next((p for (t, n), p in sorted(generated.items()) if t == "machine"
               and (n == generated_machine if generated_machine else n.startswith(machine_name))), None)
    if gm is None:
        raise KeyError(f"no generated machine preset for {generated_machine or machine_name!r}")
    pairs = [(gm, flatten(bundled, "machine", machine_name))]
    for kind in ("process", "filament"):
        ours = {n.split(" @")[0].strip(): flatten(bundled, kind, n) for (t, n), p in bundled.items()
                if t == kind and machine_name in p.get("compatible_printers", [])}
        for (t, n), p in sorted(generated.items()):
            if t == kind and gm["name"] in p.get("compatible_printers", []):
                pairs.append((p, ours.get(n.split(" @")[0].strip())))
    rows = []
    for g, b in pairs:
        if b is None:
            rows.append((g["name"], "(preset)", "generated", "not bundled"))
            continue
        for key in sorted(set(g) - SKIP_COMPARE):
            gv, bv = g[key], b.get(key)
            if key.endswith("gcode"):
                join = lambda v: v if isinstance(v, str) else "\n".join(v or [])  # noqa: E731
                if join(gv).strip() != join(bv).strip():
                    rows.append((b["name"], key, "PrusaSlicer 3.0", _gcode_diff(join(gv), join(bv))))
            elif bv is None:
                dv = defaults.get(key)
                if dv is None or _norm(gv) != _norm(dv):
                    rows.append((b["name"], key, _norm(gv), f"Tinman default {_norm(dv)}" if dv else "unset (Tinman default)"))
            elif _norm(gv) != _norm(bv):
                rows.append((b["name"], key, _norm(gv), _norm(bv)))
        for key in sorted(set(b) - set(g) - SKIP_COMPARE):  # set only by the bundled preset
            dv = defaults.get(key)
            if dv is not None and not key.endswith("gcode") and _norm(b[key]) != _norm(dv):
                rows.append((b["name"], key, f"unset (Tinman default {_norm(dv)})", _norm(b[key])))
    return rows


def _cell(v, width=60):
    """A value for a Markdown table cell: one line, '|' escaped, long values cut."""
    s = str(v).replace("\n", " ")
    return (s if len(s) <= width else s[:width - 1] + "…").replace("|", "\\|")


# --- Command line ----------------------------------------------------------------------------------

def _default_bundle():
    env = os.environ.get("PRUSASLICER_PRESETS")
    return env if env else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("list", "generate"):
        s = sub.add_parser(name)
        s.add_argument("--bundle", default=_default_bundle(), required=_default_bundle() is None,
                       help="PrusaSlicer 3.0 vendor folder with vendor.yaml (or set PRUSASLICER_PRESETS)")
    g = sub.choices["generate"]
    g.add_argument("--printer-config", nargs="+", required=True, help="printer_config ids from vendor.yaml")
    g.add_argument("--tool", help="tool id from vendor.yaml (default: the configuration's own)")
    g.add_argument("--out", required=True, help="output folder; machine/, process/ and filament/ are made in it")
    g.add_argument("--suffix", default=" - PrusaSlicer 3", help="appended to every preset name")
    g.add_argument("--tinman-src", default=REPO, help="Tinman source tree for the key list")
    g.add_argument("--prusaslicer-version",
                   help="PrusaSlicer version the presets are for (default: the min_slic3r_version of the bundle's "
                        "version in <bundle>.idx, else 3.0); before 3.0 a percentage width is of the layer height")
    c = sub.add_parser("compare")
    c.add_argument("--generated", required=True, help="a folder written by generate")
    c.add_argument("--machine", nargs="+", required=True, help="bundled machine preset names")
    c.add_argument("--vendor", nargs="+", default=[os.path.join(REPO, "resources", "profiles", d)
                                                   for d in ("Prusa", "OrcaFilamentLibrary")],
                   help="bundled profile folders (default: Prusa and OrcaFilamentLibrary)")
    c.add_argument("--tinman-src", default=REPO, help="Tinman source tree for default values")
    args = ap.parse_args(argv)

    if args.cmd == "list":
        bundle = prusa_presets.Bundle(args.bundle)
        for cid in bundle.printer_configs():
            cfg = bundle.hw["printer_config"][cid]
            print(f"{cid}\t{cfg.get('name', '')}\ttools: {cfg.get('tool_count', 1)}")
        return 0
    if args.cmd == "generate":
        bundle, tinman = prusa_presets.Bundle(args.bundle), TinmanKeys(args.tinman_src)
        reports = []
        for cid in args.printer_config:
            presets, report = generate(bundle, cid, tinman, args.tool, args.suffix, args.prusaslicer_version)
            write_presets(presets, args.out)
            reports.append(report)
            print(f"{cid}: {len(presets)} presets; unmapped keys: "
                  + ", ".join(f"{k} {len(v)}" for k, v in report["unmapped"].items())
                  + f"; unknown G-code variables: {', '.join(report['unknown_gcode_variables']) or 'none'}")
        with open(os.path.join(args.out, "report.json"), "w", encoding="utf-8", newline="\n") as fh:
            json.dump(reports, fh, indent=2, ensure_ascii=False)
            fh.write("\n")
        return 0
    generated, bundled = load_presets(args.generated), load_presets(*args.vendor)
    defaults = TinmanKeys(args.tinman_src).defaults
    print("| Preset | Key | PrusaSlicer 3.0 YAML | Tinman bundled |\n|---|---|---|---|")
    for m in args.machine:
        for name, key, gv, bv in compare(generated, bundled, m, defaults):
            print(f"| {name} | `{key}` | {_cell(gv)} | {_cell(bv)} |")
    return 0



if __name__ == "__main__":
    try:
        sys.exit(main())
    except (prusa_presets.PresetError, prusa_presets.mini_yaml.YamlError) as e:
        sys.exit(f"error: {e}")
