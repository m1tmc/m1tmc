#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/play/DifficultyPacket.hpp"
#include "protocol/play/HeldItemSlotPacket.hpp"
#include "protocol/play/PlayPacketEncodeError.hpp"

#include <expected>

namespace m1tmc {

std::expected<MinecraftPacket, PlayPacketEncodeError> encode_difficulty_packet(const DifficultyPacket& packet, const PacketContext& context);
std::expected<MinecraftPacket, PlayPacketEncodeError> encode_held_item_slot_packet(const HeldItemSlotPacket& packet, const PacketContext& context);

}
