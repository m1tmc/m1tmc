#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"
#include "protocol/play/KeepAlivePacket.hpp"
#include "protocol/play/PlayPacketDecodeError.hpp"
#include "protocol/play/TypedPlayPacket.hpp"
#include "protocol/play/DifficultyPacket.hpp"

#include <expected>
#include <optional>

namespace m1tmc {

std::expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(const MinecraftPacket& packet, PacketDirection direction);
std::expected<std::optional<TypedPlayPacket>, PlayPacketDecodeError>
decode_typed_play_packet(const MinecraftPacket& packet, PacketDirection direction);
std::expected<DifficultyPacket, PlayPacketDecodeError> decode_difficulty_packet(const MinecraftPacket& packet, PacketDirection direction);
}
