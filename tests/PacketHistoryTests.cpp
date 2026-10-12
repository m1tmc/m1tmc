#include "control/PacketHistory.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::PacketDirection;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryFilter;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using std::byte;
using std::string;
using std::uint64_t;

void require(bool condition, const string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

PlayPacketEvent event(uint64_t sequence, std::size_t size) {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
    result.original.identifier = 0x34;
    result.original.payload.assign(size, byte{0});
    return result;
}

}

int main() {
    PacketHistory history(2, 4);
    auto decision = event(99, 0);
    decision.interception = m1tmc::PlayPacketInterception{1, "held", 1, 4};
    history.record(decision);
    require(!history.find(99), "Interception decisions must not create replayable packets.");
    decision.interception.reset();
    decision.delivery = m1tmc::PlayPacketDelivery{1, true, ""};
    history.record(decision);
    require(!history.find(99), "Socket delivery events must not create replayable packets.");
    auto first = event(1, 2);
    history.record(first);
    first.original.payload[0] = byte{8};
    require(history.find(1)->packet.payload[0] == byte{0}, "History must own its original payload.");
    const auto selected = history.snapshot({});
    history.record(event(2, 2));
    history.record(event(3, 2));
    require(!history.find(1) && history.find(2) && history.find(3), "Entry limits must evict the oldest packet.");
    require(selected.entries.front().sequence == 1 && selected.entries.front().packet.payload[0] == byte{0}, "A UI snapshot must retain owning packet bytes after live-history eviction.");
    history.record(event(4, 3));
    require(!history.find(2) && !history.find(3) && history.find(4), "Byte limits must evict until the packet fits.");
    history.record(event(5, 5));
    require(!history.find(5) && history.find(4), "Oversized packets must not evict useful history.");
    const auto bounded = history.snapshot({});
    require(bounded.retained == 1 && bounded.retained_bytes == 3 && bounded.evicted == 3 && bounded.skipped == 1, "Snapshots must report exact retention and omission counters.");
    PacketHistory disabled(0, 0);
    disabled.record(event(1, 0));
    require(!disabled.find(1), "Zero entry capacity must disable retention.");
    PacketHistory large;
    large.record(event(1, 65537));
    require(!large.find(1), "Large payloads must be skipped.");
    large.record(event(2, 300));
    require(large.find(2)->packet.payload.size() == 300, "Snapshots and replay lookup must preserve the full retained payload.");
    PacketHistoryFilter filter;
    filter.direction = PacketDirection::ClientToServer;
    filter.identifier = 0x34;
    require(large.snapshot(filter).entries.size() == 1, "The matching direction and packet ID must appear.");
    filter.direction = PacketDirection::ServerToClient;
    require(large.snapshot(filter).entries.empty(), "Direction filters must distinguish matching IDs.");
    PacketHistory rolling(100, 1000);
    for (uint64_t sequence = 1; sequence <= 250; ++sequence) {
        rolling.record(event(sequence, 2));
    }
    const auto snapshot = rolling.snapshot({});
    require(snapshot.entries.size() == 100 && snapshot.entries.front().sequence == 250 && snapshot.entries.back().sequence == 151, "Snapshots must list retained packets newest first within the entry budget.");
    require(!rolling.find(150) && rolling.find(151), "Lookup must agree with actual live retention.");
    auto replay = *rolling.find(250);
    replay.packet.payload[0] = byte{9};
    require(rolling.find(250)->packet.payload[0] == byte{0}, "Outgoing replay edits must not change recorded originals.");
    PacketHistory separate_session;
    require(!separate_session.find(250), "History must remain scoped to its session.");
}
