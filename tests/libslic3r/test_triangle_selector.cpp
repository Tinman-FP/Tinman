#include <catch2/catch_all.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <algorithm>
#include "libslic3r/libslic3r.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>
#include <cstddef>
#include <string>

using namespace Slic3r;

// A sphere gives well over ExtruderMax original facets, so every extruder state can be assigned
// to a facet of its own without any splitting getting in the way.
static TriangleMesh test_mesh() { return make_sphere(5., 2 * PI / 24); }

// Read the nibble_idx-th 4-bit group of a serialized bitstream, least significant bit first.
static int nibble_at(const std::vector<bool> &bitstream, size_t nibble_idx)
{
    int n = 0;
    for (size_t bit = 0; bit < 4; ++bit)
        n |= int(bitstream[nibble_idx * 4 + bit]) << bit;
    return n;
}

TEST_CASE("Every extruder state survives a serialize/deserialize round trip", "[TriangleSelector]")
{
    const TriangleMesh mesh      = test_mesh();
    const int          max_state = int(EnforcerBlockerType::ExtruderMax);
    REQUIRE(int(mesh.its.indices.size()) >= max_state);

    TriangleSelector selector(mesh);
    for (int state = 1; state <= max_state; ++state)
        selector.set_facet(state - 1, EnforcerBlockerType(state));

    TriangleSelector restored(mesh);
    restored.deserialize(selector.serialize());

    for (int state = 1; state <= max_state; ++state) {
        INFO("Extruder " << state);
        REQUIRE(restored.has_facets(EnforcerBlockerType(state)));
        REQUIRE(restored.num_facets(EnforcerBlockerType(state)) == 1);
    }
}

TEST_CASE("Serialized data reports the extruder states it uses", "[TriangleSelector]")
{
    const TriangleMesh mesh = test_mesh();
    TriangleSelector   selector(mesh);
    selector.set_facet(0, EnforcerBlockerType::Extruder16);
    selector.set_facet(1, EnforcerBlockerType::Extruder32);

    const TriangleSelector::TriangleSplittingData data = selector.serialize();

    REQUIRE(data.used_states.size() == size_t(EnforcerBlockerType::ExtruderMax) + 1);
    REQUIRE(data.used_states[size_t(EnforcerBlockerType::Extruder16)]);
    REQUIRE(data.used_states[size_t(EnforcerBlockerType::Extruder32)]);
    REQUIRE_FALSE(data.used_states[size_t(EnforcerBlockerType::Extruder17)]);

    SECTION("used_states recomputed from the bitstream agrees") {
        TriangleSelector::TriangleSplittingData recomputed = data;
        recomputed.reset_used_states();
        recomputed.update_used_states(0);
        REQUIRE(recomputed.used_states == data.used_states);
    }

    SECTION("has_facets on the raw data agrees") {
        REQUIRE(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder32));
        REQUIRE_FALSE(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder17));
    }
}

// States 3..17 must keep the pre-existing encoding ("11" prefix plus one nibble of state-3) so
// projects written by older builds stay readable and newly written ones stay readable by them.
TEST_CASE("Extruder states up to 17 keep the single-nibble encoding", "[TriangleSelector]")
{
    const int state = GENERATE(3, 8, 16, 17);

    TriangleSelector selector(test_mesh());
    selector.set_facet(0, EnforcerBlockerType(state));
    const std::vector<bool> bitstream = selector.serialize().bitstream;

    INFO("Extruder " << state);
    // Two nibbles: the "11"-prefixed leaf code, then the state itself.
    REQUIRE(bitstream.size() == 8);
    REQUIRE(nibble_at(bitstream, 0) == 0b1100);
    REQUIRE(nibble_at(bitstream, 1) == state - 3);
}

// States 18 and above set the state nibble to 0b1111 and carry (state-18) in one more nibble.
TEST_CASE("Extruder states above 17 are encoded in a second nibble", "[TriangleSelector]")
{
    const int state = GENERATE(18, 25, 32);

    TriangleSelector selector(test_mesh());
    selector.set_facet(0, EnforcerBlockerType(state));
    const std::vector<bool> bitstream = selector.serialize().bitstream;

    INFO("Extruder " << state);
    REQUIRE(bitstream.size() == 12);
    REQUIRE(nibble_at(bitstream, 0) == 0b1100);
    REQUIRE(nibble_at(bitstream, 1) == 0b1111);
    REQUIRE(nibble_at(bitstream, 2) == state - 18);
}

