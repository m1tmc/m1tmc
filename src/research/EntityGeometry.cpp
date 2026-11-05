// SPDX-License-Identifier: MPL-2.0

#include "research/EntityGeometry.hpp"

#include "protocol/EntityType.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace m1tmc {

std::optional<double> observed_entity_scale(const EntityRecord& entity) {
    const auto found = entity.observations.find("Scale");
    const auto* definition = get_protocol_definition(entity.protocol);
    if (!definition || !definition->entity_dimensions || found == entity.observations.end() || found->second.stale) {
        return {};
    }
    const auto& text = found->second.value;
    double scale = 1;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), scale);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !std::isfinite(scale) || scale < 0.0625 || scale > 16) {
        return {};
    }
    return scale;
}

std::optional<ObservedEntityGeometry> observed_entity_geometry(const EntityRecord& entity, std::string_view release) {
    if (!entity.type_name) {
        return {};
    }
    const auto dimensions = get_entity_type_dimensions(entity.protocol, *entity.type_name, release);
    if (!dimensions) {
        return {};
    }
    const auto* version = builtin_entity_geometry_version(entity.protocol, release);
    ObservedEntityGeometry result{(*dimensions)[0], (*dimensions)[1], false,
        "Vanilla " + version->release + " type dimensions; unobserved pose, age and scale use reference defaults, not confirmed hitboxes"};
    const auto value = [&](const std::string& key) -> std::optional<double> {
        const auto entry = entity.observations.find(key);
        if (entry == entity.observations.end() || entry->second.stale) {
            return {};
        }
        if (entry->second.value == "true") {
            return 1;
        }
        if (entry->second.value == "false") {
            return 0;
        }
        double number = 0;
        const auto& text = entry->second.value;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(number) ? std::optional{number} : std::nullopt;
    };
    const auto adjust = [&](const std::string& description) {
        result.adjusted = true;
        result.evidence += "; " + description;
    };
    const auto& type = *entity.type_name;
    if (type == "player" && entity.pose && !entity.pose->stale) {
        switch (entity.pose->value) {
            case 0:
                break;
            case 5:
                result.height = 1.5;
                break;
            case 1:
            case 3:
            case 4:
                result.height = 0.6;
                break;
            case 2:
            case 7:
                result.width = result.height = 0.2;
                break;
            default:
                result.evidence += "; unsupported observed pose, reference standing size retained";
                break;
        }
        adjust("pose packet #" + std::to_string(entity.pose->sequence));
    }
    if (const auto baby = value("Metadata: baby"); baby == 1) {
        double factor = type == "turtle" ? 0.3 : type == "rabbit" ? 0.4 : 0.5;
        result.width *= factor;
        result.height *= factor;
        adjust("observed baby; vanilla age scaling approximation for this type");
    }
    if (type == "armor_stand") {
        if (const auto flags = value("Metadata: client_flags"); flags && *flags >= 0 && *flags <= 255 && *flags == std::floor(*flags)) {
            if (static_cast<unsigned>(*flags) & 16) {
                result.width = result.height = 0;
            } else if (static_cast<unsigned>(*flags) & 1) {
                result.width *= 0.5;
                result.height *= 0.5;
            }
            adjust("observed armor stand flags");
        }
    } else if (type == "slime" || type == "magma_cube") {
        if (const auto size = value("Metadata: size"); size && *size >= 1 && *size <= 127 && *size == std::floor(*size)) {
            result.width *= *size;
            result.height *= *size;
            adjust("observed slime size");
        }
    } else if (type == "interaction") {
        const auto width = value("Metadata: width");
        const auto height = value("Metadata: height");
        if (width && height && *width >= 0 && *height >= 0 && *width <= 128 && *height <= 128) {
            result.width = *width;
            result.height = *height;
            adjust("observed interaction dimensions");
        }
    } else if (type == "area_effect_cloud") {
        if (const auto radius = value("Metadata: radius"); radius && *radius >= 0 && *radius <= 32) {
            result.width = *radius * 2;
            adjust("observed cloud radius");
        }
    }
    if (const auto scale = observed_entity_scale(entity)) {
        result.scale = scale;
        result.width *= *scale;
        result.height *= *scale;
        adjust("observed scale attribute and modifiers");
    }
    if (!std::isfinite(result.width) || !std::isfinite(result.height) || result.width < 0 || result.height < 0 || result.width > 512 || result.height > 512) {
        return {};
    }
    return result;
}

}
