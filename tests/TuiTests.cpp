#include "ui/TerminalUi.hpp"
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>

#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace {

using m1tmc::PacketDirection;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryFilter;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalUi;
using m1tmc::TuiModel;
using m1tmc::terminal_text;
using std::byte;
using std::string;
using std::string_view;
using std::vector;

void require(bool condition, string_view message) {
    if (!condition) throw std::runtime_error(string(message));
}

PlayPacketEvent packet(std::uint64_t sequence, PacketDirection direction, std::int32_t identifier, std::size_t bytes = 2) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.original.context = {772, ProtocolState::Play, direction};
    event.original.identifier = identifier;
    event.original.payload.assign(bytes, byte{0});
    return event;
}

void test_history_snapshots() {
    PacketHistory history(1000, 16 * 1024 * 1024);
    for (std::uint64_t sequence = 1; sequence <= 150; ++sequence) history.record(packet(sequence, PacketDirection::ClientToServer, 0x34));
    auto frozen = history.snapshot({});
    require(frozen.entries.size() == 100 && frozen.entries.front().sequence == 150 && frozen.entries.back().sequence == 51, "Snapshot must keep at most 100 newest matching packets.");
    history.record(packet(151, PacketDirection::ServerToClient, 0x0a));
    require(frozen.entries.front().sequence == 150, "Frozen snapshot must not change with new traffic.");
    frozen.entries.front().packet.payload[0] = byte{5};
    require(history.find(150)->packet.payload[0] == byte{0}, "Snapshots must own their payloads.");
    require(history.snapshot({PacketDirection::ServerToClient, {}}).entries.size() == 1, "Direction-only filtering should work.");
    require(history.snapshot({{}, 0x0a}).entries.size() == 1, "ID-only filtering should work.");
    require(history.snapshot({PacketDirection::ClientToServer, 0x0a}).entries.empty(), "Direction and ID filters must combine with AND.");
    PacketHistory large;
    for (std::uint64_t sequence = 1; sequence <= 25; ++sequence) large.record(packet(sequence, PacketDirection::ClientToServer, 99, 65536));
    require(large.snapshot({}).entries.size() == 16, "Snapshots must retain at most 1 MiB of payloads.");
    PacketHistory evicting(1, 2);
    evicting.record(packet(1, PacketDirection::ClientToServer, 0x34));
    const auto stable = evicting.snapshot({});
    evicting.record(packet(2, PacketDirection::ClientToServer, 0x34));
    evicting.record(packet(3, PacketDirection::ClientToServer, 0x34, 65537));
    require(stable.entries.front().sequence == 1, "Eviction must not invalidate a displayed snapshot.");
    const auto stats = evicting.snapshot({});
    require(stats.retained == 1 && stats.retained_bytes == 2 && stats.evicted == 1 && stats.skipped == 1, "Snapshots must expose retention and loss statistics.");
}

