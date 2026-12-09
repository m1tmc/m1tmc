// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_ENTITY_GEOMETRY_BYTES = 128 * 1024;

namespace geometry_data {

using EntityDimensions = std::map<std::string, std::array<double, 2>, std::less<>>;

struct EyeHeight {
    double height;
    bool scales;
};

struct EntityEyes {
    using Poses = std::map<int, EyeHeight>;

    std::optional<EyeHeight> reference;
    std::optional<EyeHeight> baby_reference;
    Poses adult;
    Poses baby;
    std::string variant_serializer;
    std::map<std::string, Poses, std::less<>> variants;
};

using EntityEyeHeights = std::map<std::string, EntityEyes, std::less<>>;

std::string read_file(const std::filesystem::path& file, std::size_t limit);
nlohmann::json parse_entities(std::string_view text);
EntityDimensions decode_dimensions(const nlohmann::json& dimensions, std::int32_t protocol, bool partial);
std::optional<EntityEyeHeights> decode_eye_heights(const nlohmann::json& document, const EntityDimensions& dimensions);

}

}
