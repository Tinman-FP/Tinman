// Hole plate for Tinman's hole size test: a round hole of each size in row A (front) and, in reverse order, in row B (back).
// The size of each hole is debossed next to it, and the letter of each row at its left end.
// Export with OpenSCAD 2021.01: openscad --export-format binstl -o hole_plate.stl hole_plate.scad

diameters = [2, 3, 4, 5, 6, 8, 10, 16]; // size_test_diameters(RoundShape::Hole) in src/libslic3r/RoundSizeTest.cpp
rows      = 2;                          // size_test_rows
height    = 5;
wall      = 6;    // between neighbouring holes, so that their walls don't share a line
letters   = 9;    // left of the first hole
row_y     = [16, 34];
depth     = 50;
text_size = 4;
deboss    = 0.6;

function sum_to(list, n) = n < 1 ? 0 : list[n - 1] + sum_to(list, n - 1);
function reversed(list)  = [for (i = [len(list) - 1:-1:0]) list[i]];
function center_x(list, i) = letters + wall + sum_to(list, i) + i * wall + list[i] / 2;

width = letters + wall + sum_to(diameters, len(diameters)) + len(diameters) * wall;

module mark(string, x, y)
    translate([x, y, height - deboss]) linear_extrude(deboss + 1)
        text(string, size = text_size, font = "Liberation Sans:style=Bold", halign = "center", valign = "center");

difference() {
    cube([width, depth, height]);
    for (row = [0:rows - 1]) {
        list = row == 0 ? diameters : reversed(diameters);
        side = row == 0 ? -1 : 1;
        mark(row == 0 ? "A" : "B", letters / 2 + 1, row_y[row]);
        for (i = [0:len(list) - 1]) {
            translate([center_x(list, i), row_y[row], -1]) cylinder(d = list[i], h = height + 2, $fn = 128);
            mark(str(list[i]), center_x(list, i), row_y[row] + side * (list[i] / 2 + 1.5 + text_size / 2));
        }
    }
}
