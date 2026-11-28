// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <nlohmann/json.hpp>

namespace m1tmc::detail {

inline constexpr std::size_t MAXIMUM_DOCUMENT_PAYLOAD_BYTES = 65536;

std::vector<std::uint32_t> nbt_utf16_units(std::string_view input);

nlohmann::json read_nbt_text(const std::vector<std::byte>& bytes, std::size_t offset);
nlohmann::json read_nbt_tag(const PacketField& field, const std::vector<std::byte>& bytes);
std::vector<std::byte> encode_nbt_tag(const nlohmann::json& value, bool named);
std::vector<std::byte> encode_nbt_text(const nlohmann::json& value);

}
