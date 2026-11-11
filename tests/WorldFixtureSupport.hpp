// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "codec/VarInt.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>

namespace m1tmc::test::world {

inline nlohmann::json synthetic_block_reports() {
    nlohmann::json tables = nlohmann::json::array();
    nlohmann::json releases = nlohmann::json::array();
    for (const auto& definition : supported_protocols()) {
        if (!definition.chunks || definition.version < 769 || definition.version > 772) {
            continue;
        }
        nlohmann::json states = nlohmann::json::array();
        for (int state = 0; state <= definition.chunks->maximum_state; ++state) {
            states.push_back({"minecraft:fixture_unknown", nlohmann::json::object()});
        }
        states[0] = {"minecraft:air", nlohmann::json::object()};
        states[1] = {"minecraft:stone", nlohmann::json::object()};
        states[9] = {definition.version == 769 ? "minecraft:diamond_ore" : "minecraft:oak_door", {{"open", "false"}, {"facing", "north"}}};
        states[10] = {"minecraft:oak_door", {{"open", "true"}, {"facing", "south"}}};
        const auto table = tables.size();
        tables.push_back(std::move(states));
        for (const auto release : definition.minecraft_releases) {
            releases.push_back({{"release", release}, {"protocol", definition.version}, {"table", table}});
        }
    }
    return {{"format", 2}, {"tables", std::move(tables)}, {"releases", std::move(releases)}};
}

inline nlohmann::json fixture(int protocol, const std::string& suffix = {}) {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "world" / (std::to_string(protocol) + suffix + ".json.gz");
    auto* file = gzopen(path.string().c_str(), "rb");
    require(file, "World fixture must open.");
    std::string text(512 * 1024, '\0');
    const auto count = gzread(file, text.data(), static_cast<unsigned int>(text.size()));
    const bool finished = count > 0 && gzeof(file);
    gzclose(file);
    require(finished, "Full-column fixture must fit its bounded input buffer.");
    text.resize(static_cast<std::size_t>(count));
    return nlohmann::json::parse(text);
}

inline std::vector<std::byte> payload(const nlohmann::json& source, const std::string& name) {
    const auto decoded = decode_hex(source.at(name).get<std::string>(), 2 * 1024 * 1024);
    require(decoded.has_value(), "Fixture packet bytes must decode.");
    return *decoded;
}

inline PlayPacketEvent event(
    int protocol, const std::string& name, std::uint64_t sequence, std::vector<std::byte> data, const std::string& session = "world-connection") {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.session_id = session;
    result.origin = PlayPacketOrigin::Received;
    result.protocol_generation = 5;
    result.original.context = {protocol, ProtocolState::Play, PacketDirection::ServerToClient};
    result.original.identifier = play_packet_identifier(protocol, PacketDirection::ServerToClient, name);
    result.original.payload = std::move(data);
    return result;
}

inline PlayPacketEvent registry(int protocol, std::vector<std::byte> data, const std::string& session = "world-connection") {
    PlayPacketEvent result;
    result.sequence = 1;
    result.session_id = session;
    result.origin = PlayPacketOrigin::Received;
    result.original.context = {protocol, ProtocolState::Configuration, PacketDirection::ServerToClient};
    result.original.identifier = get_protocol_definition(protocol)->chunks->registry_data;
    result.original.payload = std::move(data);
    return result;
}

inline void integer(std::vector<std::byte>& bytes, std::int32_t value) {
    const auto encoded = encode_varint(value);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

inline void text(std::vector<std::byte>& bytes, const std::string& value) {
    integer(bytes, static_cast<std::int32_t>(value.size()));
    for (const auto character : value) {
        bytes.push_back(static_cast<std::byte>(character));
    }
}

inline void fixed(std::vector<std::byte>& bytes, std::uint64_t value, int size) {
    for (int index = size - 1; index >= 0; --index) {
        bytes.push_back(static_cast<std::byte>((value >> (index * 8)) & 255));
    }
}

inline PlayPacketEvent block_action(int protocol, const std::string& name, std::uint64_t sequence, std::array<std::int32_t, 3> position, int status = 0) {
    std::vector<std::byte> data;
    integer(data, name == "block_dig" ? status : 1);
    fixed(data,
        (static_cast<std::uint64_t>(position[0]) & 0x3ffffff) << 38 | (static_cast<std::uint64_t>(position[2]) & 0x3ffffff) << 12 |
            (static_cast<std::uint64_t>(position[1]) & 4095),
        8);
    if (name == "block_dig") {
        data.push_back(std::byte{1});
    } else {
        integer(data, 1);
        for (const float value : {0.25f, 0.5f, 0.75f}) {
            fixed(data, std::bit_cast<std::uint32_t>(value), 4);
        }
        data.push_back(std::byte{0});
        data.push_back(std::byte{1});
    }
    integer(data, 123);
    auto result = event(protocol, "map_chunk", sequence, {}, "world-connection");
    result.original.context.direction = PacketDirection::ClientToServer;
    result.original.identifier = play_packet_identifier(protocol, PacketDirection::ClientToServer, name);
    result.original.payload = std::move(data);
    return result;
}

}
