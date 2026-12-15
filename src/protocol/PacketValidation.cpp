// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketValidation.hpp"

#include "protocol/PacketDecoderLayout.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <nlohmann/json.hpp>

namespace m1tmc {

using std::expected;
using std::unexpected;

expected<void, PacketValidationError> validate_play_packet(const MinecraftPacket& packet, const PacketContext& context) {
    const auto name = get_play_packet_name(packet.identifier, context);
    if (!name) {
        return {};
    }

    const auto schema = packet_decoder_layout::play_schema(context.protocol_version);
    if (!schema || !schema->contains("validation")) {
        return {};
    }

    const auto direction = context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
    const auto& rules = schema->at("validation").at(direction);

    if (!rules.contains(*name)) {
        return {};
    }

    const auto decoded = decode_packet_structure(packet, context);

    if (decoded.status != StructuredDecodeStatus::Complete) {
        const auto error = decoded.message == "Trailing bytes after the decoded layout" ? PacketValidationError::TrailingPacketData : PacketValidationError::InvalidPacketData;

        return unexpected(error);
    }

    for (const auto& [field_name, bounds] : rules.at(*name).items()) {
        bool within_bounds = false;

        for (const auto& field : decoded.fields) {
            if (field.name == field_name) {
                within_bounds = field.integer &&
                    *field.integer >= bounds.at(0).get<std::int64_t>() &&
                    *field.integer <= bounds.at(1).get<std::int64_t>();

                break;
            }
        }

        if (!within_bounds) {
            return unexpected(PacketValidationError::InvalidPacketData);
        }
    }

    return {};
}

}
