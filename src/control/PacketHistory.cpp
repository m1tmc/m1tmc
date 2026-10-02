#include "control/PacketHistory.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::min;
using std::nullopt;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::uint64_t;

PacketHistory::PacketHistory(size_t maximum_entries, size_t maximum_bytes) : maximum_entries(maximum_entries), maximum_bytes(maximum_bytes) {}

void PacketHistory::record(const PlayPacketEvent& event) {
    const auto size = event.original.payload.size();
    if (maximum_entries == 0 || size > maximum_bytes || size > 65536) {
        ++skipped;
        return;
    }
    while (!entries.empty() && (entries.size() >= maximum_entries || size > maximum_bytes - retained_bytes)) {
        retained_bytes -= entries.front().packet.payload.size();
        entries.pop_front();
        ++evicted;
    }
    entries.push_back({event.sequence, event.original.context, {event.original.identifier, event.original.payload}, event.injected});
    retained_bytes += size;
}

optional<PacketHistoryEntry> PacketHistory::find(uint64_t sequence) const {
    const auto selected = std::find_if(selection.begin(), selection.end(), [sequence](const auto& entry) { return entry.sequence == sequence; });
    if (selected != selection.end()) {
        return *selected;
    }
    const auto found = std::find_if(entries.begin(), entries.end(), [sequence](const auto& entry) { return entry.sequence == sequence; });
    return found == entries.end() ? nullopt : optional<PacketHistoryEntry>(*found);
}

string PacketHistory::list(const ConsoleCommand& command) {
    selection.clear();
    ostringstream output;
    output << "Original packets: " << entries.size() << " retained, " << retained_bytes << " payload bytes, " << evicted << " evicted, " << skipped << " skipped (>64 KiB or budget). Newest first, up to 20 matches. Listed packets stay available until the next history command for this session or session closure.\n";
    size_t shown = 0;
    for (auto entry = entries.rbegin(); entry != entries.rend() && shown < 20; ++entry) {
        if (command.filtered && (entry->context.direction != command.direction || entry->packet.identifier != command.packet.identifier)) {
            continue;
        }
        selection.push_back(*entry);
        output << entry->sequence << ' ' << (entry->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " id=0x" << std::hex << entry->packet.identifier << std::dec << " bytes=" << entry->packet.payload.size() << (entry->injected ? " injected" : " received") << '\n';
        ++shown;
    }
    if (shown == 0) {
        output << "No retained packets match.\n";
    }
    return output.str();
}

string PacketHistory::inspect(uint64_t sequence) const {
    const auto entry = find(sequence);
    if (!entry) {
        return "Packet is not retained in this session.";
    }
    ostringstream output;
    output << "Sequence " << sequence << ", original payload, " << (entry->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << ", protocol " << entry->context.protocol_version << ", id=0x" << std::hex << entry->packet.identifier << std::dec << ", " << entry->packet.payload.size() << " bytes\n";
    for (size_t index = 0; index < min(entry->packet.payload.size(), size_t{256}); ++index) {
        output << std::hex << std::setfill('0') << std::setw(2) << std::to_integer<unsigned int>(entry->packet.payload[index]);
    }
    if (entry->packet.payload.empty()) {
        output << '-';
    }
    if (entry->packet.payload.size() > 256) {
        output << " ... (display limited to 256 bytes; full payload retained)";
    }
    return output.str();
}

}
