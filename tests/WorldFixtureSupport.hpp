#pragma once

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "codec/VarInt.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>
#include <algorithm>
#include <filesystem>

namespace m1tmc::test::world {

inline nlohmann::json fixture(int protocol) {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "world" / (std::to_string(protocol) + ".json.gz");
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

inline PlayPacketEvent event(int protocol, const std::string& name, std::uint64_t sequence, std::vector<std::byte> data, const std::string& session = "world-connection") {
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

}
