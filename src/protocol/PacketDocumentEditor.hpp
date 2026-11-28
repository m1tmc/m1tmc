// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <string_view>

namespace m1tmc {

enum class PacketDocumentFormat {
    Nbt,
    Json,
    String,
    NbtString
};

struct PacketDocument {
    PacketDocumentFormat format;
    std::string text;
};

std::expected<nlohmann::json, std::string> read_packet_text_value(const PacketField& field, const std::vector<std::byte>& payload);
std::expected<std::vector<std::string>, std::string> packet_document_paths(const MinecraftPacket& packet, const PacketContext& context);
std::expected<PacketDocument, std::string> read_packet_document(const MinecraftPacket& packet, const PacketContext& context, std::string_view path);
std::expected<std::vector<std::byte>, std::string> edit_packet_document(const MinecraftPacket& packet, const PacketContext& context, std::string_view path, std::string_view text);

}
