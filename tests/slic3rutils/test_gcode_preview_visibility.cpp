// The preview's feature type and option visibility, as kept in the application config between sessions.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>

#include "libvgcode/include/Types.hpp"
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"

using libvgcode::EGCodeExtrusionRole;
using libvgcode::EOptionType;
using libvgcode::ExtrusionRolesVisibility;
using libvgcode::OptionsVisibility;

static size_t idx(EGCodeExtrusionRole role) { return static_cast<size_t>(role); }
static size_t idx(EOptionType type) { return static_cast<size_t>(type); }

TEST_CASE("Preview visibility survives a round trip through the config", "[GCodePreviewVisibility]")
{
    ExtrusionRolesVisibility roles;
    for (size_t i = 0; i < roles.size(); ++i)
        roles[i] = i % 3 != 0;
    ExtrusionRolesVisibility roles_read;
    roles_read.fill(true);
    libvgcode::extrusion_roles_visibility_from_config(libvgcode::extrusion_roles_visibility_to_config(roles), roles_read);
    CHECK(roles_read == roles);

    OptionsVisibility options;
    for (size_t i = 0; i < options.size(); ++i)
        options[i] = i % 2 == 0;
    OptionsVisibility options_read;
    options_read.fill(false);
    libvgcode::options_visibility_from_config(libvgcode::options_visibility_to_config(options), options_read);
    CHECK(options_read == options);
}

TEST_CASE("Each feature type and option has a name of its own", "[GCodePreviewVisibility]")
{
    for (size_t hidden = 0; hidden < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++hidden) {
        ExtrusionRolesVisibility roles;
        roles.fill(true);
        roles[hidden] = false;
        ExtrusionRolesVisibility read;
        read.fill(true);
        libvgcode::extrusion_roles_visibility_from_config(libvgcode::extrusion_roles_visibility_to_config(roles), read);
        CHECK(read == roles);
    }
    for (size_t shown = 0; shown < libvgcode::OPTION_TYPES_COUNT; ++shown) {
        OptionsVisibility options;
        options.fill(false);
        options[shown] = true;
        OptionsVisibility read;
        read.fill(false);
        libvgcode::options_visibility_from_config(libvgcode::options_visibility_to_config(options), read);
        CHECK(read == options);
    }
}

TEST_CASE("Preview visibility is stored by name, not by position", "[GCodePreviewVisibility]")
{
    // Pinned: renaming an entry would lose what users saved.
    OptionsVisibility options;
    options.fill(false);
    options[idx(EOptionType::Seams)] = true;
#if !VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    CHECK(libvgcode::options_visibility_to_config(options) ==
          "Travels=0;Wipes=0;Retractions=0;Unretractions=0;Seams=1;ToolChanges=0;ColorChanges=0;PausePrints=0;CustomGCodes=0");
#endif

    ExtrusionRolesVisibility roles;
    roles.fill(true);
    roles[idx(EGCodeExtrusionRole::InternalInfill)] = false;
    const std::string roles_value = libvgcode::extrusion_roles_visibility_to_config(roles);
    CHECK(roles_value.rfind("None=1;Perimeter=1;ExternalPerimeter=1;OverhangPerimeter=1;InternalInfill=0;", 0) == 0);
    CHECK(roles_value.find("ContinuousFiber=1") != std::string::npos);

    // in any order
    options.fill(false);
    libvgcode::options_visibility_from_config("Seams=1;Travels=1", options);
    CHECK(options[idx(EOptionType::Travels)]);
    CHECK(options[idx(EOptionType::Seams)]);
    CHECK_FALSE(options[idx(EOptionType::Wipes)]);
}

TEST_CASE("Entries missing from the config keep their visibility", "[GCodePreviewVisibility]")
{
    // A first run stores nothing: the defaults stay.
    ExtrusionRolesVisibility roles;
    roles.fill(true);
    roles[idx(EGCodeExtrusionRole::Skirt)] = false;
    const ExtrusionRolesVisibility before = roles;
    libvgcode::extrusion_roles_visibility_from_config("", roles);
    CHECK(roles == before);

    // A value saved before a feature type existed leaves the new one as it was (visible by default).
    roles.fill(true);
    libvgcode::extrusion_roles_visibility_from_config("Perimeter=1;InternalInfill=0;SupportMaterial=0", roles);
    for (size_t i = 0; i < roles.size(); ++i) {
        const bool hidden = i == idx(EGCodeExtrusionRole::InternalInfill) || i == idx(EGCodeExtrusionRole::SupportMaterial);
        CHECK(roles[i] == !hidden);
    }

    OptionsVisibility options;
    options.fill(false);
    options[idx(EOptionType::Seams)] = true;
    libvgcode::options_visibility_from_config("Travels=1", options);
    CHECK(options[idx(EOptionType::Travels)]);
    CHECK(options[idx(EOptionType::Seams)]);
}

TEST_CASE("Unknown and malformed entries in the config are skipped", "[GCodePreviewVisibility]")
{
    OptionsVisibility options;
    options.fill(false);
    options[idx(EOptionType::Seams)] = true;
    const OptionsVisibility before = options;

    // a name from a newer version, entries without a flag or with a flag that is not 0 or 1, stray separators
    libvgcode::options_visibility_from_config(";;FutureOption=1;Travels;Wipes=;Retractions=yes;Seams=2;=1;travels=1;", options);
    CHECK(options == before);

    // the good entries among them still count
    libvgcode::options_visibility_from_config("Bogus;Seams=0;FutureOption=0;Wipes=1", options);
    CHECK_FALSE(options[idx(EOptionType::Seams)]);
    CHECK(options[idx(EOptionType::Wipes)]);
    CHECK_FALSE(options[idx(EOptionType::Travels)]);

    ExtrusionRolesVisibility roles;
    roles.fill(true);
    libvgcode::extrusion_roles_visibility_from_config("FutureFeature=0;Brim=0;not a pair", roles);
    for (size_t i = 0; i < roles.size(); ++i)
        CHECK(roles[i] == (i != idx(EGCodeExtrusionRole::Brim)));
}
