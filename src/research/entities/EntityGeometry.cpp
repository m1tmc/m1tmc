// SPDX-License-Identifier: MPL-2.0

#include "codec/FloatParsing.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/GeometryData.hpp"
#include "research/EntityGeometry.hpp"

#include <algorithm>
#include <cmath>

namespace m1tmc {

std::optional<double> observed_entity_scale(const EntityRecord& entity) {
    const auto found = entity.observations.find("Scale");
    const auto* definition = get_protocol_definition(entity.protocol);

    if (
        !definition ||
        !definition->entity_dimensions ||
        found == entity.observations.end() ||
        found->second.stale
    ) {
        return {};
    }

    const auto& text = found->second.value;
    double scale = 1;
    const auto result = parse_float(text.data(), text.data() + text.size(), scale);

    if (
        result.ec != std::errc{} ||
        result.ptr != text.data() + text.size() ||
        !std::isfinite(scale) ||
        scale < 0.0625 ||
        scale > 16
    ) {
        return {};
    }

    return scale;
}

std::optional<ObservedEyeHeight> observed_eye_height(const EntityRecord& entity, std::string_view release) {
    if (release.empty() || !entity.type_name || entity.observation_gaps.contains("metadata") || (entity.pose && entity.pose->stale)) {
        return {};
    }

    const auto eyes = get_entity_type_eyes(entity.protocol, *entity.type_name, release);
    if (!eyes) {
        return {};
    }

    bool baby = false;
    const auto age = entity.observations.find("Metadata: baby");
    if (age != entity.observations.end()) {
        const auto& value = age->second.value;
        if (age->second.stale || (value != "true" && value != "false" && value != "1" && value != "0")) {
            return {};
        }
        baby = value == "true" || value == "1";
    }

    const auto& pose_names = get_protocol_definition(entity.protocol)->entity_metadata.poses;
    const auto standing = std::ranges::find(pose_names, "Standing");
    const auto standing_id = static_cast<int>(standing - pose_names.begin());
    const auto pose = entity.pose ? entity.pose->value : standing_id;
    auto poses = baby ? &eyes->baby : &eyes->adult;
    const auto variant = entity.observations.find("Metadata: type");
    bool variant_matched = false;
    if (!baby && variant != entity.observations.end() && !variant->second.stale && variant->second.serializer == eyes->variant_serializer) {
        const auto row = eyes->variants.find(variant->second.value);
        if (row != eyes->variants.end() && row->second.contains(pose)) {
            poses = &row->second;
            variant_matched = true;
        }
    }

    const auto found = poses->find(pose);
    const geometry_data::EyeHeight* measurement = nullptr;
    std::string evidence = "Minecraft " + std::string(release) + " " + *entity.type_name;
    if (found != poses->end()) {
        measurement = &found->second;
        evidence += baby ? " runtime baby eye height" : " runtime eye height";
        if (entity.pose) {
            const bool named = pose >= 0 && static_cast<std::size_t>(pose) < pose_names.size();
            evidence += ", observed pose " + (named ? std::string(pose_names[pose]) : std::to_string(pose));
        } else {
            evidence += ", default standing pose";
        }
        if (variant_matched) {
            evidence += ", observed variant " + variant->second.value;
        }
        if (age == entity.observations.end() && !eyes->baby.empty()) {
            evidence += ", reference age";
        }
    } else if (baby && eyes->baby_reference && pose == standing_id) {
        measurement = &*eyes->baby_reference;
        evidence += " baby eye height (estimate from the vanilla reference state)";
    } else if (!baby && eyes->reference && pose == standing_id) {
        const auto geometry = observed_entity_geometry(entity, release);
        const auto base = get_entity_type_dimensions(entity.protocol, *entity.type_name, release);
        if (!geometry || !base || geometry->height != (*base)[1] * geometry->scale.value_or(1)) {
            return {};
        }

        measurement = &*eyes->reference;
        evidence += " type eye height (estimate for the observed entity)";
    } else {
        return {};
    }

    float height = static_cast<float>(measurement->height);
    if (measurement->scales) {
        const auto scale = observed_entity_scale(entity);
        const auto gap = entity.observation_gaps.find("attributes");
        const auto attribute = entity.observations.find("Scale");
        if ((attribute != entity.observations.end() && !scale) ||
            (gap != entity.observation_gaps.end() && (!scale || attribute->second.sequence <= gap->second))) {
            return {};
        }

        if (scale) {
            height *= static_cast<float>(*scale);
            evidence += ", observed scale applied";
        } else {
            evidence += ", reference scale";
        }
    }

    return ObservedEyeHeight{height, std::move(evidence)};
}

std::optional<ObservedEntityGeometry> observed_entity_geometry(const EntityRecord& entity, std::string_view release) {
    if (!entity.type_name) {
        return {};
    }

    const auto dimensions = get_entity_type_dimensions(entity.protocol, *entity.type_name, release);

    if (!dimensions) {
        return {};
    }

    const auto reference = release.empty() ? "Verified dimensions shared by supported protocol " + std::to_string(entity.protocol) + " releases" : "Vanilla " + std::string(release);
    ObservedEntityGeometry result{
        (*dimensions)[0],
        (*dimensions)[1],
        false,
        reference + " type dimensions; unobserved pose, age and scale use reference defaults, not confirmed hitboxes"
    };

    if (entity.observation_gaps.contains("metadata")) {
        result.targetable = false;
        result.evidence += "; metadata continuity lost, reference defaults cannot establish the hitbox";
    }

    const auto attribute_gap = entity.observation_gaps.find("attributes");
    const auto scale_observation = entity.observations.find("Scale");

    if (attribute_gap != entity.observation_gaps.end() &&
        (scale_observation == entity.observations.end() || scale_observation->second.sequence <= attribute_gap->second)) {
        result.targetable = false;
    }

    const auto observation_number = [&](const std::string& key) -> std::optional<double> {
        const auto entry = entity.observations.find(key);

        if (entry == entity.observations.end()) {
            return {};
        }

        if (entry->second.stale) {
            result.targetable = false;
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
        const auto parsed = parse_float(text.data(), text.data() + text.size(), number);

        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(number)) {
            result.targetable = false;
            return {};
        }

        return number;
    };

    const auto adjust = [&](const std::string& description) {
        result.adjusted = true;
        result.evidence += "; " + description;
    };

    const auto& type = *entity.type_name;

    if (entity.pose && (entity.pose->stale || (type != "player" && entity.pose->value != 0))) {
        result.targetable = false;
        result.evidence += "; unsupported or stale observed pose";
    }

    if (
        type == "painting" ||
        type == "item_frame" ||
        type == "glow_item_frame" ||
        type == "shulker" ||
        type == "ender_dragon" ||
        type == "Painting" ||
        type == "ItemFrame" ||
        type == "Shulker" ||
        type == "EnderDragon"
    ) {
        result.targetable = false;
        result.evidence += "; specialized hitbox placement is unavailable";
    }

    if (
        type == "EntityHorse" ||
        type == "Guardian" ||
        type == "Skeleton" ||
        type == "ArmorStand" ||
        type == "Slime" ||
        type == "LavaSlime"
    ) {
        result.targetable = false;
        result.evidence += "; historical subtype or size-dependent hitbox is unavailable";
    }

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
                result.targetable = false;
                result.evidence += "; unsupported observed pose, reference standing size retained";
                break;
        }

