#include "protocol/status/StatusPacketEncoder.hpp"

#include "codec/VarInt.hpp"
#include "protocol/status/StatusProtocolConstants.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::unexpected;
using std::vector;

namespace {

constexpr int32_t STATUS_INFORMATION_PACKET_IDENTIFIER = 0x00;

}

expected<vector<byte>, StatusPacketEncodeError> encode_status_response_packet(const StatusResponsePacket& status_response_packet) {
    if (status_response_packet.response_json.size() > MAXIMUM_STATUS_RESPONSE_BYTE_COUNT) {
        return unexpected(StatusPacketEncodeError::ResponseTooLarge);
    }

    vector<byte> encoded_packet = encode_varint(STATUS_INFORMATION_PACKET_IDENTIFIER);
    const vector<byte> encoded_string_length = encode_varint(static_cast<int32_t>(status_response_packet.response_json.size()));

    encoded_packet.reserve(encoded_packet.size() + encoded_string_length.size() + status_response_packet.response_json.size());
    encoded_packet.insert(encoded_packet.end(), encoded_string_length.begin(), encoded_string_length.end());

    for (const char character : status_response_packet.response_json) {
        encoded_packet.push_back(static_cast<byte>(static_cast<unsigned char>(character)));
    }

    return encoded_packet;
}

}
