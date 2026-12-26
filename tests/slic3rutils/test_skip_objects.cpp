#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/SkipObjects.hpp"

using namespace Slic3r;

namespace {

// A Klipper printer on its second object of three, as Moonraker answers. The first has been skipped.
const char* print_reply = R"({"result":{"eventtime":1.0,"status":{
    "print_stats":{"state":"printing","filename":"plate.gcode","total_duration":120.5,"print_duration":60.0},
    "exclude_object":{
        "objects":[
            {"name":"BRACKET_ID_0_COPY_0","center":[15,15],"polygon":[[10,10],[20,10],[20,20],[10,20]]},
            {"name":"BRACKET_ID_0_COPY_1","center":[45,15],"polygon":[[40,10],[50,10],[50,20],[40,20]]},
            {"name":"CLIP.STL_ID_1_COPY_0"}],
        "excluded_objects":["BRACKET_ID_0_COPY_0"],
        "current_object":"BRACKET_ID_0_COPY_1"}}}})";

ObjectsPrint read(const std::string& reply)
{
    ObjectsPrint print;
    std::string  error;
    REQUIRE(parse_printed_objects(reply, print, error));
    CHECK(error.empty());
    return print;
}

ObjectsPrint read_status(const std::string& status) { return read(R"({"result":{"status":)" + status + "}}"); }

} // namespace

TEST_CASE("A Klipper printer's status lists the running job's objects", "[SkipObjects]")
{
    const ObjectsPrint print = read(print_reply);

    CHECK(print.supported);
    CHECK(print.running);
    CHECK(print.filename == "plate.gcode");
    CHECK(print.duration == 120.5);
    REQUIRE(print.objects.size() == 3);
    CHECK(print.objects[0].skipped);
    CHECK_FALSE(print.objects[0].printing);
    CHECK_FALSE(print.objects[1].skipped);
    CHECK(print.objects[1].printing);
    CHECK(print.objects[1].outline == Pointfs{{40, 10}, {50, 10}, {50, 20}, {40, 20}});
    CHECK_FALSE(print.objects[2].skipped);
    CHECK_FALSE(print.objects[2].printing);
    CHECK(print.objects[2].outline.empty());
}

TEST_CASE("A printer without objects to skip is told apart from one that can't skip", "[SkipObjects]")
{
    const std::string stats = R"({"print_stats":{"state":"printing","filename":"a.gcode"})";
    // Klipper answers {} for a section its configuration doesn't have.
    CHECK_FALSE(read_status(stats + R"(,"exclude_object":{}})").supported);
    CHECK_FALSE(read_status(stats + "}").supported);

    const ObjectsPrint unnamed = read_status(stats + R"(,"exclude_object":{"objects":[],"excluded_objects":[],"current_object":null}})");
    CHECK(unnamed.supported);
    CHECK(unnamed.running);
    CHECK(unnamed.objects.empty());
}

TEST_CASE("Only a printing or paused job has objects to skip", "[SkipObjects]")
{
    const auto running = [](const std::string& state) { return read_status(R"({"print_stats":{"state":")" + state + R"("}})").running; };
    CHECK(running("printing"));
    CHECK(running("paused"));
    CHECK_FALSE(running("standby"));
    CHECK_FALSE(running("complete"));
    CHECK_FALSE(running("cancelled"));
    CHECK_FALSE(running("error"));
}

TEST_CASE("A reply that isn't a print status is reported", "[SkipObjects]")
{
    const std::string reply = GENERATE("", "<html>login</html>", "{}", R"({"error":{"code":503,"message":"Klippy Host not connected"}})",
                                       R"({"result":{"status":{"print_stats":{"state":"printing"},"exclude_object":{"objects":[{"name":5}]}}}})",
                                       R"({"result":{"status":{"print_stats":{"state":"printing"},"exclude_object":{"objects":[{"name":"A","polygon":[[1]]}]}}}})");
    CAPTURE(reply);
    ObjectsPrint print;
    std::string  error;
    CHECK_FALSE(parse_printed_objects(reply, print, error));
    CHECK_FALSE(error.empty());
    CHECK(print.objects.empty());
}

