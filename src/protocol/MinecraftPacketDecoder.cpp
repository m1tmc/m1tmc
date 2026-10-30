// SPDX-License-Identifier: MPL-2.0

#include "protocol/MinecraftPacketDecoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::span;
using std::unexpected;
using std::vector;

expected<MinecraftPacket, MinecraftPacketDecodeError> decode_minecraft_packet(span<const byte> packet_data) {
    const auto identifier_result = decode_varint(packet_data);

    if (!identifier_result) {
        return unexpected(MinecraftPacketDecodeError::MalformedIdentifier);
    }

    if (!identifier_result->has_value()) {
        return unexpected(MinecraftPacketDecodeError::IncompleteIdentifier);
    }

    const DecodedVarInt identifier = **identifier_result;

    if (identifier.value < 0) {
        return unexpected(MinecraftPacketDecodeError::InvalidIdentifier);
    }

    const span<const byte> payload = packet_data.subspan(identifier.encoded_byte_count);

    return MinecraftPacket{identifier.value, vector<byte>(payload.begin(), payload.end())};
}

}
