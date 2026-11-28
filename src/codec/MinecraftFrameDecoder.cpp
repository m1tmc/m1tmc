// SPDX-License-Identifier: MPL-2.0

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

expected<void, MinecraftFrameDecodeError> MinecraftFrameDecoder::append(span<const byte> received_data) {
    const size_t unread_bytes = buffered_data.size() - read_offset;

    if (received_data.size() > MAXIMUM_FRAME_BUFFER_BYTES - unread_bytes) {
        return unexpected(MinecraftFrameDecodeError::BufferLimitReached);
    }

    if (read_offset != 0) {
        buffered_data.erase(buffered_data.begin(), buffered_data.begin() + static_cast<ptrdiff_t>(read_offset));
        read_offset = 0;
    }

    buffered_data.insert(buffered_data.end(), received_data.begin(), received_data.end());

    return {};
}

expected<optional<MinecraftFrame>, MinecraftFrameDecodeError> MinecraftFrameDecoder::next_frame() {
    if (buffered_data.empty()) {
        return nullopt;
    }

    const auto buffered_bytes = span<const byte>(buffered_data).subspan(read_offset);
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

    if (packet_byte_count > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftFrameDecodeError::PacketTooLarge);
    }

    const size_t complete_frame_size = packet_length.encoded_byte_count + packet_byte_count;

    if (buffered_bytes.size() < complete_frame_size) {
        return nullopt;
    }

    const span<const byte> packet_data = buffered_bytes.subspan(packet_length.encoded_byte_count, packet_byte_count);
    MinecraftFrame decoded_frame{vector<byte>(packet_data.begin(), packet_data.end())};

    read_offset += complete_frame_size;

    if (read_offset == buffered_data.size()) {
        buffered_data.clear();
        read_offset = 0;
    }

    return optional<MinecraftFrame>{move(decoded_frame)};
}

vector<byte> MinecraftFrameDecoder::take_buffered_data() {
    if (read_offset != 0) {
        buffered_data.erase(buffered_data.begin(), buffered_data.begin() + static_cast<ptrdiff_t>(read_offset));
    }

    vector<byte> result = move(buffered_data);
    clear();

    return result;
}

void MinecraftFrameDecoder::clear() {
    buffered_data = vector<byte>{};
    read_offset = 0;
}

}
