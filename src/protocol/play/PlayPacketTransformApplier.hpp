#pragma once

#include "protocol/play/PlayPacketTransformApplyError.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

std::expected<std::optional<std::vector<std::byte>>, PlayPacketTransformApplyError> apply_play_packet_transform(std::span<const std::byte> original_wire_packet_data, const PlayPacketTransformResult& transform_result, std::optional<std::int32_t> compression_threshold);

}
