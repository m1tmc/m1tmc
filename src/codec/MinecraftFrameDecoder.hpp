#pragma once

#include "codec/MinecraftFrame.hpp"
#include "codec/MinecraftFrameDecodeError.hpp"

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

class MinecraftFrameDecoder {
public:
    std::expected<std::vector<MinecraftFrame>, MinecraftFrameDecodeError> consume(std::span<const std::byte> received_data);

private:
    static constexpr std::size_t MAXIMUM_INSPECTED_FRAME_SIZE = 8 * 1024 * 1024;

    std::vector<std::byte> buffered_data;
};

}