// Model.cpp writes these hex strings into the 3MF for colored mesh imports; the selector must
// decode exactly the states CONST_FILAMENTS assigns to them.
TEST_CASE("Extruder states match the CONST_FILAMENTS hex encoding", "[TriangleSelector]")
{
    struct Case { const char *hex; int state; };
    const auto c = GENERATE(values<Case>({
        {"8", 2}, {"0C", 3}, {"DC", 16}, {"EC", 17}, {"0FC", 18}, {"EFC", 32},
    }));

    // get_triangle_as_string emits the nibbles most significant first, so read the hex backwards.
    const std::string hex = c.hex;
    std::vector<bool> bitstream;
    for (auto it = hex.rbegin(); it != hex.rend(); ++it) {
        const int nibble = *it >= 'A' ? (*it - 'A' + 10) : (*it - '0');
        for (int bit = 0; bit < 4; ++bit)
            bitstream.push_back((nibble >> bit) & 1);
    }

    TriangleSelector::TriangleSplittingData data;
    data.triangles_to_split.emplace_back(0, 0);
    data.bitstream = bitstream;

    INFO("Hex " << c.hex << " -> extruder " << c.state);
    REQUIRE(TriangleSelector::has_facets(data, EnforcerBlockerType(c.state)));
}

// Pack 4-bit codes into a bitstream, least significant bit first, in the order the decoder reads them.
static std::vector<bool> pack_nibbles(const std::vector<int> &nibbles)
{
    std::vector<bool> bitstream;
    for (const int nibble : nibbles)
        for (int bit = 0; bit < 4; ++bit)
            bitstream.push_back((nibble >> bit) & 1);
    return bitstream;
}

TEST_CASE("A valid paint stream with nested splits round-trips bit for bit", "[TriangleSelector]")
{
    const TriangleMesh mesh = test_mesh();

    TriangleSelector::TriangleSplittingData data;
    data.triangles_to_split.emplace_back(0, 0);
    // A three-side split whose children, in stream order, are: a one-side split (side 2) into two
    // leaves, a two-side split (side 1) into leaves of states 20, 0 and 8, then two plain leaves.
    const std::vector<int> triangle_0 = {0b0011,
                                         0b1001, 0b1000, 0b0100,
                                         0b0110, 0b1100, 0b1111, 20 - 18, 0b0000, 0b1100, 8 - 3,
                                         0b1000,
                                         0b0100};
    data.bitstream = pack_nibbles(triangle_0);
    data.triangles_to_split.emplace_back(5, int(data.bitstream.size()));
    const std::vector<bool> triangle_5 = pack_nibbles({0b1100, 3 - 3});
    data.bitstream.insert(data.bitstream.end(), triangle_5.begin(), triangle_5.end());
    data.reset_used_states();
    REQUIRE(data.update_used_states(0));

    TriangleSelector restored(mesh);
    restored.deserialize(data);

    REQUIRE(restored.num_facets(EnforcerBlockerType::Extruder20) == 1);
    REQUIRE(restored.num_facets(EnforcerBlockerType::Extruder3) == 1);
    REQUIRE(restored.serialize() == data);
}

