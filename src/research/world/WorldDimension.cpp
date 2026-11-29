// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTracker.hpp"
#include "WorldPacketFields.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>

namespace m1tmc {

using std::int32_t;
using std::size_t;
using std::string;

namespace {

std::optional<string> field_text(const PacketField* value, const std::vector<std::byte>& payload) {
    if (!value || value->offset > payload.size() || value->length > payload.size() - value->offset) {
        return {};
    }

    PacketReader input{std::span(payload).subspan(value->offset, value->length)};
    const auto result = input.read_string(256);

    return result && !input.has_remaining_data() ? std::optional<string>{*result} : std::nullopt;
}

bool core_version(const string& version, const ProtocolDefinition& protocol) {
    return std::find(protocol.minecraft_releases.begin(), protocol.minecraft_releases.end(), version) != protocol.minecraft_releases.end();
}

}

void WorldTracker::configure(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, bool known_packs) {
    const auto& packet = event.original;
    const bool from_server = packet.context.direction == PacketDirection::ServerToClient;

    if (known_packs) {
        PacketReader reader(packet.payload);
        const auto count = reader.read_varint();

        if (!count || *count < 0 || *count > 64) {
            reset(state, "Invalid known-pack negotiation; dimension bounds unavailable", true);
            ++state.view.rejected;

            return;
        }

        bool accepted = false;
        std::set<string> offered;
        std::set<string> server_releases;

        for (int32_t index = 0; index < *count; ++index) {
            const auto space = reader.read_string(256);
            const auto name = reader.read_string(256);
            const auto version = reader.read_string(256);

            if (!space || !name || !version) {
                reset(state, "Truncated known-pack negotiation", true);
                ++state.view.rejected;

                return;
            }

            if (*space == "minecraft" && *name == "core") {
                if (version->empty()) {
                    reset(state, "Missing Minecraft core release", true);
                    ++state.view.rejected;

                    return;
                }

                server_releases.insert(*version);

                if (core_version(*version, protocol)) {
                    offered.insert(*version);
                    accepted = accepted || state.offered_core.contains(*version);
                }
            }
        }

        if (reader.has_remaining_data() || server_releases.size() > 1) {
            reset(state, "Invalid or ambiguous known-pack negotiation", true);
            ++state.view.rejected;
        } else if (from_server) {
            state.view.release = server_releases.empty() ? string{} : *server_releases.begin();
            state.offered_core = std::move(offered);
            state.known_core = false;
        } else {
            state.known_core = accepted;
        }

        return;
    }

    if (protocol.chunks->registry_codec) {
        const auto decoded = decode_world_registry_codec(packet.payload);
        reset(state, decoded ? "Waiting for the observed Play dimension" : "Registry codec unavailable: " + decoded.error(), true);

        if (!decoded) {
            ++state.view.rejected;

            return;
        }

        state.dimensions = decoded->dimensions;
        state.biome_count = decoded->biome_count;

        if (protocol.minecraft_releases.size() == 1) {
            state.view.release = protocol.minecraft_releases.front();
        }

        return;
    }

    const auto biomes = decode_world_biome_count(packet.payload);

    if (!biomes) {
        reset(state, "Biome registry unavailable: " + biomes.error(), true);
        ++state.view.rejected;

        return;
    }

    if (*biomes) {
        if (state.view.dimension.available) {
            reset(state, "Biome registry changed; waiting for fresh world data", false);
        }

        state.biome_count = **biomes;

        return;
    }

    const auto decoded = decode_world_dimensions(packet.payload);

    if (!decoded) {
        reset(state, "Dimension registry unavailable: " + decoded.error(), true);
        ++state.view.rejected;

        return;
    }

    if (decoded->empty()) {
        return;
    }

    reset(state, "Waiting for the observed Play dimension", false);
    state.dimensions = *decoded;

    if (!state.known_core) {
        return;
    }

    for (auto& dimension : state.dimensions) {
        if (dimension.transmitted) {
            continue;
        }

        if (dimension.name == "minecraft:overworld" || dimension.name == "minecraft:overworld_caves") {
            dimension = {dimension.name, -64, 384, true};
        } else if (dimension.name == "minecraft:the_nether" || dimension.name == "minecraft:the_end") {
            dimension = {dimension.name, 0, 256, true};
        }
    }
}

void WorldTracker::enter_world(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, bool login) {
    const auto& layout = *protocol.chunks;
    const auto decode_limits = layout.login_registry ? StructuredDecodeLimits{131072, 32, 65536, 2 * 1024 * 1024} : StructuredDecodeLimits{4096, 32, 1024, 65536};
    const auto decoded = decode_packet_structure({event.original.identifier, event.original.payload}, event.original.context, decode_limits);

    if (layout.numeric_dimension && login) {
        reset(state, "Waiting for observed historical dimension data", true);
        state.biome_ids.assign(layout.fixed_biome_ids.begin(), layout.fixed_biome_ids.end());
        state.biome_count = static_cast<std::uint32_t>(state.biome_ids.size());

        if (protocol.minecraft_releases.size() == 1) {
            state.view.release = protocol.minecraft_releases.front();
        }
    }

    const auto bytes = [&](const PacketField* value) -> std::optional<std::span<const std::byte>> {
        if (!value || value->offset > event.original.payload.size() || value->length > event.original.payload.size() - value->offset) {
            return {};
        }

        return std::span(event.original.payload).subspan(value->offset, value->length);
    };

    if (layout.login_registry && login) {
        const auto codec = bytes(world_detail::field(decoded.fields, "dimensionCodec"));

        if (decoded.status != StructuredDecodeStatus::Complete || !codec) {
            reset(state, "Join Game registry data is malformed or incomplete", true);
            ++state.view.rejected;

            return;
        }

        const auto registry = decode_world_registry_codec(*codec, layout.named_nbt, layout.fixed_dimension_height, layout.sections != ChunkSectionLayout::Continuous, layout.fixed_biome_ids);
        reset(state, registry ? "Waiting for observed chunks" : "Join Game registry unavailable: " + registry.error(), true);

        if (!registry) {
            ++state.view.rejected;

            return;
        }

        state.dimensions = registry->dimensions;
        state.biome_count = registry->biome_count;
        state.biome_ids = registry->biome_ids;

        if (protocol.minecraft_releases.size() == 1) {
            state.view.release = protocol.minecraft_releases.front();
        }
    }

    const bool named = layout.registry_codec;
    const auto* spawn = world_detail::field(decoded.fields, "worldState");
    const PacketField* type = nullptr;
    const auto name = decode_world_name(decoded, event.original.payload, layout);

    if (named) {
        type = world_detail::field(decoded.fields, login && layout.fixed_biome_ids.empty() ? "worldType" : "dimension");
    } else if (spawn) {
        type = world_detail::field(spawn->children, "dimension");
    }

    std::optional<WorldDimension> selected;

    if (layout.numeric_dimension) {
        type = world_detail::field(decoded.fields, "dimension");

        if (type && name) {
            selected = WorldDimension{"", 0, 256, true, true, type->integer == 0};
        }
    }

    const auto inline_bytes = layout.inline_dimension ? bytes(world_detail::field(decoded.fields, "dimension")) : std::nullopt;
    bool inline_changed = false;

    if (
        layout.inline_dimension &&
        inline_bytes &&
        name &&
        !state.dimensions.empty() &&
        state.biome_count
    ) {
        const auto dimension = decode_world_inline_dimension(*inline_bytes, layout.fixed_dimension_height);

        if (dimension) {
            selected = *dimension;
            inline_changed = !std::ranges::equal(state.inline_dimension, *inline_bytes);
        }
    }

    if (
        !layout.inline_dimension &&
        !layout.numeric_dimension &&
        type &&
        name
    ) {
        if (named) {
            const auto identity = field_text(type, event.original.payload);
            const auto found = std::find_if(state.dimensions.begin(), state.dimensions.end(), [&](const auto& value) { return identity && value.name == *identity; });

            if (found != state.dimensions.end()) {
                selected = *found;
            }
        } else if (type->integer && *type->integer >= 0 && static_cast<size_t>(*type->integer) < state.dimensions.size()) {
            selected = state.dimensions[*type->integer];
        }
    }

    if (!selected) {
        string message;

        if (layout.numeric_dimension) {
            message = "Historical dimension is malformed or unsupported; terrain unavailable";
        } else if (layout.login_registry) {
            message = "Dimension identity or bounds unavailable; reconnect to receive Join Game registry data";
        } else {
            message = "Dimension identity or bounds unavailable; connect before Configuration registry data arrives";
        }

        reset(state, message, false);
        ++state.view.rejected;

        return;
    }

    const auto dimension = *selected;
    const bool changed = login ||
        inline_changed ||
        state.view.world_name != *name ||
        state.view.dimension.name != dimension.name ||
        state.view.dimension.min_y != dimension.min_y ||
        state.view.dimension.height != dimension.height;

    if (changed) {
        reset(state, "Waiting for observed chunks", false);
    }

    if (inline_bytes) {
        state.inline_dimension.assign(inline_bytes->begin(), inline_bytes->end());
    }

    state.view.world_name = *name;
    state.view.dimension = dimension;
    state.view.dimension_sequence = event.sequence;

    if (!dimension.available) {
        state.view.message = "Dimension bounds were omitted or exceed the supported 512-block height; terrain unavailable";
    }
}

}
