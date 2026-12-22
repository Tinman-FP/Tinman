// Layer height ladder for Tinman: 6 bands of 6 mm, each printed at its own layer height, thinnest at the bottom.
// The front is a plain wall, the right side leans out and in at 45 degrees, and the left side carries the band's number.
// Export with OpenSCAD 2021.01: openscad -o layer_ladder.stl layer_ladder.scad

band_height = 6;  // layer_ladder_band_height in src/libslic3r/AdaptiveLayerHeightTest.hpp
bands       = 6;  // layer_ladder_bands
width       = 30;
depth       = 24;
lean        = band_height / 2;
raise       = 0.5;
stroke      = 0.9;

// Seven-segment digits, 3.2 mm wide and 4.5 mm high, drawn in x (right) and y (up).
segments = ["", "bc", "abged", "abgcd", "fgbc", "afgcd", "afgedc"];
module segment(s) {
    w = 3.2; h = 4.5;
    if (s == "a") translate([0, h - stroke]) square([w, stroke]);
    if (s == "g") translate([0, (h - stroke) / 2]) square([w, stroke]);
    if (s == "d") square([w, stroke]);
    if (s == "f") translate([0, h / 2]) square([stroke, h / 2]);
    if (s == "e") square([stroke, h / 2]);
    if (s == "b") translate([w - stroke, h / 2]) square([stroke, h / 2]);
    if (s == "c") translate([w - stroke, 0]) square([stroke, h / 2]);
}
module digit(n) for (s = segments[n]) segment(s);

union() {
    // The profile seen from the front, X and Z, with the leaning right side.
    translate([0, depth, 0]) rotate([90, 0, 0]) linear_extrude(depth)
        polygon(concat([[0, bands * band_height], [0, 0]],
                       [for (i = [0 : bands - 1]) each [[width, i * band_height], [width + lean, (i + 0.5) * band_height]]],
                       [[width, bands * band_height]]));
    // On the left face, read from the left: the digit's right is -Y.
    for (i = [0 : bands - 1])
        translate([0.2, depth / 2 + 1.6, i * band_height + 0.75]) rotate([90, 0, -90]) linear_extrude(raise + 0.2) digit(i + 1);
}
