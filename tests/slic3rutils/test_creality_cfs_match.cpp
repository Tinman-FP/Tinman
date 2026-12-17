#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "libslic3r/MaterialType.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/CrealityCfs.hpp"
#include "slic3r/Utils/CrealityPrintAgent.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"

using namespace Slic3r;

namespace {

// A standalone filament collection, built the same way PresetBundle builds its own, so the
// CFS matcher can be exercised without loading the shipped profiles or touching a printer.
struct FilamentTestCollection : public PresetCollection
{
    FilamentTestCollection()
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(),
                           static_print_config_ref(static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults())))
    {}
};

struct FilamentSpec
{
    const char *name;
    const char *filament_id;
    const char *filament_type;
    bool        is_library = false;   // belongs to the Orca Filament Library, not the printer vendor
    bool        is_system  = true;
};

// Load the specs into the collection, then stamp the fields the matcher reads. Done in a second
// pass because load_preset() keeps m_presets sorted, so a reference taken during the first pass
// can be left dangling by a later load.
void populate(PresetCollection &filaments, const std::vector<FilamentSpec> &specs,
              const VendorProfile &vendor, const VendorProfile &library)
{
    for (const FilamentSpec &spec : specs) {
        DynamicPrintConfig config(filaments.default_preset().config);
        config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
        filaments.load_preset(std::string(), spec.name, config, /*select=*/false);
    }
    for (auto it = filaments.begin(); it != filaments.end(); ++it) {
        const auto spec = std::find_if(specs.begin(), specs.end(),
                                       [&](const FilamentSpec &s) { return it->name == s.name; });
        if (spec == specs.end())
            continue;
        it->filament_id  = spec->filament_id;
        it->vendor       = spec->is_library ? &library : &vendor;
        it->is_system    = spec->is_system;
        it->is_default   = false;
        it->is_visible   = true;
        it->is_compatible = true;
    }
}

// What a stock K2 with a 0.4 nozzle sees after the filament_id rework: the vendor's plain generics
// carry no "Creality" in their name (they are "Generic <material> @<scope>"), while the subtype
// variants that do keep a vendor scope are separate products with their own filament_ids.
const std::vector<FilamentSpec> k2_stock_nozzle{
    {"AliZ PLA @System",                       "ALIZ-PLA",     "PLA",  /*is_library=*/true},
    {"Generic PETG @K2-all",                   "PETG-GENERIC", "PETG"},
    {"Generic PLA @K2-all",                    "PLA-GENERIC",  "PLA"},
    {"Generic PLA High Speed @Creality K2-all","PLA-HS",       "PLA"},
    {"Generic PLA Matte @Creality K2-all",     "PLA-MATTE",    "PLA"},
    {"Generic PLA Silk @Creality K2-all",      "PLA-SILK",     "PLA"},
    {"Hyper PLA @K2-all",                      "PLA-HYPER",    "PLA"},
};

std::string match(const std::vector<FilamentSpec> &specs, const std::string &spool_vendor,
                  const std::string &spool_name, const std::string &base_type)
{
    FilamentTestCollection filaments;
    VendorProfile          vendor("Creality");
    VendorProfile          library(PresetBundle::ORCA_FILAMENT_LIBRARY);
    vendor.name  = "Creality";
    library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
    populate(filaments, specs, vendor, library);
    return CrealityPrintAgent::match_filament_preset(filaments, spool_vendor, spool_name, base_type);
}

} // namespace

TEST_CASE("The Creality Hi Moonraker box response exposes loaded CFS slots", "[CFS][Creality]")
{
    const std::string response = R"({"result":{"status":{"box":{
        "T1":{"state":"connect","material_type":["","000003","-1", "000001"],
              "color_value":["","0FF1E1E","-1","000FF00"]},
        "T2":{"state":"None","material_type":["000002","-1","-1","-1"],
              "color_value":["0FFFFFF","-1","-1","-1"]}
    }}}})";
    std::vector<CrealityCfsSlot> slots;
    REQUIRE(parse_creality_cfs_response(response, slots));
    REQUIRE(slots.size() == 2);
    CHECK(slots[0].slot_index == 1);
    CHECK(slots[0].material_type == "PETG");
    CHECK(slots[0].color == "FF1E1E");
    CHECK(slots[1].slot_index == 3);
    CHECK(slots[1].material_type == "PLA");
    CHECK(slots[1].color == "00FF00");
}

