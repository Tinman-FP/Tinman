#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AdaptiveLayerHeightTest.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;
using Catch::Matchers::WithinAbs;

static TriangleMesh test_part(const std::string &name)
{
    TriangleMesh mesh;
    REQUIRE(mesh.ReadSTLFile((std::string(PROFILES_DIR) + "/../calib/layer_height/" + name).c_str()));
    return mesh;
}

static DynamicPrintConfig process(double layer_height = 0.2)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",               layer_height },
        { "initial_layer_print_height", 0.2 },
        { "min_layer_height",           "0.08" },
        { "max_layer_height",           "0.28" },
        { "nozzle_diameter",            "0.4" },
        { "top_shell_layers",           0 },
        { "bottom_shell_layers",        0 },
        { "sparse_infill_density",      15 },
        { "skirt_loops",                0 },
        { "brim_type",                  "no_brim" },
    });
    return config;
}

// The layers from the bottom, as top and height.
static std::vector<std::pair<double, double>> sliced_layers(Print &print)
{
    print.get_object(0)->slice();
    std::vector<std::pair<double, double>> layers;
    for (const Layer *layer : print.get_object(0)->layers())
        layers.emplace_back(layer->print_z, layer->height);
    return layers;
}

// The top of the last layer whose middle lies below z: where a face at z prints.
static double printed_height(const std::vector<std::pair<double, double>> &layers, double z)
{
    double top = 0.;
    for (const auto &[print_z, height] : layers)
        if (print_z - height / 2. < z)
            top = print_z;
    return top;
}

TEST_CASE("Layer height limits are suggested, checked and saved for the nozzle", "[AdaptiveLayerHeight][Calib]")
{
    const LayerHeightLimits suggested = suggest_layer_ladder({0.08, 0.28}, 0.4);
    CHECK_THAT(suggested.min, WithinAbs(0.08, 1e-9));
    CHECK_THAT(suggested.max, WithinAbs(0.28, 1e-9));
    // As wide as the printer's own limits, but never over 80 % of the nozzle.
    CHECK_THAT(suggest_layer_ladder({0.04, 0.6}, 0.4).min, WithinAbs(0.04, 1e-9));
    CHECK_THAT(suggest_layer_ladder({0.04, 0.6}, 0.4).max, WithinAbs(0.32, 1e-9));
    CHECK_THAT(suggest_layer_ladder({0.12, 0.42}, 0.6).max, WithinAbs(0.42, 1e-9));

    CHECK(check_layer_height_limits({0.08, 0.28}, 0.4, 0.2) == LayerHeightIssue::None);
    CHECK(check_layer_height_limits({0.08, 0.32}, 0.4) == LayerHeightIssue::None);
    CHECK(check_layer_height_limits({0., 0.28}, 0.4) == LayerHeightIssue::NotPositive);
    CHECK(check_layer_height_limits({0.2, 0.2}, 0.4) == LayerHeightIssue::Reversed);
    CHECK(check_layer_height_limits({0.08, 0.33}, 0.4) == LayerHeightIssue::TooThick);
    CHECK(check_layer_height_limits({0.08, 0.16}, 0.4, 0.2) == LayerHeightIssue::ProcessOutside);

    LayerHeightLimits read{1., 2.};
    CHECK(parse_layer_height_limits(layer_height_limits_to_string({0.08, 0.28}), read));
    CHECK_THAT(read.min, WithinAbs(0.08, 1e-9));
    CHECK_THAT(read.max, WithinAbs(0.28, 1e-9));
    for (const char *bad : {"", "0.1", "0.1,", ",0.2", "a,b", "0.1,0.2x"}) {
        INFO(bad);
        CHECK_FALSE(parse_layer_height_limits(bad, read));
    }
    CHECK_THAT(read.max, WithinAbs(0.28, 1e-9));

    // Every nozzle of the tested size gets the limits, one of another size keeps its own.
    DynamicPrintConfig printer;
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4, 0.6}));
    printer.set_key_value("min_layer_height", new ConfigOptionFloats({0.08, 0.08, 0.12}));
    printer.set_key_value("max_layer_height", new ConfigOptionFloats({0.28, 0.28, 0.42}));
    set_printer_layer_height_limits(printer, {0.1, 0.24});
    CHECK(printer.option<ConfigOptionFloats>("min_layer_height")->values == std::vector<double>{0.1, 0.1, 0.12});
    CHECK(printer.option<ConfigOptionFloats>("max_layer_height")->values == std::vector<double>{0.24, 0.24, 0.42});
    CHECK_THAT(printer_layer_height_limits(printer).max, WithinAbs(0.24, 1e-9));
}

