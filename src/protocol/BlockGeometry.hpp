// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <cstdint>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES = 2 * 1024 * 1024;
inline constexpr std::size_t MAXIMUM_BLOCK_GEOMETRY_TEXT_BYTES = 8 * 1024 * 1024;

using GeometryBox = std::array<double, 6>;

struct BlockGeometryState {
    std::int32_t outline = -1;
    std::int32_t collision = -1;
    std::int32_t occlusion = -1;
    unsigned contextual = 0;
    bool opaque = false;
    std::array<double, 3> offset{};
    unsigned fluid = 0;
    double fluid_height = 0;
    bool extended = false;
    bool outline_offset = false;
    bool collision_offset = false;
};

struct BlockGeometryVisual {
    std::int32_t shape = -1;
    bool crossed = false;
    std::array<std::string, 6> textures;
};

struct BlockGeometryTable {
    std::vector<std::vector<GeometryBox>> shapes;
    std::vector<BlockGeometryState> states;
    GeometryDatasetVersion version;
    std::string runtime_sha256;
    std::string provenance;
    std::string client_sha1;
    std::vector<std::string> model_locations;
    std::vector<std::optional<BlockGeometryVisual>> visuals;
    std::span<const GeometryBox> boxes(std::int32_t index) const;
};

std::shared_ptr<const BlockGeometryTable> decode_block_geometry(std::string_view data);
std::shared_ptr<const BlockGeometryTable> available_block_geometry(std::int32_t protocol, std::string_view release = {});
std::shared_ptr<const BlockGeometryTable> builtin_block_geometry();
std::shared_ptr<const BlockGeometryTable> builtin_block_geometry(std::int32_t protocol, std::string_view release = {});
std::array<double, 3> block_geometry_offset(const BlockGeometryState& state, const std::array<std::int32_t, 3>& position);
std::optional<double> intersect_geometry_box(const GeometryBox& box, const std::array<double, 3>& origin,
    const std::array<double, 3>& direction, double maximum_distance);

struct BlockShapeHit {
    double distance = 0;
    bool verified = false;
    bool fluid = false;
};

std::optional<BlockShapeHit> intersect_block_outline(const BlockGeometryTable* table, std::uint16_t state,
    const std::array<std::int32_t, 3>& position, const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maximum_distance);

}
