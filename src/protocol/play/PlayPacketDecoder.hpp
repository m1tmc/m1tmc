#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/play/KeepAlivePacket.hpp"
#include "protocol/play/PlayPacketDecodeError.hpp"
#include "protocol/play/TypedPlayPacket.hpp"
#include "protocol/play/DifficultyPacket.hpp"
#include "protocol/play/HeldItemSlotPacket.hpp"

#include <expected>
#include <optional>

namespace m1tmc {

std::expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(const MinecraftPacket& packet, const PacketContext& context);
std::expected<std::optional<TypedPlayPacket>, PlayPacketDecodeError> decode_typed_play_packet(const MinecraftPacket& packet, const PacketContext& context);
std::expected<DifficultyPacket, PlayPacketDecodeError> decode_difficulty_packet(const MinecraftPacket& packet, const PacketContext& context);
std::expected<HeldItemSlotPacket, PlayPacketDecodeError> decode_held_item_slot_packet(const MinecraftPacket& packet, const PacketContext& context);
}