TEST_CASE("A truncated or malformed paint stream drops only the damaged triangle", "[TriangleSelector][Regression]")
{
    struct Case { const char *name; std::vector<int> nibbles; };
    const auto c = GENERATE(values<Case>({
        {"three-side split missing two children", {0b0011, 0b1000, 0b1000}},
        {"leaf missing its state nibble",         {0b1100}},
        {"leaf missing its second state nibble",  {0b1100, 0b1111}},
        {"splits nested past the end",            {0b0011, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
                                                    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF}},
        {"one-side split of the nonexistent side 3", {0b1101, 0b1000, 0b1000}},
    }));
    INFO(c.name);

    const TriangleMesh mesh = test_mesh();
    TriangleSelector   intact(mesh);
    intact.set_facet(0, EnforcerBlockerType::Extruder2);

    // Triangle 0 stays intact, triangle 1 carries the damaged stream.
    TriangleSelector::TriangleSplittingData data = intact.serialize();
    data.triangles_to_split.emplace_back(1, int(data.bitstream.size()));
    const std::vector<bool> damaged = pack_nibbles(c.nibbles);
    data.bitstream.insert(data.bitstream.end(), damaged.begin(), damaged.end());

    TriangleSelector restored(mesh);
    REQUIRE_NOTHROW(restored.deserialize(data));
    // Triangle 1 unwinds completely, so the selector holds exactly the intact paint.
    REQUIRE(restored.serialize() == intact.serialize());

    REQUIRE_NOTHROW(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder3));

    TriangleSelector::TriangleSplittingData recomputed = data;
    recomputed.reset_used_states();
    REQUIRE_FALSE(recomputed.update_used_states(0));
    REQUIRE(std::none_of(recomputed.used_states.begin(), recomputed.used_states.end(), [](bool used) { return used; }));
}

static double facet_area(const indexed_triangle_set &its, const stl_triangle_vertex_indices &f)
{
    return 0.5 * double((its.vertices[f(1)] - its.vertices[f(0)]).cross(its.vertices[f(2)] - its.vertices[f(0)]).norm());
}

static double painted_area(const indexed_triangle_set &its)
{
    double area = 0.;
    for (const stl_triangle_vertex_indices &f : its.indices)
        area += facet_area(its, f);
    return area;
}

static std::unique_ptr<TriangleSelector::Cursor> circle(const Vec3f &center, const Vec3f &camera, float radius)
{
    return TriangleSelector::SinglePointCursor::cursor_factory(center, camera, radius, TriangleSelector::CIRCLE, Transform3d::Identity(),
                                                               TriangleSelector::ClippingPlane());
}

TEST_CASE("A 0.1 mm brush paints a disc of its size without over-splitting", "[TriangleSelector]")
{
    // One right triangle with 100 mm legs: a dab in its middle is split down from far above the brush size.
    const TriangleMesh mesh(indexed_triangle_set{{{0, 1, 2}}, {{0.f, 0.f, 0.f}, {100.f, 0.f, 0.f}, {0.f, 100.f, 0.f}}});
    const Vec3f        center(30.f, 30.f, 0.f);
    const Vec3f        camera(30.f, 30.f, 50.f);

    TriangleSelector fine(mesh);
    fine.select_patch(0, circle(center, camera, 0.1f), EnforcerBlockerType::ENFORCER, Transform3d::Identity(), true);
    TriangleSelector coarse(mesh);
    coarse.select_patch(0, circle(center, camera, 0.4f), EnforcerBlockerType::ENFORCER, Transform3d::Identity(), true);
    const size_t fine_bits   = fine.serialize().bitstream.size();
    const size_t coarse_bits = coarse.serialize().bitstream.size();
    INFO("0.1 mm dab: " << fine_bits << " bits, 0.4 mm dab: " << coarse_bits << " bits");

    const indexed_triangle_set painted = fine.get_facets(EnforcerBlockerType::ENFORCER);
    REQUIRE(!painted.indices.empty());
    // Only triangles wholly under the brush are painted, so the patch stays inside the disc. A triangle crossing the
    // brush edge is split down to the 0.1 / 5 mm limit, so everything 0.02 mm inside the edge is painted.
    for (const Vec3f &v : painted.vertices)
        REQUIRE((v - center).norm() <= 0.1f + 1e-5f);
    REQUIRE(painted_area(painted) <= PI * sqr(0.1) + 1e-6);
    REQUIRE(painted_area(painted) >= PI * sqr(0.1 - 0.02) - 1e-6);

    // The selector splits down to radius / 5 along the brush edge, so the smaller dab costs about what a 0.4 mm one does.
    REQUIRE(fine_bits < 2 * coarse_bits);

    SECTION("the painting saves and loads back unchanged") {
        TriangleSelector restored(mesh);
        restored.deserialize(fine.serialize());
        REQUIRE(restored.serialize() == fine.serialize());
        REQUIRE(painted_area(restored.get_facets(EnforcerBlockerType::ENFORCER)) == Catch::Approx(painted_area(painted)));
    }

    SECTION("a 20 mm stroke stays a thin band") {
        TriangleSelector stroke(mesh);
        stroke.select_patch(0, TriangleSelector::DoublePointCursor::cursor_factory(Vec3f(20.f, 30.f, 0.f), Vec3f(40.f, 30.f, 0.f), Vec3f(20.f, 30.f, 50.f), 0.1f,
                                                                                   TriangleSelector::CIRCLE, Transform3d::Identity(),
                                                                                   TriangleSelector::ClippingPlane()),
                            EnforcerBlockerType::ENFORCER, Transform3d::Identity(), true);
        const indexed_triangle_set band = stroke.get_facets(EnforcerBlockerType::ENFORCER);
        for (const Vec3f &v : band.vertices)
            REQUIRE(std::abs(v.y() - 30.f) <= 0.1f + 1e-5f);
        // A 20 mm x 0.2 mm capsule, less at most the 0.02 mm split limit all round.
        REQUIRE(painted_area(band) <= 20. * 0.2 + PI * sqr(0.1) + 1e-6);
        REQUIRE(painted_area(band) >= 20. * (0.2 - 2. * 0.02) + PI * sqr(0.1 - 0.02) - 1e-6);
        // Bounded by the stroke's outline over the split limit, not by the 5000 mm^2 triangle it lies on.
        INFO("20 mm stroke: " << stroke.serialize().bitstream.size() << " bits");
        REQUIRE(stroke.serialize().bitstream.size() < 200000);
    }
}

