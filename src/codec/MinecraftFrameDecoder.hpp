#pragma once

#include "codec/MinecraftFrame.hpp"
#include "codec/MinecraftFrameDecodeError.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

class MinecraftFrameDecoder {
public:
    void append(std::span<const std::byte> received_data);
    std::expected<std::optional<MinecraftFrame>, MinecraftFrameDecodeError> next_frame();
    std::vector<std::byte> take_buffered_data();

private:
    static constexpr std::size_t MAXIMUM_INSPECTED_FRAME_SIZE = 8 * 1024 * 1024;

    std::vector<std::byte> buffered_data;
};

}
