// SPDX-License-Identifier: MPL-2.0

#include "BlockGeometry.hpp"

#include "BlockGeometryData.hpp"
#include "BlockState.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace m1tmc {

std::span<const GeometryBox> BlockGeometryTable::boxes(std::int32_t index) const {
    return index >= 0 && static_cast<std::size_t>(index) < shapes.size() ? std::span<const GeometryBox>(shapes[index]) : std::span<const GeometryBox>{};
}

std::shared_ptr<const BlockGeometryTable> builtin_block_geometry() {
    static const auto table = []() -> std::shared_ptr<const BlockGeometryTable> {
        const auto& data = protocol_data::BLOCK_GEOMETRY;
        std::string text(8 * 1024 * 1024, '\0');
        z_stream stream{};
        stream.next_in = const_cast<unsigned char*>(data);
        stream.avail_in = sizeof(data);
        stream.next_out = reinterpret_cast<unsigned char*>(text.data());
        stream.avail_out = text.size();
        if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK) {
            return {};
        }
        const auto status = inflate(&stream, Z_FINISH);
        const bool complete = status == Z_STREAM_END && stream.avail_in == 0;
        const auto size = stream.total_out;
        inflateEnd(&stream);
        if (!complete) {
            return {};
        }
        text.resize(size);
        try {
            const auto document = nlohmann::json::parse(text);
            auto result = std::make_shared<BlockGeometryTable>();
            result->version = {document.at("protocol").get<std::int32_t>(), document.at("release").get<std::string>()};
            const auto mapping = builtin_block_states();
            const auto* identities = mapping ? mapping->states(result->version.protocol, result->version.release) : nullptr;
            if (!identities || document.at("format") != 2 || document.at("protocol") != result->version.protocol ||
                !result->version.matches(result->version.protocol) ||
                document.at("states").size() != identities->size() || document.at("shapes").size() > 8192 ||
                document.at("identities").size() != identities->size()) {
                return {};
            }
            for (const auto& shape : document.at("shapes")) {
                auto& boxes = result->shapes.emplace_back();
                if (!shape.is_array() || shape.size() > 128) {
                    return {};
                }
                for (const auto& item : shape) {
                    const auto box = item.get<GeometryBox>();
                    for (int axis = 0; axis < 3; ++axis) {
                        if (!std::isfinite(box[axis]) || !std::isfinite(box[axis + 3]) || box[axis] < -2 || box[axis + 3] > 3 || box[axis] > box[axis + 3]) {
                            return {};
                        }
                    }
                    boxes.push_back(box);
                }
            }
            for (std::size_t index = 0; index < identities->size(); ++index) {
                const auto& identity = (*identities)[index];
                std::string expected = "Block{" + identity.name + '}';
                for (const auto& [key, value] : identity.properties) {
                    expected += expected.back() == '}' ? "[" : ",";
                    expected += key + '=' + value;
                }
                if (!identity.properties.empty()) {
                    expected += ']';
                }
                if (document.at("identities")[index] != expected) {
                    return {};
                }
                const auto& value = document.at("states")[index];
                BlockGeometryState state{value.at(0), value.at(1), value.at(2), value.at(3), value.at(4)};
                for (const auto id : {state.outline, state.collision, state.occlusion}) {
                    if (id < -1 || (id >= 0 && static_cast<std::size_t>(id) >= result->shapes.size())) {
                        return {};
                    }
                }
                if (!value.at(5).empty()) {
                    state.offset = value.at(5).get<std::array<double, 3>>();
                }
                state.fluid = value.at(6);
                state.fluid_height = value.at(7);
                const auto offsets = value.at(8).get<unsigned>();
                state.outline_offset = offsets & 1;
                state.collision_offset = offsets & 2;
                state.extended = state.outline_offset;
                for (const auto& box : result->boxes(state.outline)) {
                    for (int axis = 0; axis < 3; ++axis) {
                        state.extended = state.extended || box[axis] < 0 || box[axis + 3] > 1;
                    }
                }
                result->states.push_back(state);
            }
            return result;
        } catch (const std::exception&) {
            return {};
        }
    }();
    return table;
}

std::shared_ptr<const BlockGeometryTable> builtin_block_geometry(std::int32_t protocol, std::string_view release) {
    const auto table = builtin_block_geometry();
    return table && table->version.matches(protocol, release) ? table : nullptr;
}

std::array<double, 3> block_geometry_offset(const BlockGeometryState& state, const std::array<std::int32_t, 3>& position) {
    const auto x = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(position[0]) * 3129871u)));
    const auto z = static_cast<std::uint64_t>(static_cast<std::int64_t>(position[2]));
    auto seed = x ^ (z * 116129781u);
    seed = seed * seed * 42317861u + seed * 11u;
    seed >>= 16;
    return {std::clamp(((seed & 15) / 15.0 - 0.5) * 0.5, state.offset[0], -state.offset[0]),
        (((seed >> 4) & 15) / 15.0 - 1.0) * -state.offset[1],
        std::clamp((((seed >> 8) & 15) / 15.0 - 0.5) * 0.5, state.offset[2], -state.offset[2])};
}

std::optional<double> intersect_geometry_box(const GeometryBox& box, const std::array<double, 3>& origin,
    const std::array<double, 3>& direction, double maximum_distance) {
    double enter = 0;
    double leave = maximum_distance;
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(origin[axis]) || !std::isfinite(direction[axis]) || !std::isfinite(box[axis]) || !std::isfinite(box[axis + 3])) {
            return {};
        }
        if (std::abs(direction[axis]) < 1e-12) {
            if (origin[axis] < box[axis] || origin[axis] > box[axis + 3]) {
                return {};
            }
        } else {
            const auto first = (box[axis] - origin[axis]) / direction[axis];
            const auto second = (box[axis + 3] - origin[axis]) / direction[axis];
            enter = std::max(enter, std::min(first, second));
            leave = std::min(leave, std::max(first, second));
        }
    }
    return enter <= leave && std::isfinite(maximum_distance) && maximum_distance >= 0 ? std::optional{enter} : std::nullopt;
}

std::optional<BlockShapeHit> intersect_block_outline(const BlockGeometryTable* table, std::uint16_t state,
    const std::array<std::int32_t, 3>& position, const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maximum_distance) {
    const auto* info = table && state < table->states.size() ? &table->states[state] : nullptr;
    const bool verified = info && info->outline >= 0 && !(info->contextual & 1);
    const GeometryBox cube{0, 0, 0, 1, 1, 1};
    std::span<const GeometryBox> boxes = verified ? table->boxes(info->outline) : std::span<const GeometryBox>(&cube, 1);
    const auto offset = verified && info->outline_offset ? block_geometry_offset(*info, position) : std::array<double, 3>{};
    std::optional<BlockShapeHit> result;
    auto test = [&](GeometryBox box, bool fluid) {
        for (int axis = 0; axis < 3; ++axis) {
            const auto translation = position[axis] + (fluid ? 0 : offset[axis]);
            box[axis] += translation;
            box[axis + 3] += translation;
        }
        const auto distance = intersect_geometry_box(box, origin, direction, maximum_distance);
        if (distance && (!result || *distance < result->distance)) {
            result = BlockShapeHit{*distance, verified && !fluid, fluid};
        }
    };
    for (const auto& box : boxes) {
        test(box, false);
    }
    if (boxes.empty() && info && info->fluid) {
        test({0, 0, 0, 1, info->fluid_height, 1}, true);
    }
    return result;
}

}
