#include "codec/MinecraftFrameDecoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::move;
using std::nullopt;
using std::optional;
using std::ptrdiff_t;
using std::size_t;
using std::span;
using std::unexpected;
using std::vector;

void MinecraftFrameDecoder::append(span<const byte> received_data) {
    buffered_data.insert(buffered_data.end(), received_data.begin(), received_data.end());
}

expected<optional<MinecraftFrame>, MinecraftFrameDecodeError> MinecraftFrameDecoder::next_frame() {
    if (buffered_data.empty()) {
        return nullopt;
    }

    const span<const byte> buffered_bytes(buffered_data);
    const auto packet_length_result = decode_varint(buffered_bytes);

    if (!packet_length_result) {
        return unexpected(MinecraftFrameDecodeError::MalformedVarInt);
    }

    if (!packet_length_result->has_value()) {
        return nullopt;
    }

    const DecodedVarInt packet_length = **packet_length_result;

    if (packet_length.value <= 0) {
        return unexpected(MinecraftFrameDecodeError::InvalidPacketLength);
    }

    const size_t packet_byte_count = static_cast<size_t>(packet_length.value);

    if (packet_byte_count > MAXIMUM_INSPECTED_FRAME_SIZE) {
        return unexpected(MinecraftFrameDecodeError::PacketTooLarge);
    }

    const size_t complete_frame_size = packet_length.encoded_byte_count + packet_byte_count;

    if (buffered_bytes.size() < complete_frame_size) {
        return nullopt;
    }

    const span<const byte> packet_data = buffered_bytes.subspan(packet_length.encoded_byte_count, packet_byte_count);
    MinecraftFrame decoded_frame{vector<byte>(packet_data.begin(), packet_data.end())};

    buffered_data.erase(buffered_data.begin(), buffered_data.begin() + static_cast<ptrdiff_t>(complete_frame_size));

    return optional<MinecraftFrame>{move(decoded_frame)};
}

vector<byte> MinecraftFrameDecoder::take_buffered_data() {
    vector<byte> result = move(buffered_data);
    buffered_data = {};
    return result;
}

}
