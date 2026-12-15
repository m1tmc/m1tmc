// SPDX-License-Identifier: MPL-2.0

#include "control/PacketHistory.hpp"

#include "control/PacketInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::nullopt;
using std::optional;
using std::size_t;
using std::string;
using std::uint64_t;

namespace {

constexpr size_t MAXIMUM_HISTORY_PACKET_BYTES = 64 * 1024;
constexpr size_t MAXIMUM_SNAPSHOT_ENTRIES = 100;
constexpr size_t MAXIMUM_SNAPSHOT_PAYLOAD_BYTES = 1024 * 1024;

}

string PacketHistoryEntry::name() const {
    return observed_name.empty() ? packet_name(packet, context) : observed_name;
}

PacketHistory::PacketHistory(size_t maximum_entries, size_t maximum_bytes) : maximum_entries(maximum_entries), maximum_bytes(maximum_bytes) {
}

void PacketHistory::record(const PlayPacketEvent& event) {
    if (event.delivery || event.interception) {
        return;
    }

    const auto payload_bytes = event.original.payload.size();

    if (maximum_entries == 0 || payload_bytes > maximum_bytes || payload_bytes > MAXIMUM_HISTORY_PACKET_BYTES) {
        ++skipped;
        return;
    }

    while (!entries.empty() && (entries.size() >= maximum_entries || payload_bytes > maximum_bytes - retained_bytes)) {
        retained_bytes -= entries.front().packet.payload.size();
        entries.pop_front();
        ++evicted;
    }

    const auto& original = event.original;
    entries.push_back({event.sequence, original.context, {original.identifier, original.payload}, event.injected, string(original.name.value_or(""))});
    retained_bytes += payload_bytes;
}

PacketHistorySnapshot PacketHistory::snapshot(const PacketHistoryFilter& filter) const {
    PacketHistorySnapshot result{{}, entries.size(), retained_bytes, evicted, skipped};
    size_t bytes = 0;

    for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
        if (!matches_history_filter(*entry, filter)) {
            continue;
        }

        if (result.entries.size() == MAXIMUM_SNAPSHOT_ENTRIES || entry->packet.payload.size() > MAXIMUM_SNAPSHOT_PAYLOAD_BYTES - bytes) {
            break;
        }

        bytes += entry->packet.payload.size();
        result.entries.push_back(*entry);
    }

    return result;
}

optional<PacketHistoryEntry> PacketHistory::find(uint64_t sequence) const {
    const auto found = std::ranges::find(entries, sequence, &PacketHistoryEntry::sequence);

    if (found == entries.end()) {
        return nullopt;
    }

    return *found;
}

bool matches_history_filter(const PacketHistoryEntry& entry, const PacketHistoryFilter& filter) {
    if (filter.state && *filter.state != entry.context.state) {
        return false;
    }

    for (const auto& excluded : filter.excluded) {
        if (entry.context.state == ProtocolState::Play &&
            entry.packet.identifier == excluded.identifier &&
            (!excluded.direction || entry.context.direction == *excluded.direction)) {
            return false;
        }
    }

    if (filter.direction && *filter.direction != entry.context.direction) {
        return false;
    }

    if (filter.identifier && *filter.identifier != entry.packet.identifier) {
        return false;
    }

    if (filter.injected && *filter.injected != entry.injected) {
        return false;
    }

    if (filter.minimum_bytes && entry.packet.payload.size() < *filter.minimum_bytes) {
        return false;
    }

    if (filter.maximum_bytes && entry.packet.payload.size() > *filter.maximum_bytes) {
        return false;
    }

    if (!filter.name.empty()) {
        auto name = entry.name();
        auto query = filter.name;
        const auto lower = [](unsigned char value) {
            if (value >= 'A' && value <= 'Z') {
                return static_cast<char>(value + 'a' - 'A');
            }

            return static_cast<char>(value);
        };
        std::transform(name.begin(), name.end(), name.begin(), lower);
        std::transform(query.begin(), query.end(), query.begin(), lower);

        if (name.find(query) == string::npos) {
            return false;
        }
    }

    return true;
}

}