void test_model() {
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    history.record(packet(2, PacketDirection::ClientToServer, 0x34));
    auto read = [&history](auto, const auto& filter) { return history.snapshot(filter); };
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, 772, true, true}, {2, ProtocolState::Login, 772, false, false}};
    TuiModel model;
    model.refresh(sessions, read);
    require(model.session == 2 && model.history.entries.front().sequence == 2, "Initial selection should follow the newest active session.");
    model.move_selection(1);
    history.record(packet(3, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);
    require(model.paused && model.history.entries[model.selected].sequence == 1, "Navigation must freeze the view while traffic continues.");
    model.move_selection(9999);
    require(model.selected == 1, "Selection must stop at the last displayed row.");
    model.move_selection(-9999);
    require(model.selected == 0, "Selection must stop at the first displayed row.");
    model.toggle_pause();
    model.refresh(sessions, read);
    require(!model.paused && model.history.entries.front().sequence == 3, "Resuming should follow the latest packet.");
    require(model.set_packet_filter("0x34") && model.filter.identifier == 52, "Hex packet filters should work.");
    require(!model.set_packet_filter("0x") && model.filter.identifier == 52, "Invalid filters must preserve the current filter.");
    require(!model.set_packet_filter("-1") && !model.set_packet_filter("2147483648"), "Invalid packet ID ranges must be rejected.");
    model.cycle_direction();
    require(model.filter.direction == PacketDirection::ClientToServer, "Direction cycle should start with c2s.");
    model.cycle_direction();
    require(model.filter.direction == PacketDirection::ServerToClient, "Direction cycle should include s2c.");
    model.cycle_direction();
    require(!model.filter.direction, "Direction cycle should return to both.");
    require(model.set_packet_filter("all") && !model.filter.identifier, "All must clear the ID filter.");
    model.next_session();
    require(model.session == 1 && !model.paused && model.history.entries.empty(), "Changing sessions must discard the old view.");
    model.refresh(sessions, read);
    model.toggle_pause();
    model.refresh({sessions.back()}, read);
    require(model.session == 2 && !model.paused, "Closing the selected session must clear its paused view.");
    model.refresh({}, read);
    require(!model.session && model.history.entries.empty(), "All session data must be released on closure.");
    require(terminal_text("ok\x1b[2J\n\r\t", 64) == "ok?[2J???", "Terminal controls from displayed data must be neutralized.");
    require(terminal_text("abcdef", 3) == "abc", "Displayed text must respect its width limit.");
    model.refresh(sessions, read);
    const auto screen = model.render(80, 24, {"remote\x1b[31m"});
    require(screen.size() == 24, "Screen must fit minimum terminal height.");
    string all;
    for (const auto& line : screen) {
        require(line.size() <= 79 && line.find('\x1b') == string::npos, "Screen content must stay bounded and contain no escape sequences.");
        all += line + '\n';
    }
    require(all.find("slot: 0") != string::npos && all.find("held_item_slot") != string::npos, "Inspection should include typed fields and packet names.");
    require(model.render(40, 10, {}).front().find("80 columns") != string::npos, "Small terminals must get a resize message.");
}

struct DraftFixture {
    m1tmc::PacketDraftStore store;
    std::deque<m1tmc::DraftSendStatus> sends;
    unsigned int sent = 0;
    std::uint64_t sequence = 100;

    m1tmc::DraftWorkspaceAccess access() {
        return {
            [this](auto) { return m1tmc::DraftWorkspaceSnapshot{store.snapshot(), sends}; },
            [this](auto, const auto& entry) { return store.create(entry); },
            [this](auto, const m1tmc::DraftCommand& command) -> string {
                if (command.action == m1tmc::DraftAction::Delete) return store.erase(command.id) ? "Draft deleted." : "Missing draft.";
                if (command.action == m1tmc::DraftAction::Edit || command.action == m1tmc::DraftAction::Reset) {
                    const auto changed = command.action == m1tmc::DraftAction::Edit ? store.edit(command.id, command.payload) : store.reset(command.id);
                    return changed ? "Draft updated. Nothing sent." : changed.error();
                }
                ++sent;
                auto queued = packet(++sequence, PacketDirection::ClientToServer, 0x34);
                queued.injected = true;
                queued.draft_id = command.id;
                m1tmc::track_draft_send(sends, queued);
                PlayPacketEvent delivered;
                delivered.delivery = m1tmc::PlayPacketDelivery{sequence, true, {}};
                m1tmc::track_draft_send(sends, delivered);
                return "Send " + std::to_string(sequence) + " queued. Minecraft acceptance is not confirmed.";
            }
        };
    }
};

