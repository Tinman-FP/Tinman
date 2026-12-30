#include "RoundSizeTest.hpp"

#include "Point.hpp"
#include "RoundCompensation.hpp"
#include "libslic3r.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

const std::vector<double>& size_test_diameters(RoundShape shape)
{
    static const std::vector<double> holes{2., 3., 4., 5., 6., 8., 10., 16.};
    static const std::vector<double> bosses{4., 6., 10., 14., 20.};
    return shape == RoundShape::Hole ? holes : bosses;
}

RoundSizeTest::RoundSizeTest(RoundShape shape, SizeCorrections printed_with, std::optional<double> xy_compensation)
    : shape(shape), printed_with(std::move(printed_with)), xy_compensation(xy_compensation), readings(size_test_diameters(shape).size())
{}

std::string round_size_test_to_json(const RoundSizeTest &test)
{
    nlohmann::json readings = nlohmann::json::array();
    for (const auto &rows : test.readings) {
        nlohmann::json row = nlohmann::json::array();
        for (const std::optional<double> &reading : rows)
            row.push_back(reading ? nlohmann::json(*reading) : nlohmann::json());
        readings.push_back(std::move(row));
    }
    nlohmann::json json{{"printed_with", size_corrections_to_string(test.printed_with)}, {"readings", std::move(readings)}};
    if (test.xy_compensation)
        json["xy_compensation"] = *test.xy_compensation;
    return json.dump();
}

std::optional<RoundSizeTest> round_size_test_from_json(const std::string &text, RoundShape shape)
{
    const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object() || !json.contains("printed_with") || !json["printed_with"].is_string() || !json.contains("readings"))
        return {};
    const nlohmann::json &readings     = json["readings"];
    const auto            printed_with = parse_size_corrections(json["printed_with"].get<std::string>());
    if (!printed_with || !readings.is_array() || readings.size() != size_test_diameters(shape).size())
        return {};
    RoundSizeTest test(shape, *printed_with);
    if (const auto xy_compensation = json.find("xy_compensation"); xy_compensation != json.end() && xy_compensation->is_number())
        test.xy_compensation = xy_compensation->get<double>();
    for (size_t size = 0; size < readings.size(); ++size) {
        if (!readings[size].is_array() || readings[size].size() != size_test_rows)
            return {};
        for (size_t row = 0; row < size_test_rows; ++row)
            if (const nlohmann::json &reading = readings[size][row]; reading.is_number())
                test.readings[size][row] = reading.get<double>();
            else if (!reading.is_null())
                return {};
    }
    return test;
}

bool SizeTestReview::has_error() const
{
    return std::any_of(issues.begin(), issues.end(), [](const auto &issue) {
        return issue.first == SizeTestIssue::NoReadings || issue.first == SizeTestIssue::Unlikely || issue.first == SizeTestIssue::CorrectionTooBig;
    });
}

SizeTestReview review_round_size_test(const RoundSizeTest &test)
{
    SizeTestReview  review;
    SizeCorrections corrections;
    for (size_t size = 0; size < test.readings.size(); ++size) {
        const double diameter = size_test_diameters(test.shape)[size];
        double       sum = 0., smallest = 0., largest = 0.;
        int          count = 0;
        bool         likely = true;
        for (const std::optional<double> &reading : test.readings[size])
            if (reading) {
                // Half the size, or 1.5 mm off, is a slip of the finger or another size's reading.
                likely &= std::abs(*reading - diameter) <= std::min(max_size_correction, 0.5 * diameter);
                smallest = count == 0 ? *reading : std::min(smallest, *reading);
                largest  = count == 0 ? *reading : std::max(largest, *reading);
                sum += *reading;
                ++count;
            }
        if (count == 0)
            continue;
        if (!likely) {
            review.issues.emplace_back(SizeTestIssue::Unlikely, diameter);
            continue;
        }
        if (largest - smallest > size_test_noise + EPSILON)
            review.issues.emplace_back(SizeTestIssue::RowsDiffer, diameter);
        const double missing    = diameter - sum / count;
        const double correction = std::round((size_correction(test.printed_with, diameter) + missing) * 1000.) / 1000.;
        review.largest_error    = std::max(review.largest_error, std::abs(missing));
        if (std::abs(correction) > max_size_correction)
            review.issues.emplace_back(SizeTestIssue::CorrectionTooBig, diameter);
        corrections.push_back({diameter, correction});
    }
    const SizeCorrections measured    = corrections;
    const auto            is_measured = [&measured](const SizeCorrection &entry) {
        return std::any_of(measured.begin(), measured.end(), [&entry](const SizeCorrection &m) { return std::abs(m.diameter - entry.diameter) < EPSILON; });
    };
    // A size left out keeps its correction. Without this, measuring only the small sizes again would give theirs to the large ones.
    std::copy_if(test.printed_with.begin(), test.printed_with.end(), std::back_inserter(corrections), [&is_measured](const SizeCorrection &entry) { return !is_measured(entry); });
    std::sort(corrections.begin(), corrections.end(), [](const SizeCorrection &a, const SizeCorrection &b) { return a.diameter < b.diameter; });
    for (size_t i = 1; i + 1 < corrections.size(); ++i)
        if (is_measured(corrections[i]) && std::abs(corrections[i].correction - size_correction({corrections[i - 1], corrections[i + 1]}, corrections[i].diameter)) > size_test_noise + EPSILON)
            review.issues.emplace_back(SizeTestIssue::Uneven, corrections[i].diameter);
    if ((measured.empty() || corrections.size() < 2) && !review.has_error())
        review.issues.emplace_back(SizeTestIssue::NoReadings, 0.);
    if (!review.has_error())
        review.corrections = std::move(corrections);
    return review;
}

double xy_compensation_change(const RoundSizeTest &test, double present)
{
    return test.xy_compensation ? 2. * (present - *test.xy_compensation) : 0.;
}

SizePlatesLayout place_size_plates(double brim_width)
{
    const Vec2d  hole_plate(117., 50.);
    const Vec2d  boss_plate(103., 56.);
    const double depth = hole_plate.y() + std::max(12., brim_width + 1.) + boss_plate.y();
    return {(hole_plate.y() - depth) / 2., (depth - boss_plate.y()) / 2., {hole_plate.x() + 2. * brim_width, depth + 2. * brim_width}};
}

bool has_unsaved_corrections(const RoundSizeTest &test, const SizeCorrections &present)
{
    const SizeCorrections measured = review_round_size_test(test).corrections;
    return !measured.empty() && !(measured == present);
}

} // namespace Slic3r
