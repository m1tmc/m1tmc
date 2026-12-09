// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/EntityTracker.hpp"

namespace m1tmc {

struct ObservedEntityGeometry {
    double width = 0;
    double height = 0;
    bool adjusted = false;
    std::string evidence;
    std::optional<double> scale = {};
    bool targetable = true;
    bool operator==(const ObservedEntityGeometry&) const = default;
};

struct ObservedEyeHeight {
    double height;
    std::string evidence;
};

std::optional<double> observed_entity_scale(const EntityRecord& entity);
std::optional<ObservedEntityGeometry> observed_entity_geometry(const EntityRecord& entity, std::string_view release = {});
std::optional<ObservedEyeHeight> observed_eye_height(const EntityRecord& entity, std::string_view release);

}