TEST_CASE("The Creality Hi CFS parser rejects malformed and absent box responses", "[CFS][Creality]")
{
    std::vector<CrealityCfsSlot> slots;
    CHECK_FALSE(parse_creality_cfs_response("{", slots));
    CHECK_FALSE(parse_creality_cfs_response(R"({"result":{"status":{}}})", slots));
    CHECK(slots.empty());
}

TEST_CASE("The Creality Hi CFS parser skips unknown material IDs", "[CFS][Creality]")
{
    const std::string response = R"({"result":{"status":{"box":{"T1":{"state":"connect",
        "material_type":["999999","000003",null,"-1"],"color_value":["0FFFFFF","0FF1E1E","-1","-1"]}}}}})";
    std::vector<CrealityCfsSlot> slots;
    REQUIRE(parse_creality_cfs_response(response, slots));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_index == 1);
    CHECK(slots[0].material_type == "PETG");
}

// K2-family firmware reports branded/RFID spools with ids outside the generic 0000xx range: a
// Creality CR-Silk PLA (RFID 05001) reports "005001". The printer resolves the name itself in
// box.same_material, so a slot is only dropped when the printer cannot name it either.
TEST_CASE("The Creality K2 Plus CFS parser resolves branded IDs via same_material", "[CFS][Creality]")
{
    const std::string response = R"({"result":{"status":{"box":{
        "same_material":[["005001","0ffffff",["T1A"],"PLA"]],
        "T1":{"state":"connect","material_type":["005001","-1","-1","-1"],
              "color_value":["0ffffff","-1","-1","-1"]},
        "T2":{"state":"None","material_type":["-1","-1","-1","-1"],
              "color_value":["-1","-1","-1","-1"]}
    }}}})";
    std::vector<CrealityCfsSlot> slots;
    REQUIRE(parse_creality_cfs_response(response, slots));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_index == 0);
    CHECK(slots[0].material_type == "PLA");
    CHECK(slots[0].color == "ffffff");
}

TEST_CASE("The Creality CFS parser skips IDs that same_material cannot name", "[CFS][Creality]")
{
    const std::string response = R"({"result":{"status":{"box":{
        "same_material":[["0e1003","0fff014",["T1A"],""]],
        "T1":{"state":"connect","material_type":["0e1003","000003","-1","-1"],
              "color_value":["0fff014","0FF1E1E","-1","-1"]}
    }}}})";
    std::vector<CrealityCfsSlot> slots;
    REQUIRE(parse_creality_cfs_response(response, slots));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_index == 1);
    CHECK(slots[0].material_type == "PETG");
}

TEST_CASE("The Creality CFS parser tolerates a malformed same_material list", "[CFS][Creality]")
{
    const std::string response = R"({"result":{"status":{"box":{
        "same_material":[["005001"],"nonsense",[1,2,3,4]],
        "T1":{"state":"connect","material_type":["000001","-1","-1","-1"],
              "color_value":["0FFFFFF","-1","-1","-1"]}
    }}}})";
    std::vector<CrealityCfsSlot> slots;
    REQUIRE(parse_creality_cfs_response(response, slots));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].material_type == "PLA");
}

// Orca: a CFS spool that names no recognised product must map to the vendor's plain generic. The
// subtype variants ("High Speed", "Matte", "Silk") score just as well on vendor alone, and since
// each is its own product with its own filament_id, letting one of them win sends the printer the
// id of a filament the user does not have loaded.
TEST_CASE("An unbranded CFS spool maps to the vendor's plain generic, not a subtype", "[CFS][Creality]")
{
    CHECK(match(k2_stock_nozzle, "Creality", "", "PLA") == "PLA-GENERIC");
}

// Orca: the vendor bonus reads the preset's owning VendorProfile. "Generic PETG @K2-all" does not
// repeat "Creality" anywhere in its name, so a name based vendor test scored nothing for it and the
// spool fell through to the collection wide first-of-type - an unrelated third party PETG.
TEST_CASE("A CFS spool matches its vendor's presets even when the name omits the vendor", "[CFS][Creality]")
{
    CHECK(match(k2_stock_nozzle, "Creality", "", "PETG") == "PETG-GENERIC");
}

TEST_CASE("A branded CFS spool still beats the generic", "[CFS][Creality]")
{
    CHECK(match(k2_stock_nozzle, "Creality", "Hyper PLA", "PLA") == "PLA-HYPER");
}

