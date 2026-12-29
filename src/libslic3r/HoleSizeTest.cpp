#include "HoleSizeTest.hpp"

#include "HoleCompensation.hpp"
#include "libslic3r.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace Slic3r {

std::string hole_size_test_to_json(const HoleSizeTest &test)
{
    nlohmann::json readings = nlohmann::json::array();
    for (const auto &rows : test.readings) {
        nlohmann::json row = nlohmann::json::array();
        for (const std::optional<double> &reading : rows)
            row.push_back(reading ? nlohmann::json(*reading) : nlohmann::json());
        readings.push_back(std::move(row));
    }
    return nlohmann::json{{"printed_with", hole_corrections_to_string(test.printed_with)}, {"readings", std::move(readings)}}.dump();
}

std::optional<HoleSizeTest> hole_size_test_from_json(const std::string &text)
{
    const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object() || !json.contains("printed_with") || !json["printed_with"].is_string() || !json.contains("readings"))
        return {};
    const nlohmann::json &readings     = json["readings"];
    const auto            printed_with = parse_hole_corrections(json["printed_with"].get<std::string>());
    if (!printed_with || !readings.is_array() || readings.size() != hole_test_diameters.size())
        return {};
    HoleSizeTest test;
    test.printed_with = *printed_with;
    for (size_t size = 0; size < readings.size(); ++size) {
        if (!readings[size].is_array() || readings[size].size() != hole_test_rows)
            return {};
        for (size_t row = 0; row < hole_test_rows; ++row)
            if (const nlohmann::json &reading = readings[size][row]; reading.is_number())
                test.readings[size][row] = reading.get<double>();
            else if (!reading.is_null())
                return {};
    }
    return test;
}

bool HoleTestReview::has_error() const
{
    return std::any_of(issues.begin(), issues.end(), [](const auto &issue) {
        return issue.first == HoleTestIssue::NoReadings || issue.first == HoleTestIssue::Unlikely || issue.first == HoleTestIssue::CorrectionTooBig;
    });
}

HoleTestReview review_hole_size_test(const HoleSizeTest &test)
{
    HoleTestReview  review;
    HoleCorrections corrections;
    for (size_t size = 0; size < hole_test_diameters.size(); ++size) {
        const double diameter = hole_test_diameters[size];
        double       sum = 0., smallest = 0., largest = 0.;
        int          count = 0;
        bool         likely = true;
        for (const std::optional<double> &reading : test.readings[size])
            if (reading) {
                // Half a hole, or 1.5 mm off, is a slip of the finger or another hole's reading.
                likely &= std::abs(*reading - diameter) <= std::min(max_hole_correction, 0.5 * diameter);
                smallest = count == 0 ? *reading : std::min(smallest, *reading);
                largest  = count == 0 ? *reading : std::max(largest, *reading);
                sum += *reading;
                ++count;
            }
        if (count == 0)
            continue;
        if (!likely) {
            review.issues.emplace_back(HoleTestIssue::Unlikely, diameter);
            continue;
        }
        if (largest - smallest > hole_test_noise + EPSILON)
            review.issues.emplace_back(HoleTestIssue::RowsDiffer, diameter);
        const double missing    = diameter - sum / count;
        const double correction = std::round((hole_correction(test.printed_with, diameter) + missing) * 1000.) / 1000.;
        review.largest_error    = std::max(review.largest_error, std::abs(missing));
        if (std::abs(correction) > max_hole_correction)
            review.issues.emplace_back(HoleTestIssue::CorrectionTooBig, diameter);
        corrections.push_back({diameter, correction});
    }
    const HoleCorrections measured    = corrections;
    const auto            is_measured = [&measured](const HoleCorrection &entry) {
        return std::any_of(measured.begin(), measured.end(), [&entry](const HoleCorrection &m) { return std::abs(m.diameter - entry.diameter) < EPSILON; });
    };
    // A size left out keeps its correction. Without this, measuring only the small holes again would give theirs to the large ones.
    std::copy_if(test.printed_with.begin(), test.printed_with.end(), std::back_inserter(corrections), [&is_measured](const HoleCorrection &entry) { return !is_measured(entry); });
    std::sort(corrections.begin(), corrections.end(), [](const HoleCorrection &a, const HoleCorrection &b) { return a.diameter < b.diameter; });
    for (size_t i = 1; i + 1 < corrections.size(); ++i)
        if (is_measured(corrections[i]) && std::abs(corrections[i].correction - hole_correction({corrections[i - 1], corrections[i + 1]}, corrections[i].diameter)) > hole_test_noise + EPSILON)
            review.issues.emplace_back(HoleTestIssue::Uneven, corrections[i].diameter);
    if ((measured.empty() || corrections.size() < 2) && !review.has_error())
        review.issues.emplace_back(HoleTestIssue::NoReadings, 0.);
    if (!review.has_error())
        review.corrections = std::move(corrections);
    return review;
}

} // namespace Slic3r
