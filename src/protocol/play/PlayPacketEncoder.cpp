#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PlayPacketCodecs.hpp"

namespace m1tmc {

using std::expected;
using std::unexpected;

expected<MinecraftPacket, PlayPacketEncodeError> encode_difficulty_packet(const DifficultyPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::encode_difficulty(packet, context);
        default:
            return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }
}

expected<MinecraftPacket, PlayPacketEncodeError> encode_held_item_slot_packet(const HeldItemSlotPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::encode_held_item_slot(packet, context);
        default:
            return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }
}

}
