// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

std::expected<std::uint64_t, std::string> parse_integer_bits(std::string_view text, std::size_t bits, bool signed_value);
std::uint64_t sign_extend(std::uint64_t value, std::size_t bits);
std::uint64_t fixed_bits(std::span<const std::byte> bytes);
void append_fixed_bytes(std::vector<std::byte>& bytes, std::uint64_t value, std::size_t count);

std::expected<std::vector<std::byte>, std::string> encode_uuid_value(std::string_view value);
std::string uuid_text(std::span<const std::byte, 16> bytes);

}
