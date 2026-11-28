// SPDX-License-Identifier: MPL-2.0

#include "BlockGeometry.hpp"

#include "LocalGeometry.hpp"
#include "BlockState.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace m1tmc {

std::span<const GeometryBox> BlockGeometryTable::boxes(std::int32_t index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= shapes.size()) {
        return {};
    }

    return shapes[index];
}

std::shared_ptr<const BlockGeometryTable> decode_block_geometry(std::string_view data) {
    if (data.empty() || data.size() > MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES) {
        return {};
    }

    std::string text(MAXIMUM_BLOCK_GEOMETRY_TEXT_BYTES, '\0');
    z_stream stream{};
    stream.next_in = reinterpret_cast<unsigned char*>(const_cast<char*>(data.data()));
    stream.avail_in = data.size();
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
        const auto document = nlohmann::json::parse(text, [](int depth, auto, auto&) {
            if (depth > 12) {
                throw std::runtime_error("Geometry nesting exceeds the limit.");
            }

            return true;
        });

        auto result = std::make_shared<BlockGeometryTable>();
        result->version = {document.at("protocol").get<std::int32_t>(), document.at("release").get<std::string>()};

        const auto mapping = builtin_block_states();
        const auto* identities = mapping ? mapping->states(result->version.protocol, result->version.release) : nullptr;
        const auto* definition = get_protocol_definition(result->version.protocol);
        const bool legacy = document.at("format") == 4;

        if (
            !identities ||
            !document.at("format").is_number_integer() ||
            !document.at("protocol").is_number_integer() ||
            (document.at("format") != 2 && document.at("format") != 3 && !legacy) ||
            document.at("protocol") != result->version.protocol ||
            !document.at("states").is_array() ||
            !document.at("shapes").is_array() ||
            !document.at("identities").is_array() ||
            !result->version.matches(result->version.protocol) ||
            document.at("states").size() != identities->size() ||
            document.at("shapes").size() > 8192 ||
            document.at("identities").size() != identities->size()
        ) {
            return {};
        }

        const bool classic = legacy && result->version.protocol < 47;

        if (legacy) {
            if (
                !definition ||
                !definition->chunks ||
                !definition->chunks->legacy_numeric_states() ||
                !document.at("models").is_array() ||
                document.at("models").size() != identities->size()
            ) {
                return {};
            }
        }

        if (classic && (!document.at("visuals").is_array() || document.at("visuals").size() != identities->size())) {
            return {};
        }

        result->runtime_sha256 = document.at("runtime_sha256").get<std::string>();

        if (document.at("format") == 2) {
            if (result->version.protocol != 772 || result->version.release != "1.21.8" || result->runtime_sha256 != geometry_runtime_sha256) {
                return {};
            }
        } else {
            const auto& provenance = document.at("provenance");
            const bool client_identity = legacy || provenance.contains("client_sha1");

            if (
                !provenance.is_object() ||
                provenance.size() != (client_identity ? 7 : 6) ||
                provenance.at("release") != result->version.release ||
                provenance.at("protocol") != result->version.protocol
            ) {
                return {};
            }

            for (const auto name : {"server_sha1", "mappings_sha1", "metadata_sha1", "runtime_sha256"}) {
                const auto hash = provenance.at(name).get<std::string>();
                const std::size_t length = std::string_view(name) == "runtime_sha256" ? 64 : 40;

                if (hash.size() != length || hash.find_first_not_of("0123456789abcdef") != std::string::npos) {
                    return {};
                }
            }

            if (provenance.at("runtime_sha256") != result->runtime_sha256) {
                return {};
            }

            result->provenance = provenance.dump();

            if (client_identity) {
                result->client_sha1 = provenance.at("client_sha1").get<std::string>();

                if (result->client_sha1.size() != 40 || result->client_sha1.find_first_not_of("0123456789abcdef") != std::string::npos) {
                    return {};
                }
            }
        }

        std::size_t total_boxes = 0;

        for (const auto& shape : document.at("shapes")) {
            auto& boxes = result->shapes.emplace_back();

            if (!shape.is_array() || shape.size() > 128 || shape.size() > 65536 - total_boxes) {
                return {};
            }

            total_boxes += shape.size();

            for (const auto& item : shape) {
                if (!item.is_array() || item.size() != 6) {
                    return {};
                }

                const auto box = item.get<GeometryBox>();

                for (int axis = 0; axis < 3; ++axis) {
                    if (
                        !std::isfinite(box[axis]) ||
                        !std::isfinite(box[axis + 3]) ||
                        box[axis] < -2 ||
                        box[axis + 3] > 3 ||
                        box[axis] > box[axis + 3]
                    ) {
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

            if (legacy) {
                const auto& location = document.at("models")[index];

                if (classic && !location.is_null()) {
                    return {};
                }

                std::string resource;

                if (!location.is_null()) {
                    resource = location.get<std::string>();
                    const auto separator = resource.find('#');

                    if (
                        identity.name.empty() ||
                        !resource.starts_with("minecraft:") ||
                        separator == std::string::npos ||
                        separator <= 10 ||
                        separator + 1 == resource.size() ||
                        resource.size() > 512 ||
                        resource.substr(10, separator - 10).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos ||
                        resource.substr(separator + 1).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_=,|") != std::string::npos
                    ) {
                        return {};
                    }
                }

                result->model_locations.push_back(std::move(resource));

                if (classic) {
                    const auto& visual = document.at("visuals")[index];
                    std::optional<BlockGeometryVisual> decoded;

                    if (!visual.is_null()) {
                        if (
                            identity.name.empty() ||
                            !visual.is_array() ||
                            visual.size() != 3 ||
                            !visual[0].is_number_integer() ||
                            !visual[1].is_boolean() ||
                            !visual[2].is_array() ||
                            visual[2].size() != 6
                        ) {
                            return {};
                        }

                        const auto shape = visual[0].get<std::int64_t>();

                        if (
                            shape < 0 ||
                            static_cast<std::size_t>(shape) >= result->shapes.size() ||
                            result->shapes[shape].empty() ||
                            (visual[1].get<bool>() && result->shapes[shape].size() != 1)
                        ) {
                            return {};
                        }

                        decoded = BlockGeometryVisual{static_cast<std::int32_t>(shape), visual[1], visual[2].get<std::array<std::string, 6>>()};
                        constexpr std::string_view texture_prefix = "minecraft:blocks/";

                        for (const auto& texture : decoded->textures) {
                            if (
                                !texture.starts_with(texture_prefix) ||
                                texture.size() <= texture_prefix.size() ||
                                texture.size() > 128 ||
                                texture.substr(texture_prefix.size()).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos
                            ) {
                                return {};
                            }
                        }
                    }

                    result->visuals.push_back(std::move(decoded));
                }
            }

            const auto& value = document.at("states")[index];

            if (
                !value.is_array() ||
                value.size() != 9 ||
                !value[4].is_boolean() ||
                !value[5].is_array() ||
                (value[5].size() != 0 && value[5].size() != 3)
            ) {
                return {};
            }

            for (const auto field : {0, 1, 2, 3, 6, 8}) {
                if (!value[field].is_number_integer() || value[field] < -1 || value[field] > 8192) {
                    return {};
                }
            }

            if (
                value[3] < 0 ||
                value[3] > 3 ||
                value[6] < 0 ||
                value[6] > 2 ||
                value[8] < 0 ||
                value[8] > 3
            ) {
                return {};
            }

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

            if (
                !std::isfinite(state.fluid_height) ||
                state.fluid_height < 0 ||
                state.fluid_height > 1 ||
                (state.fluid == 0 && state.fluid_height != 0)
            ) {
                return {};
            }

            for (const auto offset : state.offset) {
                if (!std::isfinite(offset) || offset < -0.5 || offset > 0) {
                    return {};
                }
            }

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
}

std::shared_ptr<const BlockGeometryTable> available_block_geometry(std::int32_t protocol, std::string_view release) {
    const auto geometry = available_local_geometry(protocol, release);

    return geometry ? geometry->blocks : nullptr;
}

std::shared_ptr<const BlockGeometryTable> load_local_block_geometry(std::int32_t protocol, std::string_view release) {
    const auto geometry = local_geometry(protocol, release);

    return geometry ? geometry->blocks : nullptr;
}

std::array<double, 3> block_geometry_offset(const BlockGeometryState& state, const std::array<std::int32_t, 3>& position) {
    const auto x = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(position[0]) * 3129871u)));
    const auto z = static_cast<std::uint64_t>(static_cast<std::int64_t>(position[2]));

    auto seed = x ^ (z * 116129781u);
    seed = seed * seed * 42317861u + seed * 11u;
    seed >>= 16;

    return {
        std::clamp(((seed & 15) / 15.0 - 0.5) * 0.5, state.offset[0], -state.offset[0]),
        (((seed >> 4) & 15) / 15.0 - 1.0) * -state.offset[1],
        std::clamp((((seed >> 8) & 15) / 15.0 - 0.5) * 0.5, state.offset[2], -state.offset[2])
    };
}

std::optional<double> intersect_geometry_box(const GeometryBox& box, const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maximum_distance) {
    double enter = 0;
    double leave = maximum_distance;

    for (int axis = 0; axis < 3; ++axis) {
        if (
            !std::isfinite(origin[axis]) ||
            !std::isfinite(direction[axis]) ||
            !std::isfinite(box[axis]) ||
            !std::isfinite(box[axis + 3])
        ) {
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

std::optional<BlockShapeHit> intersect_block_outline(const BlockGeometryTable* table, std::uint16_t state, const std::array<std::int32_t, 3>& position, const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maximum_distance) {
    const auto* info = table && state < table->states.size() ? &table->states[state] : nullptr;
    const bool verified = info && info->outline >= 0 && !(info->contextual & 1);
    const GeometryBox cube{0, 0, 0, 1, 1, 1};
    std::span<const GeometryBox> boxes = verified ? table->boxes(info->outline) : std::span<const GeometryBox>(&cube, 1);
    const auto offset = verified && info->outline_offset ? block_geometry_offset(*info, position) : std::array<double, 3>{};
    std::optional<BlockShapeHit> result;

    const auto test_box = [&](GeometryBox box, bool fluid) {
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
        test_box(box, false);
    }

    if (boxes.empty() && info && info->fluid) {
        test_box({0, 0, 0, 1, info->fluid_height, 1}, true);
    }

    return result;
}

}
