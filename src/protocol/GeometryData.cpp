// SPDX-License-Identifier: MPL-2.0

#include "protocol/GeometryData.hpp"

#include "protocol/EntityType.hpp"

#include <charconv>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

namespace m1tmc::geometry_data {

using nlohmann::json;
using std::filesystem::path;

std::string read_file(const path& file, std::size_t limit) {
    if (!std::filesystem::is_regular_file(file)) {
        throw std::runtime_error("Local geometry file is missing: " + file.filename().string());
    }

    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();

    if (size <= 0 || static_cast<std::size_t>(size) > limit) {
        throw std::runtime_error("Local geometry file exceeds its size limit or is empty.");
    }

    input.seekg(0);
    std::string text(size, '\0');

    if (!input.read(text.data(), text.size()) || input.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Could not read a complete local geometry file.");
    }

    return text;
}

json parse_entities(std::string_view text) {
    std::vector<std::set<std::string>> object_keys;

    return json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
        if (depth > 8) {
            throw std::runtime_error("Entity geometry nesting exceeds the limit.");
        }

        switch (event) {
            case json::parse_event_t::object_start:
                object_keys.emplace_back();
                break;
            case json::parse_event_t::object_end:
                object_keys.pop_back();
                break;
            case json::parse_event_t::key:
                if (!object_keys.back().insert(value.get_ref<const std::string&>()).second) {
                    throw std::runtime_error("Duplicate key in entity geometry.");
                }

                break;
            default:
                break;
        }

        return true;
    });
}

EntityDimensions decode_dimensions(const json& dimensions, std::int32_t protocol, bool partial) {
    EntityDimensions result;
    const auto registry_names = get_entity_type_names(protocol);
    const std::set<std::string_view> names(registry_names.begin(), registry_names.end());

    if (
        !dimensions.is_object() ||
        names.empty() ||
        dimensions.size() > names.size() ||
        (!partial && dimensions.size() != names.size())
    ) {
        throw std::runtime_error("Entity geometry does not match the entity registry.");
    }

    for (const auto& [name, value] : dimensions.items()) {
        if (
            !names.contains(name) ||
            !value.is_array() ||
            value.size() != 2 ||
            !value[0].is_number() ||
            !value[1].is_number()
        ) {
            throw std::runtime_error("Invalid entity geometry identity or dimensions.");
        }

        const auto measurement = value.get<std::array<double, 2>>();

        for (const auto dimension : measurement) {
            if (!std::isfinite(dimension) || dimension < 0 || dimension > 128) {
                throw std::runtime_error("Entity dimensions exceed the limit.");
            }
        }

        result.emplace(name, measurement);
    }

    return result;
}

std::optional<EntityEyeHeights> decode_eye_heights(const json& document, const EntityDimensions& dimensions) {
    const auto version = document.find("eye_height_version");
    const auto rows = document.find("eye_heights");
    if (version == document.end() || !version->is_number_integer() || *version != 1 || rows == document.end() || !rows->is_object()) {
        return {};
    }

    const auto measurement = [](const json& value) -> std::optional<EyeHeight> {
        if (!value.is_array() || value.size() != 2 || !value[0].is_number() || !value[1].is_boolean()) {
            return {};
        }

        const auto height = value[0].get<double>();
        if (!std::isfinite(height) || std::abs(height) > 128) {
            return {};
        }

        return EyeHeight{height, value[1].get<bool>()};
    };

    const auto decode_poses = [&](const json& values, EntityEyes::Poses& poses) {
        if (!values.is_object()) {
            return false;
        }

        for (const auto& [key, value] : values.items()) {
            int pose = 0;
            const auto parsed = std::from_chars(key.data(), key.data() + key.size(), pose);
            const auto eye = measurement(value);
            if (parsed.ec != std::errc{} || pose < 0 || pose > 255 || key != std::to_string(pose) || !eye) {
                return false;
            }

            poses.emplace(pose, *eye);
        }

        return true;
    };

    EntityEyeHeights result;
    for (const auto& [type, row] : rows->items()) {
        if (!dimensions.contains(type) || !row.is_object()) {
            return {};
        }

        EntityEyes eyes;
        for (const auto& [state, values] : row.items()) {
            if (state == "reference" || state == "baby_reference") {
                auto& reference = state == "reference" ? eyes.reference : eyes.baby_reference;
                reference = measurement(values);
                if (!reference) {
                    return {};
                }
            } else if (state == "variant_serializer") {
                if (values != "int") {
                    return {};
                }
                eyes.variant_serializer = values.get<std::string>();
            } else if (state == "variants" && values.is_object()) {
                for (const auto& [key, poses] : values.items()) {
                    int variant = 0;
                    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), variant);
                    if (parsed.ec != std::errc{} || variant < 0 || key != std::to_string(variant) || !decode_poses(poses, eyes.variants[key])) {
                        return {};
                    }
                }
            } else if (state == "baby" || state == "adult") {
                if (!decode_poses(values, state == "baby" ? eyes.baby : eyes.adult)) {
                    return {};
                }
            } else {
                return {};
            }
        }

        if (eyes.variant_serializer.empty() != eyes.variants.empty()) {
            return {};
        }
        result.emplace(type, std::move(eyes));
    }

    return result;
}

}
