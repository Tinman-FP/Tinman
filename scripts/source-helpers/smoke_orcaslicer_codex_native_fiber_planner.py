#!/usr/bin/env python3
"""Smoke-test the native FibreSeek planner against pocket-crossing regressions."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from types import SimpleNamespace

from shapely.geometry import LineString, Polygon, box
from shapely.ops import unary_union


REPO_ROOT = Path(__file__).resolve().parents[2]
PLANNER_DIR = REPO_ROOT / "resources" / "orcaslicer_codex" / "fiber_planner"
sys.path.insert(0, str(PLANNER_DIR))

import orcaslicer_codex_native_fiber_planner as planner  # noqa: E402


SYNTHETIC_GCODE = """\
;LAYER_CHANGE
;Z:0.2
;HEIGHT:0.2
G90
M82
G0 X0 Y0 F9000
;TYPE:Outer wall
G1 X100 Y0 E1 F1800
G1 X100 Y100 E2
G1 X0 Y100 E3
G1 X0 Y0 E4
G0 X35 Y35 F9000
;TYPE:Outer wall
G1 X65 Y35 E5 F1800
G1 X65 Y65 E6
G1 X35 Y65 E7
G1 X35 Y35 E8
; fiber_generate_perimeters = 1
; fiber_generate_infill = 1
; fiber_reinforcement_mode = heavy
; fiber_infill_pattern = grid
; fiber_cut_distance = 58
; fiber_restart_length = 55
; fiber_start_length = 15
; fiber_slow_length = 10
; fiber_slow_length = 10
; fiber_diameter = 0.25
; fiber_feed_factor = 0.8
; fiber_linear_density = 102
"""


SYNTHETIC_SHORT_POCKET_GCODE = """\
;LAYER_CHANGE
;Z:0.2
;HEIGHT:0.2
G90
M82
G0 X0 Y0 F9000
;TYPE:Outer wall
G1 X100 Y0 E1 F1800
G1 X100 Y100 E2
G1 X0 Y100 E3
G1 X0 Y0 E4
G0 X20 Y20 F9000
;TYPE:Inner wall
G1 X37 Y20 E5 F1800
G1 X37 Y37 E6
G1 X20 Y37 E7
G1 X20 Y20 E8
G0 X39 Y20 F9000
;TYPE:Inner wall
G1 X56 Y20 E9 F1800
G1 X56 Y37 E10
G1 X39 Y37 E11
G1 X39 Y20 E12
; fiber_generate_perimeters = 1
; fiber_generate_infill = 0
; fiber_reinforcement_mode = heavy
; fiber_minimum_perimeter_length = 55
; fiber_cut_distance = 58
; fiber_restart_length = 55
; fiber_start_length = 15
; fiber_slow_length = 10
; fiber_diameter = 0.25
; fiber_feed_factor = 0.8
; fiber_linear_density = 102
"""


SYNTHETIC_TOO_SHORT_CUT_WINDOW_GCODE = """\
;LAYER_CHANGE
;Z:0.2
;HEIGHT:0.2
G90
M82
G0 X0 Y0 F9000
;TYPE:Outer wall
G1 X100 Y0 E1 F1800
G1 X100 Y100 E2
G1 X0 Y100 E3
G1 X0 Y0 E4
G0 X20 Y20 F9000
;TYPE:Inner wall
G1 X34 Y20 E5 F1800
G1 X34 Y34 E6
G1 X20 Y34 E7
G1 X20 Y20 E8
; fiber_generate_perimeters = 1
; fiber_generate_infill = 0
; fiber_reinforcement_mode = heavy
; fiber_minimum_perimeter_length = 55
; fiber_cut_distance = 58
; fiber_restart_length = 55
; fiber_start_length = 15
; fiber_slow_length = 10
; fiber_diameter = 0.25
; fiber_feed_factor = 0.8
; fiber_linear_density = 102
"""


def circular_wall_gcode(
    cx: float,
    cy: float,
    radius: float,
    e_start: float,
    segments: int = 32,
    role: str = "Inner wall",
) -> tuple[str, float]:
    import math

    lines = [f"G0 X{cx + radius:.3f} Y{cy:.3f} F9000", f";TYPE:{role}"]
    e_value = e_start
    for index in range(1, segments + 1):
        angle = 2.0 * math.pi * index / segments
        e_value += 0.12
        lines.append(f"G1 X{cx + radius * math.cos(angle):.3f} Y{cy + radius * math.sin(angle):.3f} E{e_value:.4f} F1800")
    return "\n".join(lines), e_value


def circular_inner_wall_gcode(cx: float, cy: float, radius: float, e_start: float, segments: int = 32) -> tuple[str, float]:
    return circular_wall_gcode(cx, cy, radius, e_start, segments=segments, role="Inner wall")


def synthetic_close_hole_cluster_gcode() -> str:
    centers = [
        (44.7, 48.0),
        (44.7, 57.0),
        (52.5, 43.5),
        (52.5, 61.5),
        (60.3, 48.0),
        (60.3, 57.0),
    ]
    e_value = 4.0
    hole_blocks: list[str] = []
    for cx, cy in centers:
        block, e_value = circular_inner_wall_gcode(cx, cy, 3.0, e_value)
        hole_blocks.append(block)
    return "\n".join(
        [
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G90",
            "M82",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            *hole_blocks,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 102",
            "",
        ]
    )


def synthetic_legal_small_hole_gcode() -> str:
    block, _ = circular_inner_wall_gcode(50.0, 50.0, 13.0, 4.0, segments=64)
    return "\n".join(
        [
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G90",
            "M82",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            block,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 102",
            "",
        ]
    )


def synthetic_isolated_tiny_hole_gcode() -> str:
    block, _ = circular_inner_wall_gcode(50.0, 50.0, 3.0, 4.0, segments=32)
    return "\n".join(
        [
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G90",
            "M82",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            block,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 102",
            "",
        ]
    )


def synthetic_local_hole_cluster_gcode() -> str:
    centers = [
        (52.5, 43.5),
        (60.3, 48.0),
        (44.7, 48.0),
        (53.0, 52.5),
        (60.3, 57.0),
        (44.7, 57.0),
        (52.5, 61.5),
    ]
    e_value = 4.0
    hole_blocks: list[str] = []
    for cx, cy in centers:
        outer_block, e_value = circular_wall_gcode(cx, cy, 2.7, e_value, segments=32, role="Outer wall")
        inner_radius = 4.6 if (cx, cy) == (53.0, 52.5) else 3.5
        inner_block, e_value = circular_wall_gcode(cx, cy, inner_radius, e_value, segments=32, role="Inner wall")
        hole_blocks.extend([outer_block, inner_block])
    return "\n".join(
        [
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G90",
            "M82",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            *hole_blocks,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 102",
            "",
        ]
    )


def rectangle_wall_gcode(x0: float, y0: float, x1: float, y1: float, e_start: float, role: str) -> tuple[str, float]:
    lines = [f"G0 X{x0:.3f} Y{y0:.3f} F9000", f";TYPE:{role}"]
    e_value = e_start
    for x, y in ((x1, y0), (x1, y1), (x0, y1), (x0, y0)):
        e_value += 1.0
        lines.append(f"G1 X{x:.3f} Y{y:.3f} E{e_value:.4f} F1800")
    return "\n".join(lines), e_value


def synthetic_pillars_and_pegs_gcode() -> str:
    """Two 30 x 60 mm pillars with three 6 mm pegs standing in the 20 mm gap between them, each
    island with its outer wall and an inner wall, as Tinman prints them. A peg is not a hole: an orbit
    around one runs through the air and across both pillars."""
    e_value = 0.0
    lines: list[str] = []
    for z in (0.2, 0.4, 0.6, 0.8):
        lines.extend([";LAYER_CHANGE", f";Z:{z:.1f}", ";HEIGHT:0.2", "G90", "M82"])
        for x0 in (0.0, 50.0):
            block, e_value = rectangle_wall_gcode(x0, 0.0, x0 + 30.0, 60.0, e_value, "Outer wall")
            lines.append(block)
            block, e_value = rectangle_wall_gcode(x0 + 0.45, 0.45, x0 + 29.55, 59.55, e_value, "Inner wall")
            lines.append(block)
        for cy in (12.0, 30.0, 48.0):
            block, e_value = circular_wall_gcode(40.0, cy, 2.8, e_value, segments=32, role="Outer wall")
            lines.append(block)
            block, e_value = circular_wall_gcode(40.0, cy, 2.35, e_value, segments=32, role="Inner wall")
            lines.append(block)
    lines.extend(
        [
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_line_width = 0.8",
            "",
        ]
    )
    return "\n".join(lines)


def synthetic_narrow_islands_gcode() -> str:
    """Two 1 mm wide islands: the perimeter inset leaves nothing of either."""
    e_value = 0.0
    lines = [";LAYER_CHANGE", ";Z:0.2", ";HEIGHT:0.2", "G90", "M82"]
    for x0 in (0.0, 10.0):
        block, e_value = rectangle_wall_gcode(x0, 0.0, x0 + 1.0, 60.0, e_value, "Outer wall")
        lines.append(block)
    lines.extend(
        [
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "",
        ]
    )
    return "\n".join(lines)


def synthetic_no_fiber_area_gcode(area: str) -> str:
    """A 200 x 60 mm plate with one inner wall, and `area` as the slicer writes a "No fiber" area."""
    lines = [";LAYER_CHANGE", ";Z:0.2", ";HEIGHT:0.2", "G90", "M82"]
    if area:
        lines.append(area)
    outer, e_value = rectangle_wall_gcode(0.0, 0.0, 200.0, 60.0, 0.0, "Outer wall")
    inner, e_value = rectangle_wall_gcode(1.0, 1.0, 199.0, 59.0, e_value, "Inner wall")
    lines.extend(
        [
            outer,
            inner,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "",
        ]
    )
    return "\n".join(lines)


def synthetic_windows_gcode(settings: str) -> str:
    """Two 120 x 80 mm frames, 20 mm apart, each with two 40 x 50 mm windows 10 mm apart. The loops
    around the right-hand windows start on the far side, so travels to them cross a window."""
    e_value = 0.0
    lines = [";LAYER_CHANGE", ";Z:0.2", ";HEIGHT:0.2", "G90", "M82"]
    for x0 in (0.0, 140.0):
        for outer, inner in (
            ((0.0, 0.0, 120.0, 80.0), (0.45, 0.45, 119.55, 79.55)),
            ((15.0, 15.0, 55.0, 65.0), (14.55, 14.55, 55.45, 65.45)),
            ((65.0, 65.0, 105.0, 15.0), (64.55, 65.45, 105.45, 14.55)),
        ):
            for role, (left, front, right, back) in (("Outer wall", outer), ("Inner wall", inner)):
                block, e_value = rectangle_wall_gcode(x0 + left, front, x0 + right, back, e_value, role)
                lines.append(block)
    lines.extend(
        [
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            settings,
            "",
        ]
    )
    return "\n".join(lines)


def travels_between_routes(gcode: str) -> list[list[tuple[float, float, float]]]:
    """The X, Y, Z points of each fibre travel, from the end of a route to the start of the next."""
    travels: list[list[tuple[float, float, float]]] = []
    current: list[tuple[float, float, float]] | None = None
    x = y = z = 0.0
    for line in gcode.splitlines():
        if line.startswith("T") or line == "; ORCA_CODEX_FIBER_PRIME_END":
            current = None  # the first route after a tool change
        elif line == "M1002":
            current = [(x, y, z)]
        elif line.startswith("M1001") and current:
            travels.append(current)
            current = None
        elif line.startswith(("G0 ", "G1 ")):
            values = planner.parse_params(line.split(";", 1)[0])
            x, y, z = values.get("X", x), values.get("Y", y), values.get("Z", z)
            if current:
                current.append((x, y, z))
    return travels


def synthetic_by_object_gcode() -> str:
    """Two 60 mm squares printed by object, three 0.2 mm layers each: Z drops back to 0.2 for the second."""
    e_value = 0.0
    lines: list[str] = []
    for x0 in (0.0, 100.0):
        for z in (0.2, 0.4, 0.6):
            lines.extend([";LAYER_CHANGE", f";Z:{z:.1f}", ";HEIGHT:0.2", "G90", "M82"])
            block, e_value = rectangle_wall_gcode(x0, 0.0, x0 + 60.0, 60.0, e_value, "Outer wall")
            lines.append(block)
            block, e_value = rectangle_wall_gcode(x0 + 0.45, 0.45, x0 + 59.55, 59.55, e_value, "Inner wall")
            lines.append(block)
    lines.extend(
        [
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_slow_length = 10",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_composite_plastic_multiplier = 0.8",
            "; layer_height = 0.2",
            "; print_sequence = by object",
            "",
        ]
    )
    return "\n".join(lines)


def synthetic_serrated_hole_gcode() -> str:
    """A 100 mm plate with one serrated 12 mm hole: its outer wall zigzags between radius 5.4 and 6,
    so it is longer (about 43 mm) than the smooth inner wall around it (radius 6.45, 40.5 mm)."""
    import math

    e_value = 0.0
    plate, e_value = rectangle_wall_gcode(0.0, 0.0, 100.0, 100.0, e_value, "Outer wall")
    teeth = [
        (50.0 + (5.4 if index % 2 else 6.0) * math.cos(2.0 * math.pi * index / 40),
         50.0 + (5.4 if index % 2 else 6.0) * math.sin(2.0 * math.pi * index / 40))
        for index in range(41)
    ]
    serrated = [f"G0 X{teeth[0][0]:.3f} Y{teeth[0][1]:.3f} F9000", ";TYPE:Outer wall"]
    for x, y in teeth[1:]:
        e_value += 0.1
        serrated.append(f"G1 X{x:.3f} Y{y:.3f} E{e_value:.4f} F1800")
    inner, e_value = circular_wall_gcode(50.0, 50.0, 6.45, e_value, segments=48, role="Inner wall")
    return "\n".join(
        [
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G90",
            "M82",
            plate,
            *serrated,
            inner,
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "",
        ]
    )


def synthetic_internal_void_stitch_gear_gcode() -> str:
    centers = [
        (50.0, 50.0),
        (80.0, 50.0),
        (65.0, 75.981),
        (35.0, 75.981),
        (20.0, 50.0),
        (35.0, 24.019),
        (65.0, 24.019),
    ]
    e_value = 0.0
    lines: list[str] = []
    for layer_index, z in enumerate((0.2, 0.4, 0.6, 0.8, 1.0, 1.2)):
        e_value += 1.0
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z:.1f}",
                ";HEIGHT:0.2",
                "G90",
                "M82",
                "G0 X0 Y0 F9000",
                ";TYPE:Outer wall",
                f"G1 X100 Y0 E{e_value:.4f} F1800",
            ]
        )
        for point in ((100.0, 100.0), (0.0, 100.0), (0.0, 0.0)):
            e_value += 1.0
            lines.append(f"G1 X{point[0]:.3f} Y{point[1]:.3f} E{e_value:.4f}")
        for cx, cy in centers:
            outer_radius = 4.0 if (cx, cy) == (50.0, 50.0) else 2.7
            outer_block, e_value = circular_wall_gcode(cx, cy, outer_radius, e_value, segments=32, role="Outer wall")
            inner_radius = 4.6 if (cx, cy) == (50.0, 50.0) else 3.5
            inner_block, e_value = circular_wall_gcode(cx, cy, inner_radius, e_value, segments=32, role="Inner wall")
            lines.extend([outer_block, inner_block])
        if layer_index == 0:
            lines.extend(
                [
                    "; fiber_generate_perimeters = 1",
                    "; fiber_generate_infill = 0",
                    "; fiber_reinforcement_mode = heavy",
                    "; fiber_cut_distance = 58",
                    "; fiber_restart_length = 55",
                    "; fiber_start_length = 15",
                    "; fiber_slow_length = 10",
                    "; fiber_min_radius = 12",
                    "; fiber_diameter = 0.25",
                    "; fiber_feed_factor = 0.8",
                    "; fiber_linear_density = 102",
                ]
            )
    lines.append("")
    return "\n".join(lines)


def synthetic_alternating_hole_family_gcode() -> str:
    centers = [
        (50.0, 50.0),
        (25.0, 80.0),
        (75.0, 80.0),
        (25.0, 20.0),
        (75.0, 20.0),
    ]
    e_value = 0.0
    lines: list[str] = []
    for layer_index, z in enumerate((0.2, 0.4, 0.6)):
        e_value += 1.0
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z:.1f}",
                ";HEIGHT:0.2",
                "G90",
                "M82",
                "G0 X0 Y0 F9000",
                ";TYPE:Outer wall",
                f"G1 X100 Y0 E{e_value:.4f} F1800",
            ]
        )
        for point in ((100.0, 100.0), (0.0, 100.0), (0.0, 0.0)):
            e_value += 1.0
            lines.append(f"G1 X{point[0]:.3f} Y{point[1]:.3f} E{e_value:.4f}")
        for cx, cy in centers:
            block, e_value = circular_inner_wall_gcode(cx, cy, 13.0, e_value, segments=48)
            lines.append(block)
        if layer_index == 0:
            lines.extend(
                [
                    "; fiber_generate_perimeters = 1",
                    "; fiber_generate_infill = 0",
                    "; fiber_reinforcement_mode = medium",
                    "; fiber_cut_distance = 58",
                    "; fiber_restart_length = 55",
                    "; fiber_start_length = 15",
                    "; fiber_slow_length = 10",
                    "; fiber_min_radius = 12",
                    "; fiber_diameter = 0.25",
                    "; fiber_feed_factor = 0.8",
                    "; fiber_linear_density = 102",
                ]
            )
    lines.append("")
    return "\n".join(lines)


def synthetic_radial_small_gear_hole_gcode() -> str:
    centers = [
        (50.0, 50.0),
        (80.0, 50.0),
        (65.0, 75.981),
        (35.0, 75.981),
        (20.0, 50.0),
        (35.0, 24.019),
        (65.0, 24.019),
    ]
    e_value = 0.0
    lines: list[str] = []
    for layer_index, z in enumerate((0.2, 0.4, 0.6)):
        e_value += 1.0
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z:.1f}",
                ";HEIGHT:0.2",
                "G90",
                "M82",
                "G0 X0 Y0 F9000",
                ";TYPE:Outer wall",
                f"G1 X100 Y0 E{e_value:.4f} F1800",
            ]
        )
        for point in ((100.0, 100.0), (0.0, 100.0), (0.0, 0.0)):
            e_value += 1.0
            lines.append(f"G1 X{point[0]:.3f} Y{point[1]:.3f} E{e_value:.4f}")
        for cx, cy in centers:
            block, e_value = circular_inner_wall_gcode(cx, cy, 12.4, e_value, segments=48)
            lines.append(block)
        if layer_index == 0:
            lines.extend(
                [
                    "; fiber_generate_perimeters = 1",
                    "; fiber_generate_infill = 0",
                    "; fiber_reinforcement_mode = medium",
                    "; fiber_cut_distance = 58",
                    "; fiber_restart_length = 55",
                    "; fiber_start_length = 15",
                    "; fiber_slow_length = 10",
                    "; fiber_min_radius = 12",
                    "; fiber_diameter = 0.25",
                    "; fiber_feed_factor = 0.8",
                    "; fiber_linear_density = 102",
                ]
            )
    lines.append("")
    return "\n".join(lines)


def synthetic_fiberseek_contract_gcode() -> str:
    return "\n".join(
        [
            "; TINMAN_FIBRESEEK_PREFLIGHT_V1",
            "; Generated with Tinman; OEM metadata wire format only, not a Rocket slice",
            "; Metadata compatibility: FibreSeek Rocket Slicer v1.4 on Tinman export",
            "; PRINTING_MODE: Plastic and Composite",
            "; Preflight temperature: M109 S271 T0",
            "; Preflight temperature: M109 S260 T1",
            "; Preflight temperature: M190 S80",
            "; Preflight temperature: M141 S0",
            ";FLAVOR:Marlin",
            "; nozzle_temperature = 260,275",
            "; nozzle_temperature_initial_layer = 260,275",
            "; hot_plate_temp_initial_layer = 80",
            "; chamber_temperature = 35",
            "M104 S260",
            "M140 S80",
            "G21",
            "G90",
            "M83",
            "G92 E0",
            "M190 S80",
            "T0",
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            ";LAYER_CHANGE",
            ";Z:0.4",
            ";HEIGHT:0.2",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_min_radius = 12",
            "; fiber_diameter = 0.25",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 102",
            # FibreSeek's Seeker 3 values: its cut G-code and extended contact radius, the materials'
            # standby temperatures, and the composite's retraction as Orca settings, with filament
            # overrides on top of the printer's values.
            "; fiber_composite_plastic_multiplier = 0.8",
            "; fiber_cut_gcode = M2800\\nM400\\n;CUT DISTANCE 54.8",
            "; fiber_nozzle_contact_radius_extended = 1.8",
            "; fiber_nozzle_temperature_standby = 120,150",
            "; filament_map = 1,2",
            "; retraction_length = 1,1",
            "; retract_restart_extra = -1,-1",
            "; retract_length_toolchange = 10,10",
            "; filament_retract_length_toolchange = nil,5",
            "; retract_restart_extra_toolchange = 0,-1",
            "; retraction_speed = 30,30",
            "; filament_retraction_speed = 20,10",
            "; printable_area = 0x0,305x0,305x305,0x305",
            "M106 S0",
            ";TYPE:Custom",
            "; filament end gcode",
            "M106 S0",
            "G0 X300 Y280 F9000",
            "; EXECUTABLE_BLOCK_END",
            "; CONFIG_BLOCK_START",
            "",
        ]
    )


def synthetic_bad_fiberseek_process_gcode() -> str:
    return "\n".join(
        [
            "; print_settings_id = 0.08mm Extra Fine @MyMarlin - Copy",
            "; printer_settings_id = FibreSeek Seeker 3 - Codex",
            "; printer_model = SEEKER 3",
            "; filament_type = PETG;CFC",
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 1",
            "; fiber_reinforcement_mode = heavy",
            # Synthetic strand data for material 2, the composite.
            "; fiber_diameter = 0,0.3",
            "; fiber_feed_factor = 0,0.8",
            "; fiber_linear_density = 0,90",
            "G90",
            "M82",
            ";LAYER_CHANGE",
            ";Z:0.2",
            ";HEIGHT:0.2",
            "G0 X0 Y0 F9000",
            ";TYPE:Outer wall",
            "G1 X100 Y0 E1 F1800",
            "G1 X100 Y100 E2",
            "G1 X0 Y100 E3",
            "G1 X0 Y0 E4",
        ]
    ) + "\n"


def synthetic_layup_payload_gcode() -> str:
    payload = {
        "z_bands": [
            {"name": "off_layer", "from_layer": 1, "to_layer": 1, "enabled": False},
            {
                "name": "tetra_layer",
                "from_layer": 2,
                "to_layer": 2,
                "mode": "heavy",
                "perimeters": False,
                "infill": True,
                "pattern": "tetragrid",
                "spacing": 32,
                "infill_routes_per_layer": 80,
            },
        ]
    }
    lines = ["G90", "M82"]
    e_value = 0.0
    for z in (0.2, 0.4):
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z}",
                ";HEIGHT:0.2",
                "G0 X0 Y0 F9000",
                ";TYPE:Outer wall",
            ]
        )
        for x, y in ((120, 0), (120, 120), (0, 120), (0, 0)):
            e_value += 1.0
            lines.append(f"G1 X{x} Y{y} E{e_value:.4f} F1800")
    lines.extend(
        [
            "; fiber_generate_perimeters = 0",
            "; fiber_generate_infill = 1",
            "; fiber_reinforcement_mode = heavy",
            # Synthetic strand data: the planner has no built-in fibre diameter.
            "; fiber_diameter = 0.3",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 90",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_infill_source_policy = generated_ribs",
            "; fiber_min_route_length = 55",
            "; fiber_mechanical_min_route_length = 55",
            f"; fiber_reinforcement_payload = {json.dumps(payload, separators=(',', ':'))}",
        ]
    )
    return "\n".join(lines) + "\n"


def synthetic_layup_ui_gcode() -> str:
    payload = {
        "layup_bands": [
            {
                "name": "UI Shell",
                "from_layer": 1,
                "to_layer": 1,
                "mode": "light",
                "pattern": "rhombic",
                "perimeters": True,
                "infill": False,
                "priority": 101,
            },
            {
                "name": "UI Core",
                "from_layer": 2,
                "to_layer": 2,
                "mode": "heavy",
                "pattern": "tetragrid",
                "perimeters": False,
                "infill": True,
                "spacing": 32,
                "max_routes_per_layer": 80,
                "priority": 102,
            },
        ]
    }
    lines = ["G90", "M82"]
    e_value = 0.0
    for z in (0.2, 0.4):
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z}",
                ";HEIGHT:0.2",
                "G0 X0 Y0 F9000",
                ";TYPE:Outer wall",
            ]
        )
        for x, y in ((120, 0), (120, 120), (0, 120), (0, 0)):
            e_value += 1.0
            lines.append(f"G1 X{x} Y{y} E{e_value:.4f} F1800")
    lines.extend(
        [
            "; fiber_generate_perimeters = 0",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = light",
            # Synthetic strand data: the planner has no built-in fibre diameter.
            "; fiber_diameter = 0.3",
            "; fiber_feed_factor = 0.8",
            "; fiber_linear_density = 90",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_infill_source_policy = generated_ribs",
            "; fiber_min_route_length = 55",
            "; fiber_mechanical_min_route_length = 55",
            f"; fiber_reinforcement_payload = {json.dumps(payload, separators=(',', ':'))}",
        ]
    )
    return "\n".join(lines) + "\n"


def synthetic_fan_schedule_gcode() -> str:
    lines = ["G90", "M82"]
    e_value = 0.0
    for z in (0.2, 0.4, 0.6, 0.8, 1.0):
        lines.extend(
            [
                ";LAYER_CHANGE",
                f";Z:{z}",
                ";HEIGHT:0.2",
                "G0 X0 Y0 F9000",
                # The plastic nozzle's fan: off for the first layers, then 40%.
                *(["M106 P1 S102"] if z == 0.6 else []),
                ";TYPE:Outer wall",
            ]
        )
        for x, y in ((100, 0), (100, 100), (0, 100), (0, 0)):
            e_value += 1.0
            lines.append(f"G1 X{x} Y{y} E{e_value:.4f} F1800")
    lines.extend(
        [
            "; print_settings_id = 0.20mm Plastic + Continuous Fiber Heavy @FibreSeek Seeker 3 0.4+0.7 nozzle",
            "; filament_type = PETG;CFC",
            "; fan_min_speed = 0,80",
            "; fiber_generate_perimeters = 1",
            "; fiber_generate_infill = 0",
            "; fiber_reinforcement_mode = heavy",
            "; fiber_cut_distance = 58",
            "; fiber_restart_length = 55",
            "; fiber_start_length = 15",
            "; fiber_slow_length = 10",
            "; fiber_diameter = 0,0.25",
            "; fiber_feed_factor = 0,0.8",
            "; fiber_linear_density = 0,102",
        ]
    )
    return "\n".join(lines) + "\n"


def route_center(route: planner.FiberRoute) -> tuple[float, float]:
    center = planner.route_spatial_center(route.points)
    if center is None:
        raise SystemExit(f"Route has no measurable center: {route}")
    return center


def default_planner_args(**overrides: object) -> SimpleNamespace:
    values = {
        "angles": None,
        "fiber_reinforcement_mode": None,
        "fiber_generate_perimeters": None,
        "fiber_generate_infill": None,
        "fiber_infill_pattern": None,
        "fiber_infill_source": None,
        "spacing": None,
        "density": None,
        "fiber_seam_position": None,
        "fiber_seam_angle": None,
        "layer_step": None,
        "fiber_start_layer": None,
        "min_route_length": None,
        "line_width": None,
        "perimeter_inset": None,
        "infill_inset": None,
        "fiber_print_speed": None,
        "fiber_start_speed": None,
        "max_routes_per_layer": 200,
        "fiber_routes_per_cut": None,
        "no_perimeters": False,
        "no_infill": False,
    }
    values.update(overrides)
    return SimpleNamespace(**values)


def require_in_order(text: str, needles: list[str]) -> None:
    cursor = -1
    for needle in needles:
        index = text.find(needle, cursor + 1)
        if index < 0:
            raise SystemExit(f"Missing expected G-code fragment: {needle}")
        cursor = index


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--keep-gcode", type=Path, help="Optional path to keep the generated fixture.")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmpdir:
        fixture = Path(tmpdir) / "pocket_fixture.gcode"
        fixture.write_text(SYNTHETIC_GCODE, encoding="utf-8")
        if args.keep_gcode:
            args.keep_gcode.parent.mkdir(parents=True, exist_ok=True)
            args.keep_gcode.write_text(SYNTHETIC_GCODE, encoding="utf-8")

        parsed = planner.parse_gcode(fixture)
        cfg = planner.planner_config(
            parsed,
            SimpleNamespace(
                angles="0,90",
                fiber_reinforcement_mode=None,
                fiber_generate_perimeters=None,
                fiber_generate_infill=None,
                fiber_infill_pattern=None,
                fiber_infill_source="generated-ribs",
                spacing=10.0,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=1.0,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        routes, skipped = planner.plan_routes(parsed, cfg)

        # New native exports keep process fiber metadata separate from the
        # filament vector settings; legacy files above still use fiber_*.
        canonical_fixture = Path(tmpdir) / "canonical_metadata.gcode"
        canonical_fixture.write_text(
            SYNTHETIC_GCODE
            + "; fiber_diameter = 0\n; fiber_linear_density = 0\n"
            + "; continuous_fiber_diameter = 0.31\n"
            + "; continuous_fiber_linear_density = 125\n",
            encoding="utf-8",
        )
        canonical_cfg = planner.planner_config(planner.parse_gcode(canonical_fixture), default_planner_args())
        if canonical_cfg.fiber_diameter != 0.31 or canonical_cfg.fiber_linear_density != 125:
            raise SystemExit("Canonical process fiber metadata was lost to filament vector defaults")
        if cfg.fiber_diameter != 0.25 or cfg.fiber_linear_density != 102:
            raise SystemExit("Legacy fiber metadata compatibility was lost")

        # "0" means not set: an unset project value falls back to the composite's own data.
        unset_fixture = Path(tmpdir) / "unset_metadata.gcode"
        unset_fixture.write_text(
            SYNTHETIC_GCODE + "; continuous_fiber_diameter = 0\n; continuous_fiber_linear_density = 0\n",
            encoding="utf-8",
        )
        unset_cfg = planner.planner_config(planner.parse_gcode(unset_fixture), default_planner_args())
        if unset_cfg.fiber_diameter != 0.25 or unset_cfg.fiber_linear_density != 102:
            raise SystemExit("An unset continuous_fiber_* value masked the composite's strand data")
        # Linear density is g/km; a value below 1 is the setting's earlier g/m label.
        grams_per_meter = Path(tmpdir) / "grams_per_meter.gcode"
        grams_per_meter.write_text(SYNTHETIC_GCODE.replace("; fiber_linear_density = 102", "; fiber_linear_density = 0.102"),
                                   encoding="utf-8")
        if abs(planner.planner_config(planner.parse_gcode(grams_per_meter), default_planner_args()).fiber_linear_density - 102) > 1e-9:
            raise SystemExit("A g/m linear density was not converted to g/km")
        # Per-material values are read at the composite's slot (the first CFC), as in C++.
        def three_materials(factors: str) -> Path:
            fixture = Path(tmpdir) / "three_materials.gcode"
            fixture.write_text(
                SYNTHETIC_GCODE
                + "; print_settings_id = 0.20mm Plastic + Continuous Fiber Medium @FibreSeek Seeker 3 0.4+0.7 nozzle\n"
                + "; filament_type = PCTG;CFC;CFC\n; fiber_diameter = 0,0.25,0.3\n"
                "; fiber_linear_density = 0,102,90\n; fiber_feed_factor = " + factors + "\n",
                encoding="utf-8",
            )
            return fixture
        conflicting = planner.planner_config(planner.parse_gcode(three_materials("0,0.8,0.6")), default_planner_args())
        if abs(conflicting.fiber_feed_factor - 0.8) > 1e-9 or conflicting.fiber_diameter != 0.25:
            raise SystemExit("The strand data was not taken from material 2, the composite")
        try:
            planner.planner_config(planner.parse_gcode(three_materials("0,0,0.6")), default_planner_args())
        except SystemExit as error:
            if "Composite plastic multiplier" not in str(error):
                raise
        else:
            raise SystemExit("Another material's feed factor was used for an unset composite")

        # No feed factor: the planner stops instead of guessing one.
        no_factor = Path(tmpdir) / "no_feed_factor.gcode"
        no_factor.write_text(SYNTHETIC_GCODE.replace("; fiber_feed_factor = 0.8\n", ""), encoding="utf-8")
        try:
            planner.planner_config(planner.parse_gcode(no_factor), default_planner_args())
        except SystemExit as error:
            if "Composite plastic multiplier" not in str(error):
                raise
        else:
            raise SystemExit("A missing fiber feed factor was not reported")

        material_payload = {
            "material_tuning": {
                # Synthetic values: this checks material selection and the
                # heavy-mode override, not real material limits.
                "PA-CF + X-CCF": {
                    "default": {
                        "min_radius": 11,
                        "max_arc_segment_length": 2.5,
                        "start_length": 14,
                        "slow_length": 9,
                        "normal_max_speed": 28,
                        "finish_max_speed": 14,
                        "min_route_length": 60,
                        "perimeter_min_route_length": 60,
                    },
                    "heavy": {
                        "max_arc_segment_length": 1.5,
                        "slow_length": 7,
                        "normal_max_speed": 16,
                    },
                }
            }
        }
        material_fixture = Path(tmpdir) / "material_tuning_fixture.gcode"
        material_fixture.write_text(
            SYNTHETIC_GCODE
            + "; fiber_source_material_id = tinmanx1-fs3-pa-cf-x-ccf\n"
            + "; fiber_plastic_type = PA-CF\n"
            + "; fiber_name = X-CCF Carbon fiber 0.25 mm\n"
            + f"; fiber_reinforcement_payload = {json.dumps(material_payload, separators=(',', ':'))}\n",
            encoding="utf-8",
        )
        material_cfg = planner.planner_config(planner.parse_gcode(material_fixture), default_planner_args())
        if material_cfg.material_tuning_name != "PA-CF + X-CCF":
            raise SystemExit(f"PA-CF material tuning was not selected: {material_cfg.material_tuning_name!r}")
        if material_cfg.max_arc_segment_length != 1.5 or material_cfg.slow_length != 7:
            raise SystemExit(
                "PA-CF material tuning did not apply arc/slow-length overrides: "
                f"arc={material_cfg.max_arc_segment_length}, slow={material_cfg.slow_length}"
            )
        if round(material_cfg.fiber_feedrate / 60.0, 3) != 16:
            raise SystemExit(f"PA-CF material tuning did not apply route speed: {material_cfg.fiber_feedrate / 60.0}")

        expected_pattern_angles = {
            "rhombic": {45, 135},
            "isogrid": {0, 60, 120},
            "anisogrid": {0, 45, 135},
            "tetragrid": {0, 45, 90, 135},
        }
        pattern_polygon = Polygon([(0, 0), (120, 0), (120, 120), (0, 120)])
        pattern_layer = planner.LayerGeometry(index=0, z=0.2, height=0.2)
        solid_layer_0_cfg = planner.PlannerConfig(
            pattern="solid",
            angles=planner.angles_for_pattern("solid", None),
            infill_spacing=40.0,
            min_route_length=1.0,
        )
        solid_layer_1_cfg = planner.PlannerConfig(
            pattern="solid",
            angles=planner.angles_for_pattern("solid", None),
            infill_spacing=40.0,
            min_route_length=1.0,
        )
        solid_layer_0_angles = {int(round(route.angle or 0.0)) for route in planner.clipped_infill_routes(pattern_layer, pattern_polygon, solid_layer_0_cfg)}
        solid_layer_1_angles = {
            int(round(route.angle or 0.0))
            for route in planner.clipped_infill_routes(
                planner.LayerGeometry(index=1, z=0.4, height=0.2),
                pattern_polygon,
                solid_layer_1_cfg,
            )
        }
        if solid_layer_0_angles != {0} or solid_layer_1_angles != {90}:
            raise SystemExit(f"Solid generated-rib pattern should alternate single-family layers: {solid_layer_0_angles}, {solid_layer_1_angles}")
        for pattern_name, expected_angles in expected_pattern_angles.items():
            pattern_cfg = planner.PlannerConfig(
                pattern=pattern_name,
                angles=planner.angles_for_pattern(pattern_name, None),
                infill_spacing=40.0,
                min_route_length=1.0,
            )
            pattern_routes = planner.clipped_infill_routes(pattern_layer, pattern_polygon, pattern_cfg)
            got_angles = {int(round(route.angle or 0.0)) for route in pattern_routes}
            if got_angles != expected_angles:
                raise SystemExit(f"{pattern_name} generated-rib angles collapsed: expected {expected_angles}, got {got_angles}")

        density_angle_cfg = planner.planner_config(
            parsed,
            default_planner_args(
                angles="30,120",
                density=25.0,
                line_width=1.0,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="0",
                fiber_generate_infill="1",
                fiber_infill_pattern="tetragrid",
                fiber_infill_source="generated-ribs",
                layer_step=1,
                min_route_length=1.0,
                max_routes_per_layer=200,
            ),
        )
        if abs(density_angle_cfg.infill_spacing - 4.0) > 0.001:
            raise SystemExit(f"Fiber density did not derive expected 4.0 mm spacing: {density_angle_cfg.infill_spacing}")
        if density_angle_cfg.angles != [30.0, 120.0]:
            raise SystemExit(f"Fiber angle override was not preserved: {density_angle_cfg.angles}")
        density_angle_routes, _ = planner.plan_routes(parsed, density_angle_cfg)
        density_angle_got = {
            int(round(route.angle or 0.0))
            for route in density_angle_routes
            if route.kind == "infill_chord"
        }
        if density_angle_got != {30, 120}:
            raise SystemExit(f"Generated ribs did not use explicit fiber angles: {density_angle_got}")

        seam_cfg = planner.planner_config(
            parsed,
            default_planner_args(
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_seam_position="aligned",
                fiber_seam_angle=90.0,
                min_route_length=1.0,
            ),
        )
        seam_routes, _ = planner.plan_routes(parsed, seam_cfg)
        seam_closed_routes = [route for route in seam_routes if planner.path_is_closed(route.points)]
        if not seam_closed_routes:
            raise SystemExit("No closed route available for fiber seam placement smoke.")
        seam_route = seam_closed_routes[0]
        seam_center = planner.route_spatial_center(seam_route.points)
        if seam_center is None or seam_route.points[0][1] < seam_center[1]:
            raise SystemExit(f"Aligned fiber seam did not rotate route toward 90 degrees: start={seam_route.points[0]}, center={seam_center}")
        if "fiber_seam_aligned" not in seam_route.warnings:
            raise SystemExit(f"Aligned fiber seam route missing warning marker: {seam_route.warnings}")

        short_pocket_fixture = Path(tmpdir) / "short_pocket_fixture.gcode"
        short_pocket_fixture.write_text(SYNTHETIC_SHORT_POCKET_GCODE, encoding="utf-8")
        short_pocket_parsed = planner.parse_gcode(short_pocket_fixture)
        short_pocket_cfg = planner.planner_config(
            short_pocket_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        short_pocket_routes, short_pocket_skipped = planner.plan_routes(short_pocket_parsed, short_pocket_cfg)

        too_short_cut_window_fixture = Path(tmpdir) / "too_short_cut_window_fixture.gcode"
        too_short_cut_window_fixture.write_text(SYNTHETIC_TOO_SHORT_CUT_WINDOW_GCODE, encoding="utf-8")
        too_short_cut_window_parsed = planner.parse_gcode(too_short_cut_window_fixture)
        too_short_cut_window_cfg = planner.planner_config(
            too_short_cut_window_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        too_short_cut_window_cfg.hole_reinforcement_routes_per_layer = 0
        too_short_cut_window_routes, too_short_cut_window_skipped = planner.plan_routes(
            too_short_cut_window_parsed,
            too_short_cut_window_cfg,
        )

        close_hole_fixture = Path(tmpdir) / "close_hole_cluster_fixture.gcode"
        close_hole_fixture.write_text(synthetic_close_hole_cluster_gcode(), encoding="utf-8")
        close_hole_parsed = planner.parse_gcode(close_hole_fixture)
        close_hole_cfg = planner.planner_config(
            close_hole_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        close_hole_routes, close_hole_skipped = planner.plan_routes(close_hole_parsed, close_hole_cfg)

        legal_hole_fixture = Path(tmpdir) / "legal_small_hole_fixture.gcode"
        legal_hole_fixture.write_text(synthetic_legal_small_hole_gcode(), encoding="utf-8")
        legal_hole_parsed = planner.parse_gcode(legal_hole_fixture)
        legal_hole_cfg = planner.planner_config(
            legal_hole_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        legal_hole_routes, legal_hole_skipped = planner.plan_routes(legal_hole_parsed, legal_hole_cfg)

        tiny_hole_fixture = Path(tmpdir) / "isolated_tiny_hole_fixture.gcode"
        tiny_hole_fixture.write_text(synthetic_isolated_tiny_hole_gcode(), encoding="utf-8")
        tiny_hole_parsed = planner.parse_gcode(tiny_hole_fixture)
        tiny_hole_cfg = planner.planner_config(
            tiny_hole_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        tiny_hole_routes, tiny_hole_skipped = planner.plan_routes(tiny_hole_parsed, tiny_hole_cfg)

        local_cluster_fixture = Path(tmpdir) / "local_hole_cluster_fixture.gcode"
        local_cluster_fixture.write_text(synthetic_local_hole_cluster_gcode(), encoding="utf-8")
        local_cluster_parsed = planner.parse_gcode(local_cluster_fixture)
        local_cluster_cfg = planner.planner_config(
            local_cluster_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        local_cluster_routes, local_cluster_skipped = planner.plan_routes(local_cluster_parsed, local_cluster_cfg)

        internal_void_fixture = Path(tmpdir) / "internal_void_stitch_gear_fixture.gcode"
        internal_void_fixture.write_text(synthetic_internal_void_stitch_gear_gcode(), encoding="utf-8")
        internal_void_parsed = planner.parse_gcode(internal_void_fixture)
        internal_void_cfg = planner.planner_config(
            internal_void_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        internal_void_cfg.perimeter_routes_per_layer = 0
        internal_void_routes, internal_void_skipped = planner.plan_routes(internal_void_parsed, internal_void_cfg)

        alternating_fixture = Path(tmpdir) / "alternating_hole_family_fixture.gcode"
        alternating_fixture.write_text(synthetic_alternating_hole_family_gcode(), encoding="utf-8")
        alternating_parsed = planner.parse_gcode(alternating_fixture)
        alternating_cfg = planner.planner_config(
            alternating_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="medium",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=2,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        alternating_cfg.perimeter_routes_per_layer = 0
        alternating_cfg.hole_reinforcement_routes_per_layer = 3
        alternating_routes, alternating_skipped = planner.plan_routes(alternating_parsed, alternating_cfg)

        alternating_perimeter_cfg = planner.planner_config(
            alternating_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="medium",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=2,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        alternating_perimeter_cfg.perimeter_routes_per_layer = 3
        alternating_perimeter_cfg.hole_reinforcement_routes_per_layer = 0
        alternating_perimeter_routes, alternating_perimeter_skipped = planner.plan_routes(
            alternating_parsed,
            alternating_perimeter_cfg,
        )

        radial_fixture = Path(tmpdir) / "radial_small_gear_hole_fixture.gcode"
        radial_fixture.write_text(synthetic_radial_small_gear_hole_gcode(), encoding="utf-8")
        radial_parsed = planner.parse_gcode(radial_fixture)
        radial_cfg = planner.planner_config(
            radial_parsed,
            SimpleNamespace(
                angles=None,
                fiber_reinforcement_mode="medium",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
                fiber_infill_pattern=None,
                fiber_infill_source=None,
                spacing=None,
                layer_step=1,
                fiber_start_layer=None,
                min_route_length=None,
                line_width=None,
                perimeter_inset=None,
                infill_inset=None,
                fiber_print_speed=None,
                fiber_start_speed=None,
                max_routes_per_layer=200,
                fiber_routes_per_cut=None,
                no_perimeters=False,
                no_infill=False,
            ),
        )
        radial_cfg.perimeter_routes_per_layer = 0
        radial_cfg.hole_reinforcement_routes_per_layer = 3
        radial_routes, radial_skipped = planner.plan_routes(radial_parsed, radial_cfg)

        contract_fixture = Path(tmpdir) / "fiberseek_contract_fixture.gcode"
        contract_fixture.write_text(synthetic_fiberseek_contract_gcode(), encoding="utf-8")
        contract_parsed = planner.parse_gcode(contract_fixture)
        contract_cfg = planner.planner_config(
            contract_parsed,
            default_planner_args(
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
            ),
        )
        contract_routes, contract_skipped = planner.plan_routes(contract_parsed, contract_cfg)
        contract_merged = planner.emit_append_after_layer(contract_parsed, contract_routes, contract_cfg)

        # The same job with fibre perimeters and infill off, as Tinman passes them for a plastic-only
        # process: no routes, so the fibre tool (T0) is never used and must stay cold.
        plastic_only_parsed = planner.parse_gcode(contract_fixture)
        plastic_only_cfg = planner.planner_config(
            plastic_only_parsed,
            default_planner_args(fiber_generate_perimeters="0", fiber_generate_infill="0"),
        )
        plastic_only_routes, _ = planner.plan_routes(plastic_only_parsed, plastic_only_cfg)
        if plastic_only_routes:
            raise SystemExit(f"Plastic-only plan generated {len(plastic_only_routes)} fibre route(s).")
        plastic_only_merged = planner.emit_append_after_layer(plastic_only_parsed, plastic_only_routes, plastic_only_cfg)
        fiber_tool_heating = re.findall(r"^M10[49] S[1-9]\d* T0\b.*$", plastic_only_merged, flags=re.MULTILINE)
        if fiber_tool_heating:
            raise SystemExit(f"Plastic-only plan heats the fibre tool: {fiber_tool_heating}")
        # The printer preheats from the header, which follows the marker: the plan's own temperatures.
        for merged, mode, t0 in ((contract_merged, "Plastic and Composite", 275), (plastic_only_merged, "Plastic Only", 0)):
            header = "\n".join(
                [
                    "; ORCA_CODEX_NATIVE_FIBER_PLANNER_MERGED",
                    "; TINMAN_FIBRESEEK_PREFLIGHT_V1",
                    "; Generated with Tinman; OEM metadata wire format only, not a Rocket slice",
                    "; Metadata compatibility: FibreSeek Rocket Slicer v1.4 on Tinman export",
                    f"; PRINTING_MODE: {mode}",
                    f"; Preflight temperature: M109 S{t0} T0",
                    "; Preflight temperature: M109 S260 T1",
                    "; Preflight temperature: M190 S80",
                    "; Preflight temperature: M141 S35",
                    "",
                ]
            )
            if not merged.startswith(header) or merged.count("; Preflight temperature: ") != 4:
                raise SystemExit(f"The merged file's preheat header is not at its top: {merged[:600]}")
        require_in_order(
            plastic_only_merged,
            [
                "; ORCA_CODEX_FIBERSEEK_MACHINE_CONTRACT_START",
                "SET_TOOL_CORNER_VELOCITY T=0 SCV=1",
                "M140 S80",
                "M141 S35",
                "; ORCA_CODEX_FIBERSEEK_MACHINE_CONTRACT_END",
                "M104 S260 T1 ; set plastic nozzle temperature",
                "T1 ; switch extruder type to:PLASTIC",
                "M109 S260 T1",
                ";LAYER_CHANGE",
            ],
        )

        bad_process_fixture = Path(tmpdir) / "bad_fiberseek_process_fixture.gcode"
        bad_process_fixture.write_text(synthetic_bad_fiberseek_process_gcode(), encoding="utf-8")
        try:
            planner.planner_config(planner.parse_gcode(bad_process_fixture), default_planner_args())
        except SystemExit as exc:
            if "not FibreSeek-compatible" not in str(exc):
                raise
        else:
            raise SystemExit("FibreSeek planner accepted a generic MyMarlin process for a CFC FibreSeek job.")

        # Pegs between two pillars are islands, not holes: no route orbits them, and every route's
        # bead stays on the part.
        pegs_fixture = Path(tmpdir) / "pillars_and_pegs_fixture.gcode"
        pegs_fixture.write_text(synthetic_pillars_and_pegs_gcode(), encoding="utf-8")
        pegs_parsed = planner.parse_gcode(pegs_fixture)
        pegs_cfg = planner.planner_config(
            pegs_parsed,
            default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0", layer_step=1),
        )
        pegs_routes, pegs_skipped = planner.plan_routes(pegs_parsed, pegs_cfg)
        if not pegs_routes:
            raise SystemExit(f"Pillar fixture generated no routes: {pegs_skipped}")
        if any(route.kind.startswith("hole") for route in pegs_routes):
            raise SystemExit(f"Pegs were reinforced as holes: {[route.kind for route in pegs_routes]}")
        for route in pegs_routes:
            part = unary_union(planner.layer_part_regions(pegs_parsed.layers[route.layer_index]))
            off_part = LineString(route.points).buffer(pegs_cfg.fiber_width / 2.0).difference(part.buffer(planner.PART_EDGE_BEYOND_OUTER_WALL))
            if off_part.area > 0.01:
                raise SystemExit(f"A {route.kind} route's bead leaves the part by {off_part.area:.2f} mm2")

        # Islands too narrow for the perimeter inset have no holes to reinforce, and no error.
        narrow_fixture = Path(tmpdir) / "narrow_islands_fixture.gcode"
        narrow_fixture.write_text(synthetic_narrow_islands_gcode(), encoding="utf-8")
        narrow_parsed = planner.parse_gcode(narrow_fixture)
        narrow_cfg = planner.planner_config(
            narrow_parsed,
            default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0", layer_step=1),
        )
        if len(planner.closed_outer_polygons(narrow_parsed.layers[0])) != 2:
            raise SystemExit("The narrow-island fixture lost an island.")
        narrow_routes, _ = planner.plan_routes(narrow_parsed, narrow_cfg)
        if any(route.kind.startswith("hole") for route in narrow_routes):
            raise SystemExit("Narrow islands were given hole routes.")

        # A "No fiber" area cuts the wall route that crosses it: here both long sides, so the ends of
        # the plate keep a route each. Fiber stays where the area has a hole (here, around the whole
        # plate). The comment that carries the area doesn't reach the printed G-code.
        for area, expected_routes in (
            ("", 1),
            ("; NO_FIBER_AREA 80.000,-1.000 120.000,-1.000 120.000,61.000 80.000,61.000", 2),
            ("; NO_FIBER_AREA -20,-20 220,-20 220,80 -20,80 | -10,-10 -10,70 210,70 210,-10", 1),
        ):
            area_fixture = Path(tmpdir) / "no_fiber_area_fixture.gcode"
            area_fixture.write_text(synthetic_no_fiber_area_gcode(area), encoding="utf-8")
            area_parsed = planner.parse_gcode(area_fixture)
            area_cfg = planner.planner_config(
                area_parsed,
                default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0", layer_step=1),
            )
            area_routes, _ = planner.plan_routes(area_parsed, area_cfg)
            area_routes = [route for route in area_routes if route.kind == "perimeter_trace"]
            if len(area_routes) != expected_routes:
                raise SystemExit(f"Expected {expected_routes} wall route(s) with {area or 'no area'}, got {len(area_routes)}.")
            for blocked in area_parsed.layers[0].no_fiber_areas:
                if any(LineString(route.points).distance(blocked) < area_cfg.fiber_width / 2.0 - 1e-3 for route in area_routes):
                    raise SystemExit("A fiber bead enters a no-fiber area.")
            if "NO_FIBER_AREA" in planner.emit_append_after_layer(area_parsed, area_routes, area_cfg):
                raise SystemExit("The no-fiber area comment reached the planned G-code.")

        # Avoid crossing walls keeps the fiber nozzle off the open windows between routes: around them
        # on the part, lifted 1 mm. Off, or past the max detour length, every travel is one straight move.
        windows = [box(x0 + x, 15.0, x0 + x + 40.0, 65.0).buffer(-0.1) for x0 in (0.0, 140.0) for x in (15.0, 65.0)]
        frames = unary_union([box(x0, 0.0, x0 + 120.0, 80.0) for x0 in (0.0, 140.0)]).buffer(0.01).difference(unary_union(windows))
        outputs = {}
        for setting in ("0", "1", "1\n; max_travel_detour_distance = 1%"):
            windows_fixture = Path(tmpdir) / "windows_fixture.gcode"
            windows_fixture.write_text(synthetic_windows_gcode(f"; reduce_crossing_wall = {setting}"), encoding="utf-8")
            windows_output = Path(tmpdir) / "windows_planned.gcode"
            subprocess.run(
                [sys.executable, planner.__file__, "--in-gcode", str(windows_fixture), "--out", str(windows_output),
                 "--emit-mode", "append-after-layer", "--layer-step", "1"],
                check=True, stdout=subprocess.DEVNULL,
            )
            outputs[setting] = windows_output.read_text(encoding="utf-8")
        straight = travels_between_routes(outputs["0"])
        around = travels_between_routes(outputs["1"])
        crossed = [LineString([point[:2] for point in travel]).intersects(unary_union(windows)) for travel in straight]
        if not any(crossed) or all(crossed) or any(len(travel) != 3 for travel in straight):
            raise SystemExit(f"The windowed fixture needs straight travels with and without a window in the way: {straight}")
        if len(around) != len(straight):
            raise SystemExit("Avoiding windows changed the number of fiber routes.")
        for before, after, crosses in zip(straight, around, crossed):
            if before[0] != after[0] or before[-1] != after[-1]:
                raise SystemExit("A travel around a window starts or ends somewhere else.")
            if not crosses:
                if after != before:
                    raise SystemExit("A travel with no window in its way changed.")
                continue
            path = LineString([point[:2] for point in after])
            if path.intersects(unary_union(windows)):
                raise SystemExit(f"The fiber nozzle still crosses a window: {after}")
            same_frame = (before[0][0] < 130.0) == (before[-1][0] < 130.0)
            if same_frame and not frames.covers(path):
                raise SystemExit(f"A travel around a window leaves its part: {after}")
            if any(abs(point[2] - 1.2) > 1e-6 for point in after[1:-1]):
                raise SystemExit(f"A travel around a window is not lifted 1 mm: {after}")
        if travels_between_routes(outputs["1\n; max_travel_detour_distance = 1%"]) != straight:
            raise SystemExit("A detour longer than the max detour length was taken.")

        # Route ends right beside a window or the part's edge, where fiber is laid, on one frame.
        beside = [planner.Point(x, y) for ring in ((0.2, 0.2, 119.8, 79.8), (14.8, 14.8, 55.2, 65.2), (64.8, 14.8, 105.2, 65.2))
                  for edge in [box(*ring).exterior] for x, y in (edge.interpolate(at * 7.3).coords[0] for at in range(int(edge.length / 7.3)))]
        ends = [(point.x, point.y) for point in beside]
        hops = [planner.FiberRoute(0, 0.2, "perimeter_trace", None, [start, end], "Inner wall")
                for shift in (17, 41) for start, end in zip(ends, ends[shift:] + ends[:shift])]
        windows_parsed = planner.parse_gcode(windows_fixture)
        planner.plan_travels_around_windows(
            hops, windows_parsed, planner.PlannerConfig(avoid_crossing_walls=True))
        for previous, route in zip(hops, hops[1:]):
            path = LineString([previous.points[-1], *route.approach, route.points[0]])
            if not frames.covers(path):
                raise SystemExit(f"A travel between routes beside the windows leaves the part: {list(path.coords)}")

        # A serrated hole whose outer wall is longer than the inner wall around it is still a hole:
        # the inner wall encloses it.
        serrated_fixture = Path(tmpdir) / "serrated_hole_fixture.gcode"
        serrated_fixture.write_text(synthetic_serrated_hole_gcode(), encoding="utf-8")
        serrated_parsed = planner.parse_gcode(serrated_fixture)
        serrated_cfg = planner.planner_config(
            serrated_parsed,
            default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0", layer_step=1),
        )
        serrated_routes, serrated_skipped = planner.plan_routes(serrated_parsed, serrated_cfg)
        serrated_hole_routes = [
            route
            for route in serrated_routes
            if "expanded_hole_orbit" in route.warnings
            and abs(route_center(route)[0] - 50.0) < 1.0
            and abs(route_center(route)[1] - 50.0) < 1.0
        ]
        if not serrated_hole_routes:
            raise SystemExit(f"The serrated hole was not reinforced: {[route.kind for route in serrated_routes]} {serrated_skipped}")

        fan_schedule_fixture = Path(tmpdir) / "fiberseek_fan_schedule_fixture.gcode"
        fan_schedule_fixture.write_text(synthetic_fan_schedule_gcode(), encoding="utf-8")
        fan_schedule_parsed = planner.parse_gcode(fan_schedule_fixture)
        fan_schedule_cfg = planner.planner_config(
            fan_schedule_parsed,
            default_planner_args(
                fiber_reinforcement_mode="heavy",
                fiber_generate_perimeters="1",
                fiber_generate_infill="0",
            ),
        )
        fan_schedule_routes, fan_schedule_skipped = planner.plan_routes(fan_schedule_parsed, fan_schedule_cfg)
        fan_schedule_merged = planner.emit_append_after_layer(
            fan_schedule_parsed,
            fan_schedule_routes,
            fan_schedule_cfg,
        )

        layup_fixture = Path(tmpdir) / "layup_payload_fixture.gcode"
        layup_fixture.write_text(synthetic_layup_payload_gcode(), encoding="utf-8")
        layup_parsed = planner.parse_gcode(layup_fixture)
        layup_cfg = planner.planner_config(layup_parsed, default_planner_args())
        layup_routes, layup_skipped = planner.plan_routes(layup_parsed, layup_cfg)

        layup_ui_fixture = Path(tmpdir) / "layup_ui_fixture.gcode"
        layup_ui_fixture.write_text(synthetic_layup_ui_gcode(), encoding="utf-8")
        layup_ui_parsed = planner.parse_gcode(layup_ui_fixture)
        layup_ui_cfg = planner.planner_config(layup_ui_parsed, default_planner_args())
        layup_ui_routes, layup_ui_skipped = planner.plan_routes(layup_ui_parsed, layup_ui_cfg)

    pocket = Polygon([(35, 35), (65, 35), (65, 65), (35, 65)])
    infill_routes = [route for route in routes if route.kind == "infill_chord"]
    if not infill_routes:
        raise SystemExit("No infill routes were generated for the pocket fixture.")

    crossings = [
        route
        for route in infill_routes
        if LineString(route.points).intersection(pocket).length > 1e-6
    ]
    if crossings:
        raise SystemExit(f"{len(crossings)} fiber infill route(s) crossed the pocket void.")

    perimeter_sources = {
        route.source_role
        for route in routes
        if "perimeter" in route.kind or route.source_role in {"Outer wall", "Inner wall"}
    }
    if "Inner wall" not in perimeter_sources:
        raise SystemExit("No continuous-fiber perimeter route was generated around the pocket wall.")

    if len(layup_cfg.layup_bands) != 2 or layup_cfg.layup_payload_warnings:
        raise SystemExit(f"Layup payload was not parsed cleanly: bands={layup_cfg.layup_bands} warnings={layup_cfg.layup_payload_warnings}")
    layup_layers = {route.layer_index for route in layup_routes}
    if layup_layers != {1}:
        raise SystemExit(f"Layup payload should disable layer 0 and reinforce layer 1 only: {layup_layers} skipped={layup_skipped}")
    layup_angles = {int(round(route.angle or 0.0)) for route in layup_routes if route.kind == "infill_chord"}
    if layup_angles != {0, 45, 90, 135}:
        raise SystemExit(f"Layup Tetragrid band did not generate all four angle families: {layup_angles}")
    if layup_skipped.get("layers_skipped_by_layup_band") != 1:
        raise SystemExit(f"Layup disabled layer was not tracked: {layup_skipped}")
    if not all(any(warning == "layup_band_tetra_layer" for warning in route.warnings) for route in layup_routes):
        raise SystemExit("Layup routes did not carry the band warning tag.")

    if len(layup_ui_cfg.layup_bands) != 2:
        raise SystemExit(f"Serialized layup payload did not create two bands: {layup_ui_cfg.layup_bands}")
    layup_ui_by_layer: dict[int, list[planner.FiberRoute]] = {}
    for route in layup_ui_routes:
        layup_ui_by_layer.setdefault(route.layer_index, []).append(route)
    if sorted(layup_ui_by_layer) != [0, 1]:
        raise SystemExit(f"Serialized layup bands should route both fixture layers: {layup_ui_by_layer} skipped={layup_ui_skipped}")
    if not all(any(warning == "layup_band_ui_shell" for warning in route.warnings) for route in layup_ui_by_layer[0]):
        raise SystemExit("Serialized layup band 1 did not tag layer 0 routes.")
    if not all(any(warning == "layup_band_ui_core" for warning in route.warnings) for route in layup_ui_by_layer[1]):
        raise SystemExit("Serialized layup band 2 did not tag layer 1 routes.")
    if not any("perimeter" in route.kind for route in layup_ui_by_layer[0]):
        raise SystemExit("Serialized layup band 1 should have perimeter routes.")
    if any("perimeter" in route.kind for route in layup_ui_by_layer[1]):
        raise SystemExit("Serialized layup band 2 should disable perimeter routes.")
    ui_core_angles = {int(round(route.angle or 0.0)) for route in layup_ui_by_layer[1] if route.kind == "infill_chord"}
    if ui_core_angles != {0, 45, 90, 135}:
        raise SystemExit(f"Serialized layup band 2 did not select Tetragrid generated ribs: {ui_core_angles}")

    minimum_pocket_routes = [
        route
        for route in short_pocket_routes
        if route.kind == "perimeter_trace" and route.source_role == "Inner wall"
    ]
    if len(minimum_pocket_routes) != 2:
        raise SystemExit(f"Expected two minimum pocket perimeter routes, got {len(minimum_pocket_routes)}.")
    if any(route.length + 1e-6 < planner.hardware_min_route_length(short_pocket_cfg) for route in minimum_pocket_routes):
        raise SystemExit("A minimum pocket route did not satisfy the 55 mm route floor.")
    if any(route.length + 1e-6 < planner.standalone_cuttable_min_route_length(short_pocket_cfg) for route in minimum_pocket_routes):
        raise SystemExit("A minimum pocket route did not satisfy the standalone cut-window route floor.")
    if any(route.length >= 90.0 for route in minimum_pocket_routes):
        raise SystemExit("Minimum pocket fixture no longer proves the old 90 mm floor was removed.")
    if short_pocket_skipped.get("short_perimeter_stitched_routes") != 0:
        raise SystemExit(f"Minimum pocket routes should not require stitching at the 55 mm floor: {short_pocket_skipped}")
    # One cut distance: the profile's fiber_cut_distance (58). Before, the planner read 54.8 back
    # from the cut G-code's ;CUT DISTANCE line.
    if abs(short_pocket_cfg.cut_distance - 58.0) > 1e-6:
        raise SystemExit(f"Cut distance should be the profile's fiber_cut_distance: {short_pocket_cfg.cut_distance}")
    if abs(planner.standalone_cuttable_min_route_length(short_pocket_cfg) - 68.0) > 1e-6:
        raise SystemExit(
            f"Unexpected standalone cut-window route floor: "
            f"{planner.standalone_cuttable_min_route_length(short_pocket_cfg)}"
        )

    too_short_cut_window_floor = planner.standalone_cuttable_min_route_length(too_short_cut_window_cfg)
    leaked_cut_window_routes = [
        route
        for route in too_short_cut_window_routes
        if route.length + 1e-6 < too_short_cut_window_floor and route.length + 1e-6 >= planner.hardware_min_route_length(too_short_cut_window_cfg)
    ]
    if leaked_cut_window_routes:
        raise SystemExit(f"Route below the cut-window floor should have been rejected: {leaked_cut_window_routes}")
    extended_cut_window_routes = [
        route
        for route in too_short_cut_window_routes
        if any("cut_window_extended_closed_route" in warning for warning in route.warnings)
    ]
    if not extended_cut_window_routes:
        raise SystemExit(
            "Expected a closed route below the cut-window floor to be extended instead of dropped: "
            f"routes={too_short_cut_window_routes} skipped={too_short_cut_window_skipped}"
        )

    cluster_routes = [route for route in close_hole_routes if route.kind == "hole_cluster_reinforcement_loop"]
    if len(cluster_routes) > 1:
        raise SystemExit(f"Tiny close-hole cluster generated too many connecting halo routes: {len(cluster_routes)}.")
    if cluster_routes:
        cluster_route = cluster_routes[0]
        if "local_hole_cluster_halo" not in cluster_route.warnings:
            raise SystemExit(f"Tiny close-hole cluster used an unsafe halo path: {cluster_route.warnings}")
        xs = [point[0] for point in cluster_route.points]
        ys = [point[1] for point in cluster_route.points]
        if max(max(xs) - min(xs), max(ys) - min(ys)) > 42.0:
            raise SystemExit("Tiny close-hole cluster route grew too large and risks connecting unrelated features.")
    impossible_hole_routes = [route for route in close_hole_routes if route.kind == "hole_reinforcement_loop"]
    if impossible_hole_routes:
        raise SystemExit(f"Tiny holes below bend radius incorrectly generated fiber routes: {len(impossible_hole_routes)}.")

    legal_hole_routes = [route for route in legal_hole_routes if route.kind == "hole_reinforcement_loop"]
    if len(legal_hole_routes) != 1:
        raise SystemExit(f"Expected one legal small-hole reinforcement route, got {len(legal_hole_routes)}.")
    legal_hole_route = legal_hole_routes[0]
    if legal_hole_route.length + 1e-6 < planner.hardware_min_route_length(legal_hole_cfg):
        raise SystemExit("Legal small-hole route did not satisfy the 55 mm route minimum.")
    if any(warning.startswith("hole_reinforcement_") and warning.endswith("x_lap") for warning in legal_hole_route.warnings):
        raise SystemExit(f"Legal small-hole route should not require multi-lap routing at the 55 mm floor: {legal_hole_route.warnings}")
    if legal_hole_skipped.get("hole_reinforcement_routes") != 1:
        raise SystemExit(f"Legal small-hole route was not reported in skipped summary: {legal_hole_skipped}")

    tiny_hole_routes = [route for route in tiny_hole_routes if route.kind == "hole_reinforcement_loop"]
    if len(tiny_hole_routes) != 1:
        raise SystemExit(f"Expected one isolated tiny-hole expanded orbit, got {len(tiny_hole_routes)}.")
    tiny_hole_route = tiny_hole_routes[0]
    if "expanded_hole_orbit" not in tiny_hole_route.warnings:
        raise SystemExit(f"Tiny hole route did not use the expanded orbit path: {tiny_hole_route.warnings}")
    if tiny_hole_route.length + 1e-6 < planner.hardware_min_route_length(tiny_hole_cfg):
        raise SystemExit("Tiny hole expanded orbit did not satisfy the 55 mm route minimum.")

    local_cluster_routes = [route for route in local_cluster_routes if route.kind == "hole_cluster_reinforcement_loop"]
    unsafe_local_cluster_routes = [
        route
        for route in local_cluster_routes
        if "local_hole_cluster_halo" in route.warnings
    ]
    if unsafe_local_cluster_routes:
        raise SystemExit(f"Local cluster halo must stay disabled in production planning, got {len(unsafe_local_cluster_routes)}.")
    unexpected_local_cluster_routes = [
        route
        for route in local_cluster_routes
        if "internal_void_stitch" not in route.warnings
    ]
    if unexpected_local_cluster_routes:
        raise SystemExit(f"Local cluster routes must use internal void stitching: {unexpected_local_cluster_routes}")

    internal_void_stitch_routes = [
        route
        for route in internal_void_routes
        if route.kind == "hole_cluster_reinforcement_loop" and "internal_void_stitch" in route.warnings
    ]
    if not internal_void_stitch_routes:
        raise SystemExit(f"Internal void stitch fixture generated no stitch routes: {internal_void_skipped}")
    unsafe_internal_void_routes = [
        route
        for route in internal_void_routes
        if "local_hole_cluster_halo" in route.warnings
    ]
    if unsafe_internal_void_routes:
        raise SystemExit(f"Internal void fixture emitted unsafe halo routes: {unsafe_internal_void_routes}")
    internal_void_by_layer: dict[int, list[planner.FiberRoute]] = {}
    for route in internal_void_stitch_routes:
        internal_void_by_layer.setdefault(route.layer_index, []).append(route)
        if route.length + 1e-6 < planner.hardware_min_route_length(internal_void_cfg):
            raise SystemExit("Internal void stitch route did not satisfy the 55 mm route minimum.")
    if sorted(internal_void_by_layer) != [0, 1, 2, 3, 4, 5]:
        raise SystemExit(f"Internal void stitch fixture should route all six layers: {sorted(internal_void_by_layer)}")
    internal_void_sectors = {
        warning
        for route in internal_void_stitch_routes
        for warning in route.warnings
        if warning.startswith("internal_void_sector_")
    }
    if len(internal_void_sectors) < 6:
        raise SystemExit(
            f"Internal void stitching did not cover all satellite sectors: "
            f"{sorted(internal_void_sectors)} skipped={internal_void_skipped}"
        )
    if internal_void_skipped.get("internal_void_stitch_routes") != len(internal_void_stitch_routes):
        raise SystemExit(f"Internal void stitch route count was not tracked: {internal_void_skipped}")

    alternating_by_layer: dict[int, list[planner.FiberRoute]] = {}
    for route in alternating_routes:
        if route.kind == "hole_reinforcement_loop":
            alternating_by_layer.setdefault(route.layer_index, []).append(route)
    if sorted(alternating_by_layer) != [0, 2]:
        raise SystemExit(f"Medium alternating fixture should route only layers 0 and 2: {sorted(alternating_by_layer)}")
    layer0_centers = [route_center(route) for route in alternating_by_layer[0]]
    layer2_centers = [route_center(route) for route in alternating_by_layer[2]]
    if len(layer0_centers) != 3 or len(layer2_centers) != 3:
        raise SystemExit(f"Alternating fixture expected three routes per fiber layer: {alternating_by_layer}")

    def has_center(centers: list[tuple[float, float]]) -> bool:
        return any(abs(cx - 50.0) <= 1.0 and abs(cy - 50.0) <= 1.0 for cx, cy in centers)

    def matched_satellite_indexes(
        centers: list[tuple[float, float]],
        expected: list[tuple[float, float]],
    ) -> set[int]:
        matched: set[int] = set()
        for cx, cy in centers:
            if abs(cx - 50.0) <= 1.0 and abs(cy - 50.0) <= 1.0:
                continue
            nearest = min(
                range(len(expected)),
                key=lambda index: (cx - expected[index][0]) ** 2 + (cy - expected[index][1]) ** 2,
            )
            if (cx - expected[nearest][0]) ** 2 + (cy - expected[nearest][1]) ** 2 <= 4.0:
                matched.add(nearest)
        return matched

    if not has_center(layer0_centers) or not has_center(layer2_centers):
        raise SystemExit(f"Alternating fixture did not keep the center hole reinforced: {layer0_centers}, {layer2_centers}")
    alternating_satellite_centers = [(25.0, 80.0), (75.0, 80.0), (25.0, 20.0), (75.0, 20.0)]
    layer0_satellites = matched_satellite_indexes(layer0_centers, alternating_satellite_centers)
    layer2_satellites = matched_satellite_indexes(layer2_centers, alternating_satellite_centers)
    if len(layer0_satellites) != 2 or len(layer2_satellites) != 2 or layer0_satellites & layer2_satellites:
        raise SystemExit(f"Alternating fixture did not select complementary hole families: {layer0_centers}, {layer2_centers}")
    if len(layer0_satellites | layer2_satellites) != len(alternating_satellite_centers):
        raise SystemExit(f"Alternating fixture did not cover all satellite holes: {layer0_centers}, {layer2_centers}")
    if alternating_skipped.get("hole_reinforcement_routes") != 6:
        raise SystemExit(f"Alternating fixture route count was not tracked: {alternating_skipped}")

    alternating_perimeters_by_layer: dict[int, list[planner.FiberRoute]] = {}
    for route in alternating_perimeter_routes:
        if route.kind == "perimeter_trace":
            alternating_perimeters_by_layer.setdefault(route.layer_index, []).append(route)
    if sorted(alternating_perimeters_by_layer) != [0, 2]:
        raise SystemExit(
            f"Medium perimeter alternating fixture should route only layers 0 and 2: "
            f"{sorted(alternating_perimeters_by_layer)}"
        )
    perimeter_layer0_centers = [route_center(route) for route in alternating_perimeters_by_layer[0]]
    perimeter_layer2_centers = [route_center(route) for route in alternating_perimeters_by_layer[2]]
    if len(perimeter_layer0_centers) != 3 or len(perimeter_layer2_centers) != 3:
        raise SystemExit(
            f"Alternating perimeter fixture expected three perimeter traces per fiber layer: "
            f"{alternating_perimeters_by_layer}"
        )
    if not has_center(perimeter_layer0_centers) or not has_center(perimeter_layer2_centers):
        raise SystemExit(
            f"Alternating perimeter fixture did not keep the center trace reinforced: "
            f"{perimeter_layer0_centers}, {perimeter_layer2_centers}"
        )
    perimeter_layer0_satellites = matched_satellite_indexes(perimeter_layer0_centers, alternating_satellite_centers)
    perimeter_layer2_satellites = matched_satellite_indexes(perimeter_layer2_centers, alternating_satellite_centers)
    if (
        len(perimeter_layer0_satellites) != 2
        or len(perimeter_layer2_satellites) != 2
        or perimeter_layer0_satellites & perimeter_layer2_satellites
    ):
        raise SystemExit(
            f"Alternating perimeter fixture did not select complementary hole families: "
            f"{perimeter_layer0_centers}, {perimeter_layer2_centers}"
        )
    if len(perimeter_layer0_satellites | perimeter_layer2_satellites) != len(alternating_satellite_centers):
        raise SystemExit(
            f"Alternating perimeter fixture did not cover all satellite holes: "
            f"{perimeter_layer0_centers}, {perimeter_layer2_centers}"
        )
    if alternating_perimeter_skipped.get("hole_reinforcement_routes") != 0:
        raise SystemExit(f"Perimeter-only alternating fixture unexpectedly emitted hole routes: {alternating_perimeter_skipped}")

    radial_by_layer: dict[int, list[planner.FiberRoute]] = {}
    for route in radial_routes:
        if route.kind == "hole_reinforcement_loop":
            radial_by_layer.setdefault(route.layer_index, []).append(route)
    if sorted(radial_by_layer) != [0, 1, 2]:
        raise SystemExit(f"Radial small-gear fixture should route three fiber layers: {sorted(radial_by_layer)}")
    radial_satellite_centers = [
        (80.0, 50.0),
        (65.0, 75.981),
        (35.0, 75.981),
        (20.0, 50.0),
        (35.0, 24.019),
        (65.0, 24.019),
    ]
    covered_satellites: set[int] = set()
    for layer_index, layer_routes in radial_by_layer.items():
        centers = [route_center(route) for route in layer_routes]
        if len(centers) != 3:
            raise SystemExit(f"Radial layer {layer_index} expected center plus two satellites: {centers}")
        if not has_center(centers):
            raise SystemExit(f"Radial layer {layer_index} did not keep the center hole reinforced: {centers}")
        satellite_centers = [(cx, cy) for cx, cy in centers if abs(cx - 50.0) > 1.0 or abs(cy - 50.0) > 1.0]
        if len(satellite_centers) != 2:
            raise SystemExit(f"Radial layer {layer_index} did not select exactly two satellite holes: {centers}")
        covered_satellites.update(matched_satellite_indexes(centers, radial_satellite_centers))
    if len(covered_satellites) != len(radial_satellite_centers):
        raise SystemExit(
            f"Radial small-gear alternation did not cover all satellite holes: "
            f"covered={sorted(covered_satellites)} skipped={radial_skipped}"
        )

    if not contract_routes:
        raise SystemExit(f"FibreSeek contract fixture did not generate routes: {contract_skipped}")
    if not fan_schedule_routes:
        raise SystemExit(f"FibreSeek fan schedule fixture did not generate routes: {fan_schedule_skipped}")
    contract_lines = contract_merged.splitlines()
    exact_commands = {line.strip() for line in contract_lines if line.strip() and not line.strip().startswith(";")}
    if "T0" in exact_commands:
        raise SystemExit("FibreSeek contract left a bare initial T0 in the merged G-code.")
    if contract_merged.count("; ORCA_CODEX_FIBER_PRIME_START") != 1:
        raise SystemExit("FibreSeek contract should emit exactly one fiber prime start marker.")
    if contract_merged.count("; ORCA_CODEX_FIBER_PRIME_END") != 1:
        raise SystemExit("FibreSeek contract should emit exactly one fiber prime end marker.")
    for required in (
        "SET_PRINT_STATS_INFO TOTAL_LAYER=2",
        "SET_PRINT_STATS_INFO CURRENT_LAYER=1",
        "SET_PRINT_STATS_INFO CURRENT_LAYER=2",
        "SET_PRESSURE_ADVANCE EXTRUDER=extruder ADVANCE=0",
        "SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=0.8",
        "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=1",
        "SET_TOOL_CORNER_VELOCITY T=0 SCV=1",
        "M106 P3 S0",
        "M106 P5 S0",
        "M104 S275 T0",
        "M140 S80",
        "M141 S35",
        "M191 S35",
        "T1 ; switch extruder type to:PLASTIC",
        "M109 S260 T1",
        "MOVE_TO_BRUSH_STATION",
        "CLEAN_NOZZLE",
        "MOVE_OUT_BRUSH_STATION",
        "T0 R ; switch extruder type to:FIBER",
        "M109 S275 T0",
        "M104 S0 T1",
        "M104 S0 T0",
        "M106 P2 S0",
        "M140 S0",
        "M141 S0",
    ):
        if required not in contract_merged:
            raise SystemExit(f"FibreSeek contract missing required command: {required}")

    require_in_order(
        contract_merged,
        [
            "; ORCA_CODEX_FIBERSEEK_MACHINE_CONTRACT_START",
            "SET_PRINT_STATS_INFO TOTAL_LAYER=2",
            "SET_PRESSURE_ADVANCE EXTRUDER=extruder ADVANCE=0",
            "SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=0.8",
            "SET_TOOL_CORNER_VELOCITY T=0 SCV=1",
            "M141 S35",
            "M104 S260 T1 ; set plastic nozzle temperature",
            "M190 S80",
            "M191 S35",
            "; ORCA_CODEX_FIBERSEEK_INITIAL_PLASTIC_TOOL",
            "T1 ; switch extruder type to:PLASTIC",
            "MOVE_TO_BRUSH_STATION",
            "CLEAN_NOZZLE",
            "MOVE_OUT_BRUSH_STATION",
            ";LAYER_CHANGE",
            "SET_PRINT_STATS_INFO CURRENT_LAYER=1",
            "; ORCA_CODEX_NATIVE_FIBER_PLANNER_START",
            "MOVE_TO_BRUSH_STATION",
            "T0 R ; switch extruder type to:FIBER",
            "; ORCA_CODEX_FIBER_PRIME_START",
            "M1001 L90",
            "M2800",
            ";CUT DISTANCE 54.8",
            "M1002",
            "; ORCA_CODEX_FIBER_PRIME_END",
            "; ORCA_CODEX_FIBER_LAYER",
            "T1 ; switch extruder type to:PLASTIC",
            "; ORCA_CODEX_NATIVE_FIBER_PLANNER_END",
            "; filament end gcode",
            "; ORCA_CODEX_FIBERSEEK_MACHINE_SHUTDOWN_START",
            "M104 S0 T1",
            "M141 S0",
            "; EXECUTABLE_BLOCK_END",
        ],
    )
    require_in_order(
        fan_schedule_merged,
        [
            "SET_PRINT_STATS_INFO CURRENT_LAYER=1",
            "M106 P3 S0",
            "M106 P5 S0",
            "SET_PRINT_STATS_INFO CURRENT_LAYER=5",
            "M106 P3 S255",
            "M106 P5 S255",
        ],
    )
    # The composite's fan runs at its own material's fan speed, and the plastic nozzle's fan is back at
    # the speed its layer asked for when the plastic goes on.
    if "\nM106 P2 S204\n" not in fan_schedule_merged or "\nM106 P2 S63\n" in fan_schedule_merged:
        raise SystemExit("The composite's fan does not run at the composite's fan_min_speed.")
    fan, fan_before_block, plastic_fans_after_block, to_plastic = "0", None, [], False
    for line in fan_schedule_merged.splitlines():
        if line == "; Start change extruder" and fan_before_block is None:
            fan_before_block = fan
        elif line.startswith("M106 P1 S"):
            fan = line[len("M106 P1 S"):]
        elif line == "; End change extruder" and to_plastic:
            if fan != fan_before_block:
                raise SystemExit(f"The plastic nozzle's fan is at {fan} after a fibre block, not {fan_before_block}.")
            plastic_fans_after_block.append(fan)
            fan_before_block = None
        to_plastic = line.startswith("T1 ;") if line.startswith("T") else (line != "; End change extruder" and to_plastic)
    if not {"0", "102"} <= set(plastic_fans_after_block):
        raise SystemExit(f"The fan schedule fixture did not cover the fan off and on: {plastic_fans_after_block}")
    # Rocket's machine protocol. The cut G-code is written as the profile gives it, with no marker of
    # Tinman's own, and fires when cut distance - extended contact radius (58 - 1.8) of path is left.
    cut_count = contract_merged.count("\nM2800\n")
    if contract_merged.count("; Start to cut\nM2800\nM400\n;CUT DISTANCE 54.8\n") != cut_count or cut_count < 2:
        raise SystemExit("FibreSeek contract did not write the profile's cut G-code verbatim at every cut.")
    if ";CUT DISTANCE 58" in contract_merged:
        raise SystemExit("FibreSeek contract still writes a CUT DISTANCE marker of its own.")
    if "G1 X0.85 Y0.85 V2.07322 F180" not in contract_merged or "G1 X141.3 V1.32733 U33.8 " not in contract_merged:
        raise SystemExit("FibreSeek contract did not cut 56.2 mm before the end of the route and the priming line.")
    # With a Composite plastic multiplier, P from the bead geometry on routes,
    # 0.8 x (0.8 x 0.2 - pi 0.25^2 / 4) / (pi 1.75^2 / 4); the priming line keeps the legacy model,
    # pi 0.25^2 / 4 x 0.8. Without one, the legacy Fiber feed factor model applies unchanged.
    route_p = {line.split(" P", 1)[1].split()[0] for line in contract_lines if line.startswith("G1 X") and " Y" in line and " P" in line}
    if route_p != {"0.03689"} or "U33.8 P0.03927 " not in contract_merged:
        raise SystemExit(f"FibreSeek contract P is not from the bead geometry: routes {route_p}")
    # P takes the fibre layer's own height, not that of a bridge printed at 0.39 mm on it.
    with tempfile.TemporaryDirectory() as bridged_dir:
        bridged = Path(bridged_dir) / "bridged_layer_fixture.gcode"
        bridged.write_text(
            synthetic_fiberseek_contract_gcode().replace(
                "G1 X0 Y0 E4\n; fiber_generate_perimeters",
                "G1 X0 Y0 E4\n;TYPE:Bridge\n;HEIGHT:0.39\nG1 X50 Y50 E5\n; fiber_generate_perimeters",
            ),
            encoding="utf-8",
        )
        bridged_parsed = planner.parse_gcode(bridged)
    bridged_cfg = planner.planner_config(
        bridged_parsed,
        default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0"),
    )
    if bridged_parsed.layers[1].height != 0.39 or planner.route_p_value(bridged_cfg, 1) != 0.03689:
        raise SystemExit(f"P used a feature's height: {planner.route_p_value(bridged_cfg, 1)}")
    # Two objects printed by object: the second starts from the bed again, so its layers are 0.2 mm too.
    with tempfile.TemporaryDirectory() as sequential_dir:
        sequential = Path(sequential_dir) / "by_object_fixture.gcode"
        sequential.write_text(synthetic_by_object_gcode(), encoding="utf-8")
        sequential_parsed = planner.parse_gcode(sequential)
    sequential_cfg = planner.planner_config(
        sequential_parsed,
        default_planner_args(fiber_reinforcement_mode="heavy", fiber_generate_perimeters="1", fiber_generate_infill="0", layer_step=1),
    )
    if [round(sequential_cfg.layer_heights[layer.index], 3) for layer in sequential_parsed.layers] != [0.2] * 6:
        raise SystemExit(f"By-object layer heights are wrong: {sequential_cfg.layer_heights}")
    sequential_routes, _ = planner.plan_routes(sequential_parsed, sequential_cfg)
    sequential_merged = planner.emit_append_after_layer(sequential_parsed, sequential_routes, sequential_cfg)
    sequential_p = {line.split(" P", 1)[1].split()[0] for line in sequential_merged.splitlines() if line.startswith("G1 X") and " Y" in line and " P" in line}
    if not sequential_routes or sequential_p != {"0.03689"} or sequential_cfg.layer_height_warned:
        raise SystemExit(f"By-object P is wrong: {sequential_p}")
    legacy_cfg = planner.replace(contract_cfg, fiber_plastic_multiplier=0.0)
    if planner.route_p_value(legacy_cfg, 0) != 0.03927:
        raise SystemExit(f"The legacy feed factor model changed: P {planner.route_p_value(legacy_cfg, 0)}")
    # The tool-change lift stays within the printable height.
    lift_cfg = planner.replace(contract_cfg, printable_height=245.0)
    if "G0 Z245 F600" not in planner.emit_change_to_fiber(lift_cfg, 243.0) or "G0 Z245 F600" not in planner.emit_change_to_plastic(lift_cfg, 243.0):
        raise SystemExit("The tool-change lift left the printable height.")
    # The priming line is placed with the final settings, on the bed polygon and clear of the print.
    moved = planner.replace(contract_cfg, fiber_prime_line_y_requested=50.0, fiber_prime_line_center_x=100.0)
    if "too close to the print" not in (planner.place_fiber_prime_line(contract_parsed, contract_parsed.config_comments, moved) or "") or moved.fiber_prime_line_y != 102.0:
        raise SystemExit(f"A priming line Y inside the print was used: {moved.fiber_prime_line_y}")
    kept = planner.replace(contract_cfg, fiber_prime_line_y_requested=150.0)
    if planner.place_fiber_prime_line(contract_parsed, contract_parsed.config_comments, kept) or kept.fiber_prime_line_y != 150.0:
        raise SystemExit("A valid priming line Y was not used.")
    off_bed = planner.replace(contract_cfg, fiber_prime_line_center_x=290.0)
    if "no room" not in (planner.place_fiber_prime_line(contract_parsed, contract_parsed.config_comments, off_bed) or "") or off_bed.fiber_prime_enabled:
        raise SystemExit("A priming line off the bed was kept.")
    # A triangular bed: Y 102 is inside its bounding box but not inside the bed.
    triangle = dict(contract_parsed.config_comments, printable_area="0x0,305x0,0x250")
    triangle_cfg = planner.replace(contract_cfg)
    if "no room" not in (planner.place_fiber_prime_line(contract_parsed, triangle, triangle_cfg) or ""):
        raise SystemExit(f"The priming line was placed off a non-rectangular bed at Y {triangle_cfg.fiber_prime_line_y}.")
    if "G0 Z3 F600" not in planner.emit_fiber_prime_line(planner.replace(contract_cfg, printable_height=3.0, fiber_prime_travel_z=10.0), 0.2):
        raise SystemExit("The priming line's approach left the printable height.")
    # M1001 L covers the restart plus the fibre fed before the cut: 60 + 33.8 on the priming line.
    if "M1001 L94" not in planner.emit_fiber_prime_line(planner.replace(contract_cfg, restart_length=60.0), 0.2):
        raise SystemExit("The priming line's M1001 L is smaller than the fibre it feeds.")
    for required, label in (
        # Standby from each material: 120 for the plastic while fibre prints, 150 for the composite.
        ("\nG0 Z5.2 F600\nM104 S120 T1\n", "a 5 mm lift and the plastic's standby before the brush station"),
        ("\nM104 S150 T0\n", "the composite's standby"),
        # The composite's filament overrides: 5 mm and extra -1 on tool change at 10 mm/s, 1 mm and -1 on travel.
        ("T0 R ; switch extruder type to:FIBER", "the feeder reset at the first fibre tool change"),
        ("\nG1 F600 V4 ; Extrude restart\nG4 P0\n", "the tool-change unretract 5 - 1"),
        ("\nG1 F600 V0 ; Extrude restart\nG4 P0\n", "the travel unretract 1 - 1"),
        ("; Cutting completed.\nG1 F600 V-1 ; Retract\n", "the travel retraction after the cut"),
        ("\nG1 F600 V-4 ; Retract\nG0 Z5.2 F600\n", "the top-up to the tool-change retraction and the lift"),
        # The priming line behind the first layer (no room in front of Y 0), reached at the lifted Z.
        ("\nG0 X106.5 Y102 F30000\nG0 Z1.2 F600\n", "the priming line's place"),
        ("; ORCA_CODEX_FIBER_PRIME_END\nG0 Z5.2 F600\n", "the lift after the priming line"),
    ):
        if required not in contract_merged:
            raise SystemExit(f"FibreSeek contract is missing {label}: {required!r}")

    executable_end_index = contract_merged.find("; EXECUTABLE_BLOCK_END")
    if executable_end_index < 0:
        raise SystemExit("FibreSeek contract fixture lost EXECUTABLE_BLOCK_END.")
    if contract_merged.find("; ORCA_CODEX_FIBER_LAYER", executable_end_index) >= 0:
        raise SystemExit("FibreSeek fiber layer was emitted after EXECUTABLE_BLOCK_END.")
    if contract_merged.find("M104 S0 T1") > executable_end_index:
        raise SystemExit("FibreSeek shutdown was emitted after EXECUTABLE_BLOCK_END.")

    print(
        "native fiber planner smoke passed: "
        f"{len(routes)} route(s), {len(infill_routes)} infill route(s), "
        f"minimum_pocket_lengths={[round(route.length, 2) for route in minimum_pocket_routes]}, "
        f"cut_window_floor={planner.standalone_cuttable_min_route_length(short_pocket_cfg):.2f}, "
        f"cut_window_extended_lengths={[round(route.length, 2) for route in extended_cut_window_routes]}, "
        f"legal_small_hole_length={legal_hole_route.length:.2f}, "
        f"tiny_orbit_length={tiny_hole_route.length:.2f}, "
        f"safe_local_cluster_stitches={len(local_cluster_routes)}, "
        f"internal_void_stitches={len(internal_void_stitch_routes)}, "
        f"internal_void_sectors={len(internal_void_sectors)}, "
        f"alternating_layers={sorted(alternating_by_layer)}, "
        f"alternating_perimeter_layers={sorted(alternating_perimeters_by_layer)}, "
        f"radial_satellites={len(covered_satellites)}, "
        f"contract_routes={len(contract_routes)}, skipped={skipped}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
