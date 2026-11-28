// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketHistory.hpp"

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc {

struct PacketDraft {
    std::uint64_t id;
    std::uint64_t source_sequence;
    PacketContext context;
    MinecraftPacket packet;
    std::vector<std::byte> original_payload;
};

class PacketDraftStore {
public:
    explicit PacketDraftStore(std::size_t maximum_drafts = 32, std::size_t maximum_bytes = 1024 * 1024);

    std::expected<std::uint64_t, std::string> create(const PacketHistoryEntry& entry);
    std::expected<void, std::string> edit(std::uint64_t id, const std::vector<std::byte>& payload);
    std::expected<void, std::string> edit_field(std::uint64_t id, std::string_view expression);
    bool erase(std::uint64_t id);
    std::expected<void, std::string> reset(std::uint64_t id);

    std::optional<PacketDraft> find(std::uint64_t id) const;
    std::vector<PacketDraft> snapshot() const;

private:
    static constexpr std::size_t MAXIMUM_PAYLOAD_BYTES = 64 * 1024;

    std::map<std::uint64_t, PacketDraft> drafts;
    std::size_t maximum_drafts;
    std::size_t maximum_bytes;
    std::size_t retained_bytes = 0;
    std::uint64_t next_id = 1;
};

}
