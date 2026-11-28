// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentScript.hpp"

#include <algorithm>
#include <cmath>

namespace m1tmc {

bool ExperimentRegion::contains(const std::array<double, 3>& position) const {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(position[axis]) ||
            position[axis] < minimum[axis] ||
            position[axis] >= maximum[axis]) {
            return false;
        }
    }

    return true;
}

nlohmann::json experiment_region_value(const ExperimentRegion& region) {
    std::string event;

    if (region.block_changes) {
        event = "block_change";
    } else if (!region.block_action.empty()) {
        event = "block_" + region.block_action;
    } else {
        event = region.entering ? "enter" : "leave";
    }

    return {{"minimum", region.minimum}, {"maximum", region.maximum}, {"dimension", region.dimension}, {"event", event}, {"localPlayer", region.local_player}};
}

std::expected<ExperimentRegion, std::string> parse_experiment_region(const nlohmann::json& value) {
    if (!value.is_object() ||
        value.size() != 5 ||
        !value.contains("minimum") ||
        !value.contains("maximum") ||
        !value.contains("dimension") ||
        !value["dimension"].is_string() ||
        !value.contains("event") ||
        !value["event"].is_string() ||
        !value.contains("localPlayer") ||
        !value["localPlayer"].is_boolean()) {
        return std::unexpected("Choose region bounds, a dimension and an event.");
    }

    ExperimentRegion region;
    region.dimension = value["dimension"].get<std::string>();

    if (region.dimension.empty() ||
        region.dimension.size() > 512 ||
        std::any_of(region.dimension.begin(), region.dimension.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }) ||
        (value["event"] != "enter" && value["event"] != "leave" && value["event"] != "block_change" && value["event"] != "block_interact" &&
            value["event"] != "block_dig")) {
        return std::unexpected("Choose an observed dimension and an event.");
    }

    if (value["event"] == "block_interact") {
        region.block_action = "interact";
    } else if (value["event"] == "block_dig") {
        region.block_action = "dig";
    }

    region.block_changes = value["event"] == "block_change";
    region.entering = value["event"] == "enter";
    region.local_player = value["localPlayer"].get<bool>();

    if (!value["minimum"].is_array() ||
        !value["maximum"].is_array() ||
        value["minimum"].size() != 3 ||
        value["maximum"].size() != 3) {
        return std::unexpected("Region bounds require three coordinates each.");
    }

    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (!value["minimum"][axis].is_number() || !value["maximum"][axis].is_number()) {
            return std::unexpected("Region coordinates must be finite numbers.");
        }

        region.minimum[axis] = value["minimum"][axis].get<double>();
        region.maximum[axis] = value["maximum"][axis].get<double>();

        if (!std::isfinite(region.minimum[axis]) ||
            !std::isfinite(region.maximum[axis]) ||
            region.minimum[axis] >= region.maximum[axis] ||
            region.minimum[axis] < -2147483648.0 ||
            region.maximum[axis] > 2147483648.0) {
            return std::unexpected("Region minimum must be below its exclusive maximum, within block coordinate bounds.");
        }
    }

    if (region.block_event()) {
        const bool fractional_minimum = std::any_of(region.minimum.begin(), region.minimum.end(), [](double coordinate) {
            return std::floor(coordinate) != coordinate;
        });
        const bool fractional_maximum = std::any_of(region.maximum.begin(), region.maximum.end(), [](double coordinate) {
            return std::floor(coordinate) != coordinate;
        });

        if (region.local_player || fractional_minimum || fractional_maximum) {
            return std::unexpected("Block events require whole block bounds and no entity filter.");
        }
    }

    return region;
}

}
