// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/MinecraftFrame.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

enum class MinecraftFrameDecodeError {
    InvalidPacketLength,
    PacketTooLarge,
    MalformedVarInt,
    BufferLimitReached
};

class MinecraftFrameDecoder {
public:
    [[nodiscard]] std::expected<void, MinecraftFrameDecodeError> append(std::span<const std::byte> received_data);
    std::expected<std::optional<MinecraftFrame>, MinecraftFrameDecodeError> next_frame();

    std::vector<std::byte> take_buffered_data();
    void clear();

private:
    std::vector<std::byte> buffered_data;
    std::size_t read_offset = 0;
};

}
