// Adaptive layer height comparison part for Tinman, printed twice: once with the process's layer height (F, fixed) and
// once with adaptive layer height (A). It has a shallow dome, a ledge 12 mm above the bed, an 8 mm hole through its side and square corners.
// Export with OpenSCAD 2021.01:
//   openscad -D 'letter="F"' -o layer_height_fixed.stl layer_height_compare.scad
//   openscad -D 'letter="A"' -o layer_height_adaptive.stl layer_height_compare.scad

letter = "F";
$fn    = 96;
length = 44;
depth  = 26;
deck   = 16;
ledge  = 12;  // height of the ledge
step   = 10;  // its width
dome   = 12;  // radius of the dome's foot
rise   = 4;   // its height: a shallow dome, whose slopes of 0 to 37 degrees show the layers most
hole   = 8;
stroke = 1.2;

module mark() {
    square([stroke, 7]);
    translate([0, 7 - stroke]) square([5, stroke]);
    translate([0, 3]) square([letter == "A" ? 5 : 3.8, stroke]);
    if (letter == "A") translate([5 - stroke, 0]) square([stroke, 7]);
}

union() {
    difference() {
        union() {
            cube([length, depth, ledge]);
            translate([step, 0, 0]) cube([length - step, depth, deck]);
        }
        translate([step + 24, -1, 8]) rotate([-90, 0, 0]) cylinder(d = hole, h = depth + 2);
    }
    translate([step + (length - step) / 2, depth / 2, deck - 0.01])
        intersection() {
            radius = (dome * dome + rise * rise) / (2 * rise);
            translate([0, 0, rise - radius]) sphere(r = radius, $fn = 240);
            translate([-dome, -dome, 0]) cube([2 * dome, 2 * dome, rise + 1]);
        }
    // On the front, left of the hole.
    translate([step + 3, 0.2, 4]) rotate([90, 0, 0]) linear_extrude(0.8) mark();
}