TEST_CASE("An object is only skipped in the job it was chosen in", "[SkipObjects]")
{
    const ObjectsPrint seen = read(print_reply);
    const std::string  name = "BRACKET_ID_0_COPY_1";
    ObjectsPrint       now  = seen;
    now.duration += 30;
    CHECK(check_skip_object(seen, now, name) == SkipObjectCheck::Ok);
    CHECK(check_skip_object(seen, now, "BRACKET_ID_0_COPY_0") == SkipObjectCheck::AlreadySkipped);
    CHECK(check_skip_object(seen, now, "GONE") == SkipObjectCheck::NotFound);

    SECTION("The print has ended")
    {
        now.running = false;
        CHECK(check_skip_object(seen, now, name) == SkipObjectCheck::NotRunning);
    }
    SECTION("Another file is printing")
    {
        now.filename = "other.gcode";
        CHECK(check_skip_object(seen, now, name) == SkipObjectCheck::OtherJob);
    }
    SECTION("The same file has been started again")
    {
        now.duration = 5;
        CHECK(check_skip_object(seen, now, name) == SkipObjectCheck::OtherJob);
    }
    SECTION("It is the last object")
    {
        now.objects[2].skipped = true;
        CHECK(check_skip_object(seen, now, name) == SkipObjectCheck::LastObject);
    }
    SECTION("Its name would not reach Klipper whole")
    {
        now.objects[1].name = "BRACKET 1";
        CHECK(check_skip_object(seen, now, "BRACKET 1") == SkipObjectCheck::UnusableName);
    }
}

TEST_CASE("The skip command names one object and nothing else", "[SkipObjects]")
{
    CHECK(skip_object_script("CLIP.STL_ID_1_COPY_0") == "EXCLUDE_OBJECT NAME=CLIP.STL_ID_1_COPY_0");
    CHECK(skip_object_script("HALTERUNG_\xC3\x9C_ID_1_COPY_0") == "EXCLUDE_OBJECT NAME=HALTERUNG_\xC3\x9C_ID_1_COPY_0");
    const std::string unusable = GENERATE("", "A B", "A\nM112", "A\r", "A\tB", "A;B", "A#B", "A*B", "A\"B", "A'B", "A\\B");
    CAPTURE(unusable);
    CHECK(skip_object_script(unusable).empty());
}

TEST_CASE("Objects are labelled without the suffix that tells instances apart", "[SkipObjects]")
{
    CHECK(printed_object_label("BRACKET_ID_0_COPY_1") == "BRACKET");
    CHECK(printed_object_label("clip.stl_id_12_copy_10") == "clip.stl");
    CHECK(printed_object_label("PA_TOWER_39_3600_ID_3_COPY_0") == "PA_TOWER_39_3600");
    CHECK(printed_object_label("CUBE") == "CUBE");
    CHECK(printed_object_label("_ID_0_COPY_0") == "_ID_0_COPY_0");
}

TEST_CASE("A click on the map finds the object under it", "[SkipObjects]")
{
    std::vector<PrintedObject> objects = read(print_reply).objects;
    CHECK(printed_object_at(objects, {15, 15}) == 0);
    CHECK(printed_object_at(objects, {45, 12}) == 1);
    CHECK(printed_object_at(objects, {30, 15}) == -1);
    CHECK(printed_object_at({}, {0, 0}) == -1);

    // A small part inside a frame's outline
    PrintedObject frame;
    frame.outline = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    objects.push_back(frame);
    CHECK(printed_object_at(objects, {15, 15}) == 0);
    CHECK(printed_object_at(objects, {80, 80}) == 3);
}

TEST_CASE("The Device tab offers to skip objects on Klipper printers reached through Moonraker", "[SkipObjects]")
{
    const auto offered = [](const std::string& flavor, const std::string& type, const std::string& host) {
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"gcode_flavor", flavor}, {"host_type", type}, {"print_host", host}});
        return can_skip_objects(config);
    };
    CHECK(offered("klipper", "moonraker", "printer.local"));
    CHECK(offered("klipper", "octoprint", "printer.local"));
    CHECK_FALSE(offered("klipper", "moonraker", ""));
    CHECK_FALSE(offered("klipper", "crealityprint", "printer.local"));
    CHECK_FALSE(offered("klipper", "elegoolink", "printer.local"));
    CHECK_FALSE(offered("marlin2", "prusalink", "printer.local"));
    CHECK_FALSE(offered("marlin", "octoprint", "printer.local"));
    CHECK_FALSE(can_skip_objects(DynamicPrintConfig()));
}
