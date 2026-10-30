// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

int hexadecimal_digit(char character);
void append_hex(std::string& text, std::span<const std::byte> bytes);
std::expected<std::vector<std::byte>, std::string> decode_hex(std::string_view text, std::size_t maximum_bytes, bool allow_whitespace = false);

}
