#include "control/PacketDraftStore.hpp"
#include "control/PacketInspection.hpp"
#include "control/ConsoleCommand.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <stdexcept>

namespace {

using m1tmc::ConsoleAction;
using m1tmc::describe_packet;
using m1tmc::compare_packet_payloads;
using m1tmc::packet_name;
using m1tmc::ConsoleCommand;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::PacketDirection;
using m1tmc::PacketDraftStore;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryEntry;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::parse_console_command;
using m1tmc::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
using std::byte;
using std::runtime_error;
using std::string;
using std::uint64_t;
using std::vector;

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

PacketHistoryEntry slot(uint64_t sequence) {
    return {sequence, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{2}}}, false};
}

void test_draft_lifecycle() {
    PacketDraftStore drafts;
    auto source = slot(41);
    const auto created = drafts.create(source);
    require(created.has_value(), "A supported history packet should create a draft.");
    source.packet.payload[1] = byte{8};
    require(drafts.find(*created)->packet.payload[1] == byte{2}, "Draft must own its payload independently of the source.");
    require(drafts.edit(*created, {byte{0}, byte{5}}).has_value(), "A valid edit should succeed.");
    require(!drafts.edit(*created, {byte{0}, byte{9}}), "Invalid typed payload must be rejected.");
    const auto edited = drafts.find(*created);
    require(edited->packet.payload == vector<byte>{byte{0}, byte{5}}, "Rejected edit must preserve the previous payload.");
    require(edited->source_sequence == 41 && edited->context.direction == PacketDirection::ClientToServer && edited->packet.identifier == SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, "Editing must preserve origin, direction, context and ID.");
    auto outgoing = *drafts.find(*created);
    outgoing.packet.payload[1] = byte{0};
    require(drafts.find(*created)->packet.payload[1] == byte{5}, "Outgoing packet ownership must not mutate or consume the stored draft.");
    require(drafts.inspect(*created).find("0005") != string::npos, "Inspection must show the current edited payload.");
    require(drafts.compare(*created).find("offset 1: 02 -> 05") != string::npos, "Comparison must show the original byte and current edit.");
    require(drafts.reset(*created).has_value() && drafts.find(*created)->packet.payload[1] == byte{2}, "Reset must restore the original captured payload.");
    require(drafts.compare(*created).find("0 differing byte positions") != string::npos, "Reset comparison must show no differences.");
    require(drafts.erase(*created) && !drafts.find(*created) && !drafts.erase(*created), "Deleted drafts must be unavailable.");
    require(!drafts.edit(*created, {byte{0}, byte{1}}), "Deleted draft edits must fail.");
    const auto next = drafts.create(slot(42));
    require(next && *next > *created, "Deleted draft IDs must never be reused within a session.");
    PacketDraftStore second_session;
    const auto other = second_session.create(source);
    require(other && second_session.find(*other)->packet.payload[1] == byte{8} && drafts.find(*next)->packet.payload[1] == byte{2}, "Session stores must isolate their payloads.");
}

void test_history_independence() {
    PacketHistory history(1, 2);
    PlayPacketEvent event;
    event.sequence = 10;
    event.original.context = slot(10).context;
    event.original.identifier = SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
    event.original.payload = {byte{0}, byte{3}};
    history.record(event);
    history.list(ConsoleCommand{ConsoleAction::History});
    PacketDraftStore drafts;
    const auto created = drafts.create(*history.find(10));
    require(created.has_value(), "Selected history packet should create a draft.");
    event.sequence = 11;
    event.original.payload = {byte{0}, byte{7}};
    history.record(event);
    history.list(ConsoleCommand{ConsoleAction::History});
    require(!history.find(10), "Refreshed history must release the original selection.");
    const auto retained = drafts.find(*created);
    require(retained && retained->source_sequence == 10 && retained->packet.payload[1] == byte{3}, "Draft must survive eviction and selection replacement.");
    require(drafts.edit(*created, {byte{0}, byte{1}}).has_value(), "An independent draft should remain editable.");
    require(history.find(11)->packet.payload[1] == byte{7}, "Draft editing must not modify recorded history.");
}

void test_limits_and_validation() {
    PacketDraftStore drafts(2, 8);
    const auto first = drafts.create(slot(1));
    const auto second = drafts.create(slot(2));
    require(first && second && !drafts.create(slot(3)), "Count limit must reject new drafts without eviction.");
    require(drafts.find(*first) && drafts.find(*second), "Capacity rejection must preserve existing drafts.");
    drafts.erase(*first);
    require(drafts.create(slot(4)).has_value(), "Deletion must release count and byte capacity.");
    PacketDraftStore bytes(4, 8);
    auto opaque = slot(1);
    opaque.packet.identifier = 0x7FFF;
    const auto id = bytes.create(opaque);
    require(id && bytes.create(slot(2)), "Initial drafts should fit within the byte budget.");
    require(!bytes.edit(*id, vector<byte>(4)), "Growing an edit beyond the total byte budget must fail.");
    require(bytes.find(*id)->packet.payload.size() == 2, "Rejected growth must preserve storage and payload.");
    require(bytes.edit(*id, {}).has_value(), "An opaque packet may have an empty payload.");
    require(!bytes.create(slot(3)), "Shrinking must retain enough reserved space for reset.");
    require(bytes.reset(*id).has_value() && bytes.find(*id)->packet.payload.size() == 2, "Reset must succeed even when the reserved budget is full.");
    require(bytes.erase(2) && bytes.create(slot(3)), "Deleting a draft must release both original and editable storage.");
    require(!bytes.reset(999), "Reset of a missing draft must fail.");
    opaque.packet.payload.resize(65537);
    PacketDraftStore normal;
    require(!normal.create(opaque), "Per-draft payload limit must reject oversized source packets.");
    auto invalid = slot(9);
    invalid.packet.payload[1] = byte{9};
    require(!normal.create(invalid), "Malformed known history packets must not create sendable drafts.");
    invalid = slot(9);
    invalid.context.protocol_version = -1;
    require(!normal.create(invalid), "Unsupported protocol contexts must be rejected.");
    invalid = slot(9);
    invalid.context.state = ProtocolState::Login;
    require(!normal.create(invalid), "Drafts must require a Play context.");
}

