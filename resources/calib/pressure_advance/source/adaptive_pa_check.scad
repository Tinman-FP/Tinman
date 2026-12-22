// Adaptive pressure advance check tower for Tinman.
// 8 bands of 4 mm. From the bottom, odd bands print with the filament's fixed pressure advance (F) and even bands
// with adaptive pressure advance (A). Tinman prints the walls of the upper four bands at half speed; their labels
// have a bar beside the letter, and the groove below them is twice as high. A deeper groove would be an overhang that
// Tinman warns about.
// Export with OpenSCAD 2021.01: openscad -o adaptive_pa_check.stl adaptive_pa_check.scad

band_height = 4;    // adaptive_pa_check_band_height in src/libslic3r/AdaptivePaTest.hpp
bands       = 8;    // adaptive_pa_check_bands
groove      = 0.4;  // depth, one line of a 0.4 mm nozzle
groove_h    = 0.6;
raise       = 0.5;  // how far the labels stand out
stroke      = 0.8;

// Corners from the front left, counterclockwise: 90, 60, inner, 45, 135 and 90 degrees. The seam goes to the back.
outline = [[0, 0], [38, 0], [31, 12.124], [46, 12.124], [30.124, 28], [0, 28]];

module body() {
    difference() {
        linear_extrude(bands * band_height) polygon(outline);
        for (i = [1 : bands - 1])
            // The high groove grows downwards, so that the label above it starts on the full outline.
            translate([0, 0, i * band_height - groove_h * (i == bands / 2 ? 1.5 : 0.5)])
                linear_extrude(groove_h * (i == bands / 2 ? 2 : 1))
                    difference() {
                        offset(delta = 1) polygon(outline);
                        offset(delta = -groove) polygon(outline);
                    }
    }
}

// Letters 3 mm wide and 2.8 mm high, drawn in x (right) and y (up). Bars and the gaps between them are 0.6 mm high.
letter_h = 2.8;
module letter(adaptive) {
    square([stroke, letter_h]);
    translate([0, 2.2]) square([3, 0.6]);
    translate([0, 1]) square([adaptive ? 3 : 2.2, 0.6]);
    if (adaptive)
        translate([3 - stroke, 0]) square([stroke, letter_h]);
}

module label(i) {
    // On the left face, read from the left: the letter's right is -Y.
    translate([0.2, 16, i * band_height + 0.6])
        rotate([90, 0, -90])
            linear_extrude(raise + 0.2) {
                letter(i % 2 == 1);
                if (i >= bands / 2)
                    translate([-2.2, 0]) square([stroke, letter_h]);
            }
}

union() {
    body();
    for (i = [0 : bands - 1])
        label(i);
}