TEST_CASE("Each band of the layer ladder prints at its own layer height", "[AdaptiveLayerHeight][Calib]")
{
    const std::vector<double> heights = layer_ladder_heights({0.08, 0.28});
    REQUIRE(heights.size() == size_t(layer_ladder_bands));
    for (size_t band = 0; band < heights.size(); ++band)
        CHECK_THAT(heights[band], WithinAbs(0.08 + 0.04 * double(band), 1e-9));

    TriangleMesh ladder = test_part("layer_ladder.stl");
    CHECK_THAT(ladder.bounding_box().size().z(), WithinAbs(layer_ladder_bands * layer_ladder_band_height, 1e-3));

    const DynamicPrintConfig config = process();
    Print print;
    Model model;
    init_print({ ladder }, print, model, config);
    const auto ranges = layer_ladder_ranges();
    for (size_t band = 0; band < ranges.size(); ++band) {
        DynamicPrintConfig range;
        range.set_key_value("layer_height", new ConfigOptionFloat(heights[band]));
        model.objects.front()->layer_config_ranges[ranges[band]].assign_config(std::move(range));
    }
    print.apply(model, config);

    std::vector<size_t> layers_in_band(heights.size(), 0);
    for (const auto &[top, height] : sliced_layers(print)) {
        const double middle = top - height / 2.;
        const auto   band   = size_t(middle / layer_ladder_band_height);
        REQUIRE(band < heights.size());
        // The first layer keeps its own height, and one layer at each change bridges the two heights.
        const double from_edge = std::min(middle - double(band) * layer_ladder_band_height, double(band + 1) * layer_ladder_band_height - middle);
        if (from_edge > 0.3) {
            INFO("layer at " << top);
            CHECK_THAT(height, WithinAbs(heights[band], 1e-3));
            ++layers_in_band[band];
        }
    }
    for (size_t band = 0; band < heights.size(); ++band)
        CHECK(double(layers_in_band[band]) > 5. / heights[band]);
    // Its leaning side and numbers must not raise a support warning.
    print.process();
    CHECK(print.objects().front()->step_state_with_warnings(posSupportMaterial).warnings.empty());
}

TEST_CASE("Adaptive layer height prints the comparison part's dome finer and its walls thicker", "[AdaptiveLayerHeight][Calib]")
{
    for (const char *name : {"layer_height_fixed.stl", "layer_height_adaptive.stl"}) {
        const BoundingBoxf3 box = test_part(name).bounding_box();
        CHECK_THAT(box.size().x(), WithinAbs(44., 1e-3));
        CHECK_THAT(box.size().z(), WithinAbs(20., 0.05));
    }

    const DynamicPrintConfig config = process();
    Print print;
    Model model;
    init_print({ test_part("layer_height_adaptive.stl") }, print, model, config);
    const std::vector<std::pair<double, double>> fixed = sliced_layers(print);
    CHECK_THAT(printed_height(fixed, 12.), WithinAbs(12., 1e-3));

    ModelObject &object = *model.objects.front();
    apply_adaptive_layer_height(config, object);
    REQUIRE(object.layer_height_profile.get().size() > 4);
    print.apply(model, config);
    const std::vector<std::pair<double, double>> adaptive = sliced_layers(print);

    size_t dome_layers = 0;
    double thickest_top = 0., thickest_wall = 0., last = 0.;
    for (const auto &[top, height] : adaptive) {
        UNSCOPED_INFO(top << " " << height);
        CHECK(height > 0.08 - 1e-3);
        CHECK(height < 0.28 + 1e-3);
        if (top < 12.)
            thickest_wall = std::max(thickest_wall, height);
        if (top > 16.1)
            ++dome_layers;
        if (top > 19.)
            thickest_top = std::max(thickest_top, height);
        last = top;
    }
    CHECK(thickest_wall > 0.22);
    CHECK(thickest_top < 0.13);
    CHECK(dome_layers >= 28); // 20 with the fixed layer height
    CHECK_THAT(last, WithinAbs(20., 0.1));
    CHECK(double(adaptive.size()) < 1.2 * double(fixed.size()));
    // Layers don't line up with flat faces, so these are off by up to half a layer.
    CHECK_THAT(printed_height(adaptive, 12.), WithinAbs(12., 0.15));
    CHECK_THAT(printed_height(adaptive, 16.), WithinAbs(16., 0.15));
    print.process();
    CHECK(print.objects().front()->step_state_with_warnings(posSupportMaterial).warnings.empty());
}
