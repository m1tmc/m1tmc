// SPDX-License-Identifier: MPL-2.0

#include "codec/MinecraftFrameEncoder.hpp"

#include "codec/MinecraftFrame.hpp"
#include "codec/VarInt.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::span;
using std::unexpected;
using std::vector;

expected<vector<byte>, MinecraftFrameEncodeError> encode_minecraft_frame(span<const byte> packet_data) {
    if (packet_data.empty()) {
        return unexpected(MinecraftFrameEncodeError::InvalidPacketLength);
    }

    if (packet_data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftFrameEncodeError::PacketTooLarge);
    }

    vector<byte> encoded_frame = encode_varint(static_cast<int32_t>(packet_data.size()));
    encoded_frame.reserve(encoded_frame.size() + packet_data.size());
    encoded_frame.insert(encoded_frame.end(), packet_data.begin(), packet_data.end());

    return encoded_frame;
}

}
