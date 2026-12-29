// Boss plate for Tinman's boss size test: a round boss of each size in row A (front) and, in reverse order, in row B (back).
// The size of each boss is debossed next to it, and the letter of each row at its left end.
// Export with OpenSCAD 2021.01: openscad --export-format binstl -o boss_plate.stl boss_plate.scad

diameters = [4, 6, 10, 14, 20]; // size_test_diameters(RoundShape::Boss) in src/libslic3r/RoundSizeTest.cpp
rows      = 2;                  // size_test_rows
base      = 2;
height    = 9;    // of the bosses above the base
gap       = 8;    // between neighbouring bosses, for caliper jaws on either side
letters   = 9;    // left of the first boss
row_y     = [18, 38];
depth     = 56;
text_size = 4;
deboss    = 0.6;

function sum_to(list, n) = n < 1 ? 0 : list[n - 1] + sum_to(list, n - 1);
function reversed(list)  = [for (i = [len(list) - 1:-1:0]) list[i]];
function center_x(list, i) = letters + gap / 2 + sum_to(list, i) + i * gap + list[i] / 2;

width = letters + sum_to(diameters, len(diameters)) + len(diameters) * gap;

module mark(string, x, y)
    translate([x, y, base - deboss]) linear_extrude(deboss + 1)
        text(string, size = text_size, font = "Liberation Sans:style=Bold", halign = "center", valign = "center");

module each_boss()
    for (row = [0:rows - 1], i = [0:len(diameters) - 1]) {
        list = row == 0 ? diameters : reversed(diameters);
        $size = list[i];
        $side = row == 0 ? -1 : 1;
        $x    = center_x(list, i);
        $y    = row_y[row];
        children();
    }

difference() {
    cube([width, depth, base]);
    for (row = [0:rows - 1]) mark(row == 0 ? "A" : "B", letters / 2 + 1, row_y[row]);
    each_boss() mark(str($size), $x, $y + $side * ($size / 2 + 1.5 + text_size / 2));
}
each_boss() translate([$x, $y, base - 0.01]) cylinder(d = $size, h = height + 0.01, $fn = 128);
