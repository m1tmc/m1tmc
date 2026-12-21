// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <optional>
#include <span>

namespace m1tmc {

std::optional<char32_t> next_utf8(std::span<const std::byte> bytes, std::size_t& position);
bool valid_utf8(std::span<const std::byte> bytes);

}
