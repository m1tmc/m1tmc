// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

std::string encode_packet_hex(std::span<const std::byte> payload);
std::expected<std::vector<std::byte>, std::string> parse_packet_hex(std::string_view text);

}
