# Tinmans Tuning Guide tests

Models for **Calibration > Tuning Guide tests**. Each entry starts a new project with these
models and the selected printer, filament and process left as they are. Only the settings a
test needs are set on its objects. How to run and grade each test is in
[Tinmans Tuning Guide](https://github.com/Tinman-FP/tinmans-tuning-guide).

| Menu entry | Guide chapter | Model | Object settings |
| --- | --- | --- | --- |
| 3DBenchy | 24 | `../../handy_models/3DBenchy.drc` (the stock model, 100 %) | support off |
| First layer | 01 | `first_layer_square.stl`, five copies: bed centre and near each corner | none |
| Full-bed first layer | not yet | `first_layer_square.stl` resized to one first layer over 95 % of the bed's area | no brim |
| Bond check | 02 | `bond_bars.stl` | none |
| Cooling and bridges | 06 | `cooling_and_bridges.stl` | support off |
| Cooling and bridges, fins to 65° | 06 | `cooling_and_bridges_to65.stl` | support off |
| Dimensional accuracy | 07 | `dims01_frames_and_holes.stl` | none |
| Seams | 08 | `seam_test.stl` | none |
| Top surface A/B | 08 | `top_surface_a.stl`, `top_surface_b.stl` | Top surface pattern: A Monotonic Line, B Monotonic |
| Top surface speed | 08 | `top_surface_a.stl`, `top_surface_b.stl` | Top surface speed: A the process's speed, B half of it |
| VAL01 v2 | 09 | `val01_v2.stl`, labelled "VAL01", pieces spread along Y | support off |

The OpenSCAD sources are in `source/`. The STLs are binary exports of those files from
OpenSCAD 2021.01 (`top_surface_set.scad` with `-D row_y=12.5` for A and `-D row_y=-37.5` for
B; `cooling_and_bridges.scad` with `-D 'angles=[30,45,55,65]'` for the fins-to-65° plate). Apart from the neutral VAL01 label, each matches the model printed in the guide's tuning
runs in triangle count, size, volume and area.

The full-bed first layer is the Snapmaker U1 chat's check of a new bed (2026-12-01): one layer
over the whole plate, to judge the squish everywhere at once. Tinman sizes it from the printer's
printable area and the process's first layer height. It keeps 1 mm from the back and right edges
and leaves the spare room at the front and left, where start G-code usually draws its prime line.
A skirt widens that clearance on every side, and a bed's excluded area is cut out of the slab.
Brim is off, because it would run off the bed. Like the five-square test, it assumes a rectangular bed.

The fins-to-65° plate is the cooling test without its 70° fin. The guide expects that fin to fail on
many printers. With PAKV (Kevlar-filled nylon) on a Qidi Plus 4 (2026-12-18 and 12-19), the failed
fin left a tangle of stiff strands. The nozzle struck it at the deck tops, and the print shifted at
the same height with the overhang fan at 20 % and at 50 %. Use it for stiff or fibre-filled
filaments; the rest of the plate is unchanged, so its bridges, fins and pins grade the same way.

The top surface speed test is the guide's next step when both rows of the A/B test bead, or when the
process already uses the better pattern. It was first set up by hand on a CORE One+ INDX with ABS
(2026-12-30). Both rows keep the process's own top surface pattern. Row A, at the back, prints at the
process's top surface speed, and row B, at the front, at half of it. Where the filament's max
volumetric speed holds the top surface below its setting, both speeds are worked out from the lower
speed, because half of the setting could print no slower than row A. The speeds are in the object names.

The support-off tests grade their bridges and overhangs, so a profile with support on must not
support them. VAL01's pieces are spread along Y (`spread = true` in its source): in the guide's
layout the pins stand 8 mm from the coupon plate, so a brim wider than about 8 mm fills the
plate's 8 mm holes and the bracket's M5 holes. Spread, the pieces stand about 35 mm apart, as in
the CORE One L's spread print of 2026-11-25; `spread = false` gives the guide's layout.

The models were made for the guide's tuning runs in November 2026 and are distributed with
Tinman under its licence. 3DBenchy is the Creative Tools model already shipped in
`resources/handy_models`.