// Orca: the specificity penalty must not stop a spool that genuinely asks for a subtype from
// getting it - only unclaimed qualifiers are penalised.
TEST_CASE("A CFS spool that names a subtype gets that subtype", "[CFS][Creality]")
{
    CHECK(match(k2_stock_nozzle, "Creality", "Generic PLA Silk", "PLA") == "PLA-SILK");
    CHECK(match(k2_stock_nozzle, "Creality", "Generic PLA Matte", "PLA") == "PLA-MATTE");
}

// Orca: a third party spool matches no preset by brand or vendor, so it falls back to the first
// visible preset of the same type rather than returning nothing. Which one that is depends on the
// collection's ordering, so only the type is pinned here - what matters is that a PLA spool never
// comes back empty and never comes back as another material.
TEST_CASE("A CFS spool from an unknown vendor falls back to a preset of the same type", "[CFS][Creality]")
{
    const std::string matched = match(k2_stock_nozzle, "SomeOtherBrand", "", "PLA");
    REQUIRE_FALSE(matched.empty());
    const auto spec = std::find_if(k2_stock_nozzle.begin(), k2_stock_nozzle.end(),
                                   [&](const FilamentSpec &s) { return matched == s.filament_id; });
    REQUIRE(spec != k2_stock_nozzle.end());
    CHECK(std::string(spec->filament_type) == "PLA");
}

TEST_CASE("A CFS fallback never selects another material when its type is unavailable", "[CFS][Creality]")
{
    const std::vector<FilamentSpec> no_system_abs{
        {"Generic TPU @System", "TPU-GENERIC", "TPU", /*is_library=*/true},
        {"My ABS", "ABS-USER", "ABS", /*is_library=*/false, /*is_system=*/false},
    };
    CHECK(match(no_system_abs, "Unknown", "", "ABS").empty());
}

// Orca: Creality's bundle also ships third party filaments ("eSUN PLA+ @K2 Plus-all"). Those carry
// Creality's VendorProfile but name their real brand, so the vendor bonus has to accept a name
// match as well as a profile match - otherwise an eSUN spool stops matching its own preset.
TEST_CASE("A third party spool matches its preset inside the printer vendor's bundle", "[CFS][Creality]")
{
    const std::vector<FilamentSpec> with_third_party{
        {"Generic PLA @K2-all",     "PLA-GENERIC", "PLA"},
        {"eSUN PLA+ @K2 Plus-all",  "ESUN-PLA",    "PLA"},   // shipped by Creality, branded eSUN
    };
    CHECK(match(with_third_party, "eSUN", "", "PLA") == "ESUN-PLA");
    // ... and a Creality spool still prefers Creality's own generic over the eSUN preset, which
    // carries Creality's profile too but adds a brand word the spool never claimed.
    CHECK(match(with_third_party, "Creality", "", "PLA") == "PLA-GENERIC");
}

// From a K2 Plus send (2026-11-17): two PCTG spools, orange-red in 1A and yellow in 1D, and a yellow
// PCTG filament whose colour is close to, but not exactly, what the printer reports for 1D. Every
// filament defaulted to 1A, the first PCTG slot, so the printer could have loaded the wrong spool.
TEST_CASE("A filament maps to the CFS slot of its type with the closest colour", "[CFS][Creality][Regression]")
{
    const std::vector<CrealityMappingSlot> slots = {
        {"PCTG", "#E8401C"},               // 1A, orange-red
        {"PLA", "#F2D22E"},                // 1B, yellow but another material
        {"PETG", "#FFFFFF"},               // 1C
        {"PCTG", "#F4D01E"},               // 1D, yellow
        {"PCTG", "#F7D51F", /*external*/ true},
    };

    CHECK(default_creality_mapping_slot(slots, "PCTG", "#FFD700", 0, true) == 3);
    CHECK(default_creality_mapping_slot(slots, "PCTG", "#E8401C", 3, true) == 0); // an exact colour still wins
    CHECK(default_creality_mapping_slot(slots, "PCTG", "#E5442A", 3, true) == 0);

    SECTION("a CFS slot of the type beats a closer external spool")
    {
        CHECK(default_creality_mapping_slot(slots, "PCTG", "#F7D51F", 0, true) == 3);
    }
    SECTION("the external spool is used when no CFS slot has the type")
    {
        const std::vector<CrealityMappingSlot> ext = {{"PLA", "#000000"}, {"ABS", "#202020", true}};
        CHECK(default_creality_mapping_slot(ext, "ABS", "#FFFFFF", 0, true) == 1);
    }
    SECTION("no slot of the type gives no default, so the owner picks one")
    {
        CHECK(default_creality_mapping_slot(slots, "ASA", "#FFD700", 2, true) == -1);
    }
    SECTION("types compare whatever their case")
    {
        CHECK(default_creality_mapping_slot(slots, "pctg", "#FFD700", 0, true) == 3);
        CHECK(default_creality_mapping_slot({{"Petg", "#FFFFFF"}}, "PETG", "#FFFFFF", 0, true) == 0);
    }
    SECTION("an unreadable colour falls back to the first slot of the type")
    {
        CHECK(default_creality_mapping_slot(slots, "PCTG", "", 4, true) == 0);
        CHECK(default_creality_mapping_slot({{"PCTG", "?"}, {"PCTG", "#FFD700"}}, "PCTG", "#FFD700", 0, true) == 1);
    }
}