TEST_CASE("The height range cursor paints every facet between two heights", "[TriangleSelector]")
{
    // A 10 mm cube whose faces are 10 mm triangles, lifted 5 mm: the band is given in world Z.
    const TriangleMesh mesh  = make_cube(10., 10., 10.);
    Transform3d        trafo = Transform3d::Identity();
    trafo.translate(Vec3d(0., 0., 5.));
    const float z_world = 8.f; // mesh Z 3
    const float height  = 2.f; // up to mesh Z 5

    auto paint_band = [&](TriangleSelector &selector, EnforcerBlockerType state) {
        // The start facet does not matter: the cursor starts from every facet crossing the band.
        selector.select_patch(0, TriangleSelector::SinglePointCursor::cursor_factory(z_world, Vec3f(5.f, -50.f, 4.f), height, trafo,
                                                                                     TriangleSelector::ClippingPlane()),
                              state, Transform3d::Identity(), true);
    };

    TriangleSelector selector(mesh);
    paint_band(selector, EnforcerBlockerType::ENFORCER);
    const indexed_triangle_set painted = selector.get_facets(EnforcerBlockerType::ENFORCER);
    REQUIRE(!painted.indices.empty());

    // Nothing outside the band, within the cursor's 0.02 mm tolerance.
    for (const Vec3f &v : painted.vertices) {
        REQUIRE(v.z() >= 3.f - 0.02f - 1e-5f);
        REQUIRE(v.z() <= 5.f + 0.02f + 1e-5f);
    }

    // All four walls, those facing away from the camera too: each 10 mm x 2 mm, less up to the 0.1 mm split limit
    // at either edge of the band.
    std::array<double, 4> wall_area{};
    for (const stl_triangle_vertex_indices &f : painted.indices) {
        const Vec3f n = its_face_normal(painted, f);
        REQUIRE(std::abs(n.z()) < 1e-4f);
        wall_area[std::abs(n.x()) > 0.5f ? (n.x() > 0.f ? 0 : 1) : (n.y() > 0.f ? 2 : 3)] += facet_area(painted, f);
    }
    for (const double area : wall_area) {
        REQUIRE(area >= 10. * (2. - 2. * 0.1));
        REQUIRE(area <= 10. * (2. + 2. * 0.02) + 1e-4);
    }

    SECTION("erasing a band clears only that band") {
        TriangleSelector all(mesh);
        for (int facet = 0; facet < int(mesh.its.indices.size()); ++facet)
            all.set_facet(facet, EnforcerBlockerType::ENFORCER);
        paint_band(all, EnforcerBlockerType::NONE);
        REQUIRE(painted_area(all.get_facets(EnforcerBlockerType::ENFORCER)) == Catch::Approx(600. - painted_area(painted)).margin(1e-3));
    }
}
