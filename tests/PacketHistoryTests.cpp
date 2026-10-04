#include "control/PacketHistory.hpp"
#include <stdexcept>

namespace {
using m1tmc::ConsoleAction;
using m1tmc::ConsoleCommand;
using m1tmc::PacketHistory;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::parse_console_command;
using std::byte;
using std::string;

void require(bool condition, const string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

PlayPacketEvent event(std::uint64_t sequence, std::size_t size) {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.original.context = {772, ProtocolState::Play, PacketDirection::ClientToServer};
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
    require(!history.find(99), "Interception decisions must not create fake replayable packets.");
    auto first = event(1, 2);
    history.record(first);
    first.original.payload[0] = byte{8};
    require(history.find(1)->packet.payload[0] == byte{0}, "History must own its original payload.");
    history.record(event(2, 2));
    history.record(event(3, 2));
    require(!history.find(1) && history.find(2) && history.find(3), "Entry limit must evict the oldest packet.");
    history.record(event(4, 3));
    require(!history.find(2) && !history.find(3) && history.find(4), "Byte limit must evict until the packet fits.");
    history.record(event(5, 5));
    require(!history.find(5) && history.find(4), "Oversized packets must not evict useful history.");
    require(history.inspect(99) == "Packet is not retained in this session.", "Missing packets must be explicit.");
    PacketHistory disabled(0, 0);
    disabled.record(event(1, 0));
    require(!disabled.find(1), "Zero entry capacity must disable retention.");
    PacketHistory large;
    large.record(event(1, 65537));
    require(!large.find(1), "Large payloads must be skipped.");
    large.record(event(2, 300));
    require(large.inspect(2).find("full payload retained") != string::npos && large.find(2)->packet.payload.size() == 300, "Display truncation must not truncate replay data.");
    const auto filter = parse_console_command("history 2 c2s 0x34");
    require(filter && filter->filtered && filter->action == ConsoleAction::History, "Filtered history should parse.");
    require(large.list(*filter).find("2 c2s id=0x34") != string::npos, "Matching packet should appear.");
    const auto other = parse_console_command("history 2 s2c 0x34");
    require(large.list(*other).find("No retained packets match") != string::npos, "Direction filter must distinguish matching IDs.");
    for (const auto* text : {"history 2", "inspect 2 42", "replay 2 42"}) {
        require(parse_console_command(text).has_value(), "Valid history command should parse.");
    }
    for (const auto* text : {"history", "history 0", "history 2 c2s", "history 2 any 52", "history 2 c2s 52 extra", "inspect 2", "replay 2 0", "replay 2 -1", "replay 2 18446744073709551616", "inspect 2 1 extra"}) {
        require(!parse_console_command(text), "Invalid history command must be rejected.");
    }
    PacketHistory bounded(100, 1000);
    for (std::uint64_t sequence = 1; sequence <= 30; ++sequence) {
        bounded.record(event(sequence, 2));
    }
    const auto listing = bounded.list(ConsoleCommand{ConsoleAction::History});
    require(listing.find("30 c2s") != string::npos && listing.find("11 c2s") != string::npos && listing.find("10 c2s") == string::npos, "Listing must show only the newest 20 matches.");
    for (std::uint64_t sequence = 31; sequence <= 250; ++sequence) {
        bounded.record(event(sequence, 2));
    }
    require(bounded.find(11) && bounded.find(30) && !bounded.find(10), "Only displayed packets must survive live-history eviction.");
    require(bounded.inspect(11).find("Sequence 11") != string::npos, "Inspection must resolve a listed packet after eviction.");
    const auto replay_source = bounded.find(11);
    require(replay_source->context.direction == PacketDirection::ClientToServer && replay_source->packet.identifier == 0x34 && replay_source->packet.payload.size() == 2, "Replay lookup must preserve the selected packet and direction.");
    bounded.list(ConsoleCommand{ConsoleAction::History});
    require(!bounded.find(11) && !bounded.find(30) && bounded.find(250), "Refreshing history must release the previous selection.");
    PacketHistory byte_limited(10, 4);
    byte_limited.record(event(1, 4));
    byte_limited.list(ConsoleCommand{ConsoleAction::History});
    byte_limited.record(event(2, 4));
    require(byte_limited.find(1) && byte_limited.find(2), "Selection must also survive byte-budget eviction.");
    byte_limited.list(*other);
    require(!byte_limited.find(1), "An empty filtered result must release the previous selection.");
    PacketHistory separate_session;
    require(!separate_session.find(250), "Selections must remain scoped to their session.");
}
