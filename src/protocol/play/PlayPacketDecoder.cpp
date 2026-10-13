#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PlayPacketCodecs.hpp"

namespace m1tmc {

using std::expected;
using std::optional;
using std::unexpected;

expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(const MinecraftPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::decode_keep_alive(packet, context);
        default:
            return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }
}

expected<HeldItemSlotPacket, PlayPacketDecodeError> decode_held_item_slot_packet(const MinecraftPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::decode_held_item_slot(packet, context);
        default:
            return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }
}

expected<DifficultyPacket, PlayPacketDecodeError> decode_difficulty_packet(const MinecraftPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::decode_difficulty(packet, context);
        default:
            return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }
}

expected<optional<TypedPlayPacket>, PlayPacketDecodeError> decode_typed_play_packet(const MinecraftPacket& packet, const PacketContext& context) {
    switch (context.protocol_version) {
        case MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8:
            return v772::decode_typed(packet, context);
        default:
            return optional<TypedPlayPacket>{};
    }
}

}