// From a K2 Plus send (2026-11-20): a Calibration-menu project whose filaments 1-3 are ABS, which no
// spool holds, printed with filament 4 only. The printer lists its spool holder, loaded with TPU, before
// the CFS. Filament 1 defaulted to the spool holder, which starts the whole job from it and greys out
// the other rows.
TEST_CASE("A filament defaults to the external spool only when the plate prints with it and its type matches",
          "[CFS][Creality][Regression]")
{
    const std::vector<CrealityMappingSlot> slots = {
        {"TPU", "#FFFFFF", /*external*/ true}, // spool holder, listed first
        {"PCTG", "#E8401C"},                    // 1A
        {"PLA", "#FFFFFF"},                     // 1B
        {"PETG", "#202020"},                    // 1C
        {"PCTG", "#F4D01E"},                    // 1D
    };

    // Until 2026-12-17 a type no spool held took the CFS slot in the filament's position, a spool of another
    // material (filament sync plan).
    SECTION("a type no spool holds gets no default, neither a CFS slot of another material nor the spool holder")
    {
        CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, false) == -1);
        CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 2, true) == -1);
        CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 7, true) == -1);
        CHECK(default_creality_mapping_slot(slots, "PCTG", "#FFD700", 3, true) == 4);
    }
    SECTION("only a filament the plate prints with defaults to the spool holder of its type")
    {
        CHECK(default_creality_mapping_slot(slots, "TPU", "#FFFFFF", 0, false) == -1);
        CHECK(default_creality_mapping_slot(slots, "TPU", "#FFFFFF", 0, true) == 0);
    }
    SECTION("a printer that lists only its spool holder maps every filament to it, since every job starts from it")
    {
        CHECK(default_creality_mapping_slot({{"TPU", "#FFFFFF", true}}, "ABS", "#000000", 2, false) == 0);
    }
    SECTION("no slots give no selection")
    {
        CHECK(default_creality_mapping_slot({}, "ABS", "#000000", 0, true) == -1);
    }
}

// From a K2 Plus send (2026-12-16): the start G-code loaded the ABS from T1A (START_PRINT ... CFS_SLOT=T1A),
// but the filament profile is black and the CFS held white ABS in T1A and T2B and green ABS in T2A. The
// closest colour mapped filament 1 to T2A, the printer swapped T2A in for T1A, and T2A didn't feed.
TEST_CASE("The slot a job's start G-code loads is its filament's default", "[CFS][Creality][Regression]")
{
    const std::vector<CrealityMappingSlot> slots = {
        {"PLA", "#FFFFFF", /*external*/ true}, // spool holder
        {"ABS", "#FFFFFF"},                     // T1A
        {"ABS", "#72A530"},                     // T2A
        {"ABS", "#FFFFFF"},                     // T2B
        {"PLA", "#000000"},                     // T2C
    };

    CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, true) == 2); // the closest colour, as before
    CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, true, 1) == 1);
    CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, true, 3) == 3);

    SECTION("not when the slot holds another material, is the spool holder, or isn't listed")
    {
        CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, true, 4) == 2);
        CHECK(default_creality_mapping_slot(slots, "PLA", "#FFFFFF", 0, true, 0) == 4);
        CHECK(default_creality_mapping_slot(slots, "ABS", "#000000", 0, true, 5) == 2);
    }
}