void test_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    m1tmc::PacketHistoryEntry entry{7, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(entry);
    require(repeater.visible && fixture.store.find(1).has_value(), "A pinned packet must create a draft without consulting live history.");
    repeater.key('e');
    repeater.key(21);
    for (auto c : string("0005")) repeater.key(c);
    repeater.key('\r');
    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Editing must update the draft without sending.");
    repeater.key('e');
    repeater.key(21);
    for (auto c : string("0009")) repeater.key(c);
    repeater.key('\r');
    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Invalid known payloads must preserve the valid draft.");
    require(repeater.message.find("validation") != string::npos, "Validation errors must be visible.");
    repeater.key('s');
    repeater.key(27);
    repeater.key('\r');
    require(fixture.sent == 0, "Cancelling send must not send a packet.");
    repeater.key('s');
    repeater.paste_character('\r');
    require(fixture.sent == 0, "Pasted input must not confirm a send.");
    repeater.key('\r');
    repeater.key('\r');
    require(fixture.sent == 1, "A confirmation must send exactly once.");
    repeater.key('c');
    auto screen = repeater.render(vector<string>(24), 100);
    string rendered;
    for (const auto& line : screen) rendered += line + '\n';
    require(rendered.find("written to socket") != string::npos && rendered.find("Original:") != string::npos, "Repeater must show comparison and correlated delivery status.");
    repeater.key('r');
    require(fixture.store.find(1)->packet.payload[1] == byte{0} && fixture.sent == 1, "Reset must restore the original without sending.");
    repeater.key('e');
    repeater.key(21);
    repeater.paste_character('0');
    repeater.paste_character('0');
    repeater.paste_character('0');
    repeater.paste_character('5');
    repeater.paste_character('\n');
    require(fixture.store.find(1)->packet.payload[1] == byte{0}, "Pasting must not save an edit.");
    repeater.refresh(2);
    repeater.key('\r');
    require(!repeater.input_active() && fixture.store.find(1)->packet.payload[1] == byte{0}, "Session changes must cancel pending edits.");
    repeater.key('s');
    repeater.refresh(std::nullopt);
    repeater.key('\r');
    require(fixture.sent == 1, "Session closure must cancel pending sends.");
    repeater.refresh(1);
    repeater.key('x');
    require(!fixture.store.find(1) && fixture.sent == 1, "Deleting a draft must not send.");
    require(m1tmc::parse_draft_hex("-")->empty(), "Empty payload syntax should work.");
    require(!m1tmc::parse_draft_hex("0") && !m1tmc::parse_draft_hex("zz") && !m1tmc::parse_draft_hex(string(131074, '0')), "Invalid and oversized hex must be rejected.");
    std::deque<m1tmc::DraftSendStatus> statuses;
    for (std::uint64_t seq = 1; seq <= 65; ++seq) {
        auto event = packet(seq, PacketDirection::ClientToServer, 0x34);
        event.injected = true;
        event.draft_id = 1;
        m1tmc::track_draft_send(statuses, event);
    }
    require(statuses.size() == 64 && statuses.front().sequence == 2, "Delivery tracking must stay bounded.");
    PlayPacketEvent delivery;
    delivery.delivery = m1tmc::PlayPacketDelivery{64, false, "Disconnected"};
    m1tmc::track_draft_send(statuses, delivery);
    require(statuses[62].written == false && !statuses.back().written.has_value(), "Out-of-order completion must update only its own send.");
    delivery.delivery->send_sequence = 1;
    m1tmc::track_draft_send(statuses, delivery);
    require(!statuses.back().written.has_value(), "An evicted completion must not update another send.");
}

void run_terminal_fixture(bool disconnect) {
    boost::asio::io_context context;
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    history.record(packet(2, PacketDirection::ServerToClient, 0x0a));
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, 772, true, true}, {2, ProtocolState::Play, 772, true, true}};
    const int input_flags = fcntl(STDIN_FILENO, F_GETFL);
    const int output_flags = fcntl(STDOUT_FILENO, F_GETFL);
    boost::asio::signal_set signals(context, SIGINT, SIGTERM);
    signals.async_wait([&context](const auto& error, int) { if (!error) context.stop(); });
    boost::asio::steady_timer closing(context);
    if (disconnect) {
        closing.expires_after(std::chrono::seconds(1));
        closing.async_wait([&sessions](const auto& error) { if (!error) sessions.clear(); });
    }
    {
        DraftFixture drafts;
        TerminalUi ui(context, [&sessions] { return sessions; }, [&history](auto, const auto& filter) { return history.snapshot(filter); }, drafts.access());
        std::cout << "Remote log: \x1b[31m control sequence\n";
        ui.start();
        context.run();
    }
    require(fcntl(STDIN_FILENO, F_GETFL) == input_flags && fcntl(STDOUT_FILENO, F_GETFL) == output_flags, "Terminal descriptor flags must be restored.");
    std::cout << "Terminal restored.\n";
}

}

int main(int count, char** arguments) {
    if (count == 2) run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect");
    else {
        test_history_snapshots();
        test_model();
        test_repeater();
    }
}
