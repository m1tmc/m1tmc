#include "protocol/status/StatusResponseModifier.hpp"
#include "protocol/status/StatusProtocolConstants.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace m1tmc {

using nlohmann::ordered_json;
using std::expected;
using std::move;
using std::string;
using std::string_view;
using std::unexpected;

expected<StatusResponsePacket, StatusResponseModificationError> replace_status_response_description(const StatusResponsePacket& status_response_packet, string_view replacement_description) {
    ordered_json response_json = ordered_json::parse(status_response_packet.response_json, nullptr, false);

    if (response_json.is_discarded() || !response_json.is_object()) {
        return unexpected(StatusResponseModificationError::InvalidJson);
    }

    response_json["description"] = string(replacement_description);

    string modified_response_json = response_json.dump();

    if (modified_response_json.size() > MAXIMUM_STATUS_RESPONSE_BYTE_COUNT) {
        return unexpected(StatusResponseModificationError::ResponseTooLarge);
    }

    return StatusResponsePacket{move(modified_response_json)};
}

}
