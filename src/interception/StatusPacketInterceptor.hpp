#pragma once

#include "interception/StatusPacketInterceptionError.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace m1tmc {

std::expected<std::optional<std::vector<std::byte>>, StatusPacketInterceptionError> intercept_server_status_packet(
    std::span<const std::byte> packet_data,
    std::string_view replacement_description
);

}
