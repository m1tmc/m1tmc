#pragma once

#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"

namespace m1tmc::v772 {

std::expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive(const MinecraftPacket& packet, const PacketContext& context);
std::expected<HeldItemSlotPacket, PlayPacketDecodeError> decode_held_item_slot(const MinecraftPacket& packet, const PacketContext& context);
std::expected<DifficultyPacket, PlayPacketDecodeError> decode_difficulty(const MinecraftPacket& packet, const PacketContext& context);
std::expected<std::optional<TypedPlayPacket>, PlayPacketDecodeError> decode_typed(const MinecraftPacket& packet, const PacketContext& context);
std::expected<MinecraftPacket, PlayPacketEncodeError> encode_difficulty(const DifficultyPacket& packet, const PacketContext& context);
std::expected<MinecraftPacket, PlayPacketEncodeError> encode_held_item_slot(const HeldItemSlotPacket& packet, const PacketContext& context);

}
