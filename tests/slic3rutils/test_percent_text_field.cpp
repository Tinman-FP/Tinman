#include "slic3r/GUI/Field.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <boost/any.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <wx/string.h>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {
// Parses typed text without a window: check_value = false clears the value instead of showing an error.
class TestTextCtrl : public TextCtrl {
public:
    explicit TestTextCtrl(const std::string& opt_key) : TextCtrl(*print_config_def.get(opt_key), opt_key + "#0") {}
    boost::any parse(const wxString& text)
    {
        wxString str = text;
        get_value_by_opt_type(str, false);
        return m_value;
    }
};
}

TEST_CASE("Per-filament percent fields accept a trailing percent sign", "[TextCtrlField]")
{
    for (const char* opt_key : {"filament_shrink", "filament_shrinkage_compensation_z", "retract_before_wipe"}) {
        CAPTURE(opt_key);
        REQUIRE(print_config_def.get(opt_key)->type == coPercents);
        TestTextCtrl field(opt_key);
        const boost::any with_sign = field.parse("99.6%");
        REQUIRE_FALSE(with_sign.empty());
        CHECK(boost::any_cast<double>(with_sign) == Catch::Approx(99.6));
        const boost::any without_sign = field.parse("99.6");
        REQUIRE_FALSE(without_sign.empty());
        CHECK(boost::any_cast<double>(without_sign) == Catch::Approx(99.6));
    }
}

TEST_CASE("Plain float fields still reject a percent sign", "[TextCtrlField]")
{
    REQUIRE(print_config_def.get("filament_diameter")->type == coFloats);
    TestTextCtrl field("filament_diameter");
    CHECK(field.parse("1.75%").empty());
    const boost::any plain = field.parse("1.75");
    REQUIRE_FALSE(plain.empty());
    CHECK(boost::any_cast<double>(plain) == Catch::Approx(1.75));
}
