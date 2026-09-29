#include "interception/StatusPacketInterceptor.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "protocol/status/StatusPacketEncoder.hpp"
#include "protocol/status/StatusResponseModifier.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::nullopt;
using std::optional;
using std::span;
using std::string_view;
using std::unexpected;
using std::vector;

expected<optional<vector<byte>>, StatusPacketInterceptionError> intercept_server_status_packet(span<const byte> packet_data, string_view replacement_description) {
    const auto packet_type_result = decode_status_packet_type(packet_data);

    if (!packet_type_result) {
        return unexpected(StatusPacketInterceptionError::InvalidPacket);
    }

    if (*packet_type_result == StatusPacketType::Ping) {
        return nullopt;
    }

    const auto status_response_result = decode_status_response_packet(packet_data);

    if (!status_response_result) {
        return unexpected(StatusPacketInterceptionError::InvalidPacket);
    }

    const auto modified_status_response = replace_status_response_description(*status_response_result, replacement_description);

    if (!modified_status_response) {
        return unexpected(StatusPacketInterceptionError::ModificationFailed);
    }

    const auto encoded_status_response = encode_status_response_packet(*modified_status_response);

    if (!encoded_status_response) {
        return unexpected(StatusPacketInterceptionError::EncodingFailed);
    }

    return *encoded_status_response;
}

}