TEST_CASE("A job's start G-code names the CFS slot it loads", "[CFS][Creality]")
{
    auto read = [](const std::string& gcode) {
        std::istringstream in(gcode);
        return read_creality_start_cfs_slot(in);
    };

    CHECK(read("; HEADER_BLOCK_START\nG90\nSTART_PRINT EXTRUDER_TEMP=240 BED_TEMP=100 CFS_SLOT=T1A\nG1 X0\n") == "T1A");
    CHECK(read("  start_print cfs_slot=t2b EXTRUDER_TEMP=240\r\n") == "T2B");
    CHECK(read("START_PRINT CFS_SLOT=T12C\n") == "T12C");

    SECTION("only the first START_PRINT command counts, and not in a comment")
    {
        CHECK(read("START_PRINT EXTRUDER_TEMP=240\nSTART_PRINT CFS_SLOT=T1A\n").empty());
        CHECK(read("; machine_start_gcode = START_PRINT CFS_SLOT=T1A\nG28\n").empty());
        CHECK(read("START_PRINT EXTRUDER_TEMP=240 ; CFS_SLOT=T1A\n").empty());
        CHECK(read("START_PRINT_LATE CFS_SLOT=T1A\n").empty());
        CHECK(read("G28\nG1 X10\n").empty());
    }
    SECTION("a value that isn't a slot names none")
    {
        CHECK(read("START_PRINT CFS_SLOT=\n").empty());
        CHECK(read("START_PRINT CFS_SLOT=T1\n").empty());
        CHECK(read("START_PRINT CFS_SLOT=1A\n").empty());
        CHECK(read("START_PRINT CFS_SLOT=TXA\n").empty());
    }
    SECTION("a file that can't be read names none")
    {
        CHECK(read_creality_start_cfs_slot_file("/no/such/folder/job.gcode").empty());
    }
}

TEST_CASE("Material type names compare in one form", "[CFS][MaterialType]")
{
    CHECK(MaterialType::key(" pla matte ") == "PLA-MATTE");
    CHECK(MaterialType::key("PA12_CF") == "PA12-CF");
    CHECK(MaterialType::key("PETG / CF") == "PETG-CF");
    CHECK(MaterialType::key("").empty());

    CHECK(MaterialType::same("petg", "PETG"));
    CHECK(MaterialType::same("PA-CF", "pa cf"));
    CHECK_FALSE(MaterialType::same("PCTG", "PETG"));
    CHECK_FALSE(MaterialType::same("PA", "PA-CF"));
    CHECK_FALSE(MaterialType::same("", ""));
    CHECK_FALSE(MaterialType::same("-", "_"));
}

namespace {
// Reaches the agents' shared slot rule.
struct SlotRule : MoonrakerPrinterAgent
{
    using MoonrakerPrinterAgent::slot_material;
};
} // namespace

// The owner's rule (2026-12-17): the material set on the printer's screen is what syncs. A K2 slot used to sync as
// its plain polymer and a Qidi slot as a broad family, so a PETG-CF spool took a PETG preset and a PAKV one a PA preset.
TEST_CASE("A slot syncs as its own material, then its family, never another", "[CFS][MoonrakerPrinterAgent][MaterialType]")
{
    FilamentTestCollection filaments;
    VendorProfile          vendor("Codex");
    VendorProfile          library(PresetBundle::ORCA_FILAMENT_LIBRARY);
    populate(filaments,
             {{"PETG Codex-Generic", "CODX1", "PETG"}, {"PLA Codex-Generic", "CODX2", "PLA"}, {"PA-CF Codex-Generic", "CODX3", "PA-CF"}},
             vendor, library);

    CHECK(SlotRule::slot_material(filaments, " petg ") == "PETG");
    CHECK(SlotRule::slot_material(filaments, "PLA Matte") == "PLA");
    CHECK(SlotRule::slot_material(filaments, "PA12_CF") == "PA-CF");
    CHECK(SlotRule::slot_material(filaments, "PETG-CF") == "PETG-CF");
    CHECK(SlotRule::slot_material(filaments, "PAKV") == "PAKV");
    CHECK(SlotRule::slot_material(filaments, "PCTG") == "PCTG");

    SECTION("its own material before its family")
    {
        populate(filaments, {{"PLA Matte Codex-Generic", "CODX4", "PLA Matte"}}, vendor, library);
        CHECK(SlotRule::slot_material(filaments, "pla matte") == "PLA-MATTE");
    }
    SECTION("only presets for the selected printer count")
    {
        for (auto it = filaments.begin(); it != filaments.end(); ++it)
            if (it->name == "PETG Codex-Generic")
                it->is_compatible = false;
        CHECK(SlotRule::slot_material(filaments, "PETG HF") == "PETG-HF");
    }
}
