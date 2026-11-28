// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace m1tmc {

struct PacketCatalogEntry {
    PacketContext context;
    std::int32_t identifier;
    std::string name;
    std::vector<std::string> fields = {};
};

std::vector<PacketCatalogEntry> packet_catalog(std::int32_t protocol);
std::vector<std::string> packet_catalog_structure(const PacketCatalogEntry& entry);
std::expected<MinecraftPacket, std::string> make_packet_preview(const PacketCatalogEntry& entry);
std::expected<MinecraftPacket, std::string> make_packet_template(const PacketCatalogEntry& entry);

}