        adjust("pose packet #" + std::to_string(entity.pose->sequence));
    }

    if (const auto baby = observation_number("Metadata: baby"); baby == 1) {
        double factor = 0.5;

        if (type == "turtle") {
            factor = 0.3;
        } else if (type == "rabbit" || type == "Rabbit") {
            factor = 0.4;
        }

        result.width *= factor;
        result.height *= factor;
        adjust("observed baby; vanilla age scaling approximation for this type");
    } else if (baby && *baby != 0) {
        result.targetable = false;
    }

    if (type == "armor_stand") {
        if (const auto flags = observation_number("Metadata: client_flags");
            flags &&
            *flags >= 0 &&
            *flags <= 255 &&
            *flags == std::floor(*flags)
        ) {
            if (static_cast<unsigned>(*flags) & 16) {
                result.width = result.height = 0;
            } else if (static_cast<unsigned>(*flags) & 1) {
                result.width *= 0.5;
                result.height *= 0.5;
            }

            adjust("observed armor stand flags");
        } else if (flags) {
            result.targetable = false;
        }
    } else if (type == "slime" || type == "magma_cube") {
        if (const auto size = observation_number("Metadata: size");
            size &&
            *size >= 1 &&
            *size <= 127 &&
            *size == std::floor(*size)
        ) {
            result.width *= *size;
            result.height *= *size;
            adjust("observed slime size");
        } else if (size) {
            result.targetable = false;
        }
    } else if (type == "interaction") {
        const auto width = observation_number("Metadata: width");
        const auto height = observation_number("Metadata: height");

        if (
            width &&
            height &&
            *width >= 0 &&
            *height >= 0 &&
            *width <= 128 &&
            *height <= 128
        ) {
            result.width = *width;
            result.height = *height;
            adjust("observed interaction dimensions");
        } else if (width || height) {
            result.targetable = false;
        }
    } else if (type == "area_effect_cloud") {
        if (const auto radius = observation_number("Metadata: radius"); radius && *radius >= 0 && *radius <= 32) {
            result.width = *radius * 2;
            adjust("observed cloud radius");
        } else if (radius) {
            result.targetable = false;
        }
    }

    const auto scale = observed_entity_scale(entity);

    if (entity.observations.contains("Scale") && !scale) {
        result.targetable = false;
    }

    if (scale) {
        result.scale = scale;
        result.width *= *scale;
        result.height *= *scale;
        adjust("observed scale attribute and modifiers");
    }

    if (
        !std::isfinite(result.width) ||
        !std::isfinite(result.height) ||
        result.width < 0 ||
        result.height < 0 ||
        result.width > 512 ||
        result.height > 512
    ) {
        return {};
    }

    return result;
}

}
