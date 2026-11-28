// SPDX-License-Identifier: MPL-2.0

#include "protocol/MinecraftPacketEncoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::unexpected;
using std::vector;

expected<vector<byte>, MinecraftPacketEncodeError> encode_minecraft_packet(const MinecraftPacket& packet) {
    if (packet.identifier < 0) {
        return unexpected(MinecraftPacketEncodeError::InvalidIdentifier);
    }

    vector<byte> encoded_packet = encode_varint(packet.identifier);
    encoded_packet.insert(encoded_packet.end(), packet.payload.begin(), packet.payload.end());

    return encoded_packet;
}

}
