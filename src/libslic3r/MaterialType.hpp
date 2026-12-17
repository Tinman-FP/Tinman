#pragma once

#include <string>
#include <vector>

namespace Slic3r {

struct MaterialTypeInfo {
    std::string name;
    int min_temp;
    int max_temp;
    int chamber_min_temp;
    int chamber_max_temp;
    double adhesion_coefficient;
    double yield_strength;
    double thermal_length;
};

class MaterialType {
public:
    static const std::vector<MaterialTypeInfo>& all();

    static const MaterialTypeInfo* find(const std::string& name);

    // The form material type names are compared in, so the names a printer, a filament preset and a dialog use for one
    // material agree: upper case, with spaces, '_' and '/' as '-', and no leading, trailing or repeated '-'.
    // " pla matte" -> "PLA-MATTE", "PA12_CF" -> "PA12-CF".
    static std::string key(const std::string& type);
    // Whether two material type names name the same material; an empty name names none.
    static bool same(const std::string& a, const std::string& b);
    // The family a type belongs to, for syncing a printer's slot when no filament preset has its exact type: a
    // variant drops its modifier ("PLA Matte" -> "PLA"), a reinforced type keeps its fibre ("PA12-CF" -> "PA-CF").
    // A name counts only where it stands on its own, so "PPA" isn't PA, "PAKV" isn't PA and "PCTG" isn't PC or PETG.
    // A type of no known family comes back as its key.
    static std::string family(const std::string& type);

    static bool get_temperature_range(const std::string& type, int& min_temp, int& max_temp);
    static bool get_chamber_temperature_range(const std::string& type, int& chamber_min_temp, int& chamber_max_temp);
    static bool get_adhesion_coefficient(const std::string& type, double& adhesion_coefficient);
    static bool get_yield_strength(const std::string& type, double& yield_strength);
    static bool get_thermal_length(const std::string& type, double& thermal_length);
};

} // namespace Slic3r
