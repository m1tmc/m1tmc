#include "codec/MinecraftFrameDecoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::ptrdiff_t;
using std::size_t;
using std::span;
using std::unexpected;
using std::vector;

expected<vector<MinecraftFrame>, MinecraftFrameDecodeError> MinecraftFrameDecoder::consume(span<const byte> received_data) {
    buffered_data.insert(buffered_data.end(), received_data.begin(), received_data.end());

    vector<MinecraftFrame> decoded_frames;
    size_t consumed_byte_count = 0;

    while (consumed_byte_count < buffered_data.size()) {
        const span<const byte> remaining_data(buffered_data.data() + consumed_byte_count, buffered_data.size() - consumed_byte_count);
        const auto packet_length_result = decode_varint(remaining_data);

        if (!packet_length_result) {
            return unexpected(MinecraftFrameDecodeError::MalformedVarInt);
        }

        if (!packet_length_result->has_value()) {
            break;
        }

        const DecodedVarInt packet_length = **packet_length_result;

        if (packet_length.value <= 0) {
            return unexpected(MinecraftFrameDecodeError::InvalidPacketLength);
        }

        const auto packet_length_as_size = static_cast<size_t>(packet_length.value);

        if (packet_length_as_size > MAXIMUM_INSPECTED_FRAME_SIZE) {
            return unexpected(MinecraftFrameDecodeError::PacketTooLarge);
        }

        const size_t complete_frame_size = packet_length.encoded_byte_count + packet_length_as_size;

        if (remaining_data.size() < complete_frame_size) {
            break;
        }

        const span<const byte> packet_data = remaining_data.subspan(packet_length.encoded_byte_count, packet_length_as_size);
        decoded_frames.push_back(MinecraftFrame{vector<byte>(packet_data.begin(), packet_data.end())});
        consumed_byte_count += complete_frame_size;
    }

    if (consumed_byte_count > 0) {
        buffered_data.erase(buffered_data.begin(), buffered_data.begin() + static_cast<ptrdiff_t>(consumed_byte_count));
    }

    return decoded_frames;
}

}
