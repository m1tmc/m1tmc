// SPDX-License-Identifier: MPL-2.0

#include "protocol/GeometryData.hpp"

#include "protocol/EntityType.hpp"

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

}
