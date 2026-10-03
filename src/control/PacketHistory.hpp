#pragma once

#include "events/PlayPacketEvent.hpp"
#include "control/ConsoleCommand.hpp"

#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace m1tmc {

struct PacketHistoryEntry {
    std::uint64_t sequence;
    PacketContext context;
    MinecraftPacket packet;
    bool injected;
};

struct PacketHistoryExclusion {
    std::optional<PacketDirection> direction;
    std::int32_t identifier;
    bool operator==(const PacketHistoryExclusion&) const = default;
};

struct PacketHistoryFilter {
    std::optional<PacketDirection> direction;
    std::optional<std::int32_t> identifier;
    std::string name = {};
    std::optional<bool> injected = {};
    std::optional<std::size_t> minimum_bytes = {};
    std::optional<std::size_t> maximum_bytes = {};
    std::vector<PacketHistoryExclusion> excluded = {};
};

bool matches_history_filter(const PacketHistoryEntry& entry, const PacketHistoryFilter& filter);

struct PacketHistorySnapshot {
    std::vector<PacketHistoryEntry> entries;
    std::size_t retained = 0;
    std::size_t retained_bytes = 0;
    std::uint64_t evicted = 0;
    std::uint64_t skipped = 0;
};

class PacketHistory {
public:
    explicit PacketHistory(std::size_t maximum_entries = 10000, std::size_t maximum_bytes = 16 * 1024 * 1024);
    void record(const PlayPacketEvent& event);
    PacketHistorySnapshot snapshot(const PacketHistoryFilter& filter) const;
    std::optional<PacketHistoryEntry> find(std::uint64_t sequence) const;
    std::string list(const ConsoleCommand& command);
    std::string inspect(std::uint64_t sequence) const;

private:
    std::deque<PacketHistoryEntry> entries;
    std::deque<PacketHistoryEntry> selection;
    std::size_t maximum_entries;
    std::size_t maximum_bytes;
    std::size_t retained_bytes = 0;
    std::uint64_t skipped = 0;
    std::uint64_t evicted = 0;
};

}
