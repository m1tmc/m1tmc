// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc::entity_packets {

bool is_relevant_packet(std::string_view name, PacketDirection direction);

inline constexpr std::size_t MAXIMUM_ENTITY_SUMMARY_CHARACTERS = 384;

inline std::optional<std::int32_t> nonnegative_integer(const PacketField* field) {
    if (!field || !field->integer) {
        return {};
    }

    const auto value = *field->integer;

    if (value < 0 || value > std::numeric_limits<std::int32_t>::max()) {
        return {};
    }

    return static_cast<std::int32_t>(value);
}

inline std::string summarize_packet(const StructuredPacket& packet, std::string_view observations = {}) {
    std::string result;

    for (const PacketField& field : packet.fields) {
        if (!field.children.empty() || field.value == "no bytes") {
            continue;
        }

        if (!result.empty()) {
            result += ", ";
        }

        result += field.name + "=" + field.value;

        if (result.size() > MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
            result.resize(MAXIMUM_ENTITY_SUMMARY_CHARACTERS);
            result += "...";
            break;
        }
    }

    if (!observations.empty() && result.size() < MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
        result += (result.empty() ? "" : "; ") + std::string(observations);

        if (result.size() > MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
            result.resize(MAXIMUM_ENTITY_SUMMARY_CHARACTERS);
            result += "...";
        }
    }

    return result;
}

inline bool is_spawn_packet(std::string_view name) {
    return name == "spawn_entity" ||
        name == "named_entity_spawn" ||
        name == "spawn_entity_living" ||
        name == "spawn_entity_painting" ||
        name == "spawn_entity_experience_orb";
}

inline bool is_position_packet(std::string_view name) {
    return name == "position" ||
        name == "position_look" ||
        name == "rel_entity_move" ||
        name == "entity_move_look" ||
        name == "entity_teleport" ||
        name == "sync_entity_position" ||
        is_spawn_packet(name);
}

}
