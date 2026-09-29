#pragma once

#include "protocol/PacketDirection.hpp"
#include "protocol/play/KeepAlivePacket.hpp"
#include "protocol/play/PlayPacketDecodeError.hpp"

#include <cstddef>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(
    std::span<const std::byte> packet_data,
    PacketDirection direction
);

}