void test_commands() {
    const auto create = parse_console_command("draft 2 123");
    require(create && create->action == ConsoleAction::DraftCreate && create->session == 2 && create->sequence == 123, "Draft creation must target a history sequence.");
    const auto edit = parse_console_command("edit-draft 2 7 0008");
    require(edit && edit->action == ConsoleAction::DraftEdit && edit->draft_id == 7 && edit->packet.payload == vector<byte>{byte{0}, byte{8}}, "Draft edit must preserve exact hex bytes.");
    require(parse_console_command("edit-draft 2 7 -")->packet.payload.empty(), "Dash must represent an empty edit.");
    for (const auto* text : {"drafts 2", "show-draft 2 7", "send-draft 2 7", "delete-draft 2 7", "compare-draft 2 7", "reset-draft 2 7"}) {
        require(parse_console_command(text).has_value(), "Valid draft command should parse.");
    }
    for (const auto* text : {"compare-draft 2", "reset-draft 2 0", "reset-draft 2 1 extra", "draft", "draft 2", "draft 0 1", "draft 2 0", "draft 2 -1", "draft 2 18446744073709551616", "draft 2 1 extra", "drafts 2 extra", "show-draft 2", "send-draft 2 1 extra", "delete-draft 2 0", "edit-draft 2 1", "edit-draft 2 1 0", "edit-draft 2 1 gg", "edit-draft 2 1 +0", "edit-draft 2 1 0000 extra"}) {
        require(!parse_console_command(text), string("Invalid command accepted: ") + text);
    }
}

void test_typed_edit_storage() {
    const auto command = m1tmc::parse_console_command("set-field 2 1 text=\"hello world\"");
    require(command && command->action == m1tmc::ConsoleAction::DraftEditField && command->session == 2 && command->draft_id == 1 && command->expression == "text=\"hello world\"", "Console field edits must preserve quoted values and spaces.");
    require(!m1tmc::parse_console_command("set-field 2 1 slot") && !m1tmc::parse_console_command("set-field 2 1 slotId="), "Incomplete field commands must be rejected.");
    PacketDraftStore drafts(2, 6);
    PacketHistoryEntry entry{1, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x2f, {byte{1}, byte{'a'}}}, false};
    const auto created = drafts.create(entry);
    require(created.has_value(), "String packet must create a bounded draft.");
    require(!drafts.edit_field(*created, "name=\"hello\""), "Typed edits must respect the draft storage budget.");
    require(drafts.find(*created)->packet.payload == entry.packet.payload, "Failed typed edits must be atomic.");
    require(drafts.edit_field(*created, "name=\"ab\"").has_value(), "Typed string growth within the budget must succeed.");
    require(drafts.find(*created)->original_payload == entry.packet.payload, "Typed edits must preserve the original for comparison and reset.");
    require(drafts.reset(*created).has_value() && drafts.find(*created)->packet.payload == entry.packet.payload, "Reset must restore the original after a typed edit.");
    require(!drafts.edit_field(99, "name=\"x\""), "Missing drafts must reject typed edits.");
}

void test_inspection_and_comparison() {
    const auto entry = slot(1);
    require(packet_name(entry.packet, entry.context) != "unknown", "Known packets must resolve their names.");
    require(describe_packet(entry.packet, entry.context).find("slot: 2") != string::npos, "Inspection must decode held slot fields.");
    auto clientbound = entry.context;
    clientbound.direction = PacketDirection::ServerToClient;
    require(describe_packet({m1tmc::v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, {byte{3}, byte{1}}}, clientbound).find("difficulty: 3, locked: true") != string::npos, "Inspection must decode difficulty and lock state.");
    require(describe_packet({m1tmc::v772::CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER, vector<byte>(8)}, clientbound).find("keep_alive_id: 0") != string::npos, "Inspection must decode keep-alive IDs.");
    require(describe_packet({entry.packet.identifier, {byte{0}}}, entry.context).find("malformed typed payload") != string::npos, "Malformed typed packets must retain a clear decode status.");
    const auto opaque = describe_packet({0x7FFF, {}}, entry.context);
    require(opaque.find("Name: unknown") != string::npos && opaque.find("Hex: -") != string::npos, "Unknown packets must remain inspectable.");
    const vector<byte> original{byte{1}, byte{2}};
    const vector<byte> longer{byte{1}, byte{4}, byte{3}};
    require(compare_packet_payloads(original, longer).find("offset 2: -- -> 03") != string::npos, "Comparison must identify added bytes.");
    require(compare_packet_payloads(longer, original).find("offset 2: 03 -> --") != string::npos, "Comparison must identify removed bytes.");
    const auto large = compare_packet_payloads(vector<byte>(100, byte{1}), vector<byte>(100, byte{2}));
    require(large.find("100 differing byte positions") != string::npos && large.find("offset 32:") == string::npos, "Diff output must be bounded while counting all differences.");
}

}

int main() {
    test_draft_lifecycle();
    test_history_independence();
    test_limits_and_validation();
    test_commands();
    test_inspection_and_comparison();
    test_typed_edit_storage();
}
