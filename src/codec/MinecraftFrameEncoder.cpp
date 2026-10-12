#include "codec/MinecraftFrameEncoder.hpp"

#include "codec/VarInt.hpp"

#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::numeric_limits;
using std::span;
using std::unexpected;
using std::vector;

expected<vector<byte>, MinecraftFrameEncodeError> encode_minecraft_frame(span<const byte> packet_data) {
    if (packet_data.size() > static_cast<std::size_t>(numeric_limits<int32_t>::max())) {
        return unexpected(MinecraftFrameEncodeError::PacketTooLarge);
    }

    vector<byte> encoded_frame = encode_varint(static_cast<int32_t>(packet_data.size()));
    encoded_frame.reserve(encoded_frame.size() + packet_data.size());
    encoded_frame.insert(encoded_frame.end(), packet_data.begin(), packet_data.end());

    return encoded_frame;
}

}
