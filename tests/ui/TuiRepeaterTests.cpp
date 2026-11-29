// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspaceTestSupport.hpp"
#include "ui/workspaces/TuiRepeater.hpp"
#include "ui/components/TuiByteInspector.hpp"

namespace m1tmc::test::tui {

using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;

using m1tmc::DraftCommand;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::PacketDirection;
using m1tmc::PacketHistoryEntry;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using std::byte;
using std::expected;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

void test_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);
    m1tmc::PacketHistoryEntry entry{
        7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(entry);

    require(repeater.visible && fixture.store.find(1).has_value(), "A pinned packet must create a draft without consulting live history.");

    repeater.key('e');
    repeater.key(21);

    for (auto c : string("0005")) {
        repeater.key(c);
    }

    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Editing must update the draft without sending.");

    repeater.key('e');
    repeater.key(21);

    for (auto c : string("0009")) {
        repeater.key(c);
    }

    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Invalid known payloads must preserve the valid draft.");
    require(repeater.message.find("validation") != string::npos, "Validation errors must be visible.");

    repeater.key('s');
    repeater.key(27);
    repeater.key('\r');

    require(fixture.sent == 0, "Cancelling send must not send a packet.");

    repeater.key(27);

    repeater.key('s');
    repeater.paste_character('\r');

    require(fixture.sent == 0, "Pasted input must not confirm a send.");

    repeater.key('\r');
    repeater.key('\r');

    require(fixture.sent == 1, "A confirmation must send exactly once.");

    repeater.key(27);

    repeater.key('c');

    auto screen = render_test_page(repeater.render(24, 100), 100, 24);
    string rendered;

    for (const auto& line : screen) {
        rendered += line + '\n';
    }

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

    require(!repeater.input_active(), "Session changes must cancel pending edits.");

    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{0}, "Enter after a session change must not apply the cancelled payload.");

    repeater.key(27);

    repeater.key('s');
    repeater.refresh(std::nullopt);
    repeater.key('\r');

    require(fixture.sent == 1, "Session closure must cancel pending sends.");

    repeater.refresh(1);
    repeater.key('x');

    require(!fixture.store.find(1) && fixture.sent == 1, "Deleting a draft must not send.");
    require(m1tmc::parse_draft_hex("-")->empty(), "Empty payload syntax should work.");
    require(
        !m1tmc::parse_draft_hex("0") &&
        !m1tmc::parse_draft_hex("zz") &&
        !m1tmc::parse_draft_hex(string(131074, '0')),
        "Invalid and oversized hex must be rejected."
    );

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

void test_repeater_send_feedback() {
    DraftFixture fixture;
    auto access = fixture.access();
    const auto send = access.send;
    access.send = [&](uint64_t session, uint64_t id) {
        const auto result = send(session, id);
        fixture.sends.back().written.reset();

        return result;
    };
    m1tmc::TuiRepeater repeater(access);

    repeater.refresh(1);
    repeater.create({7, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});
    repeater.key('s');

    require(fixture.sent == 0, "Requesting a send must still require confirmation.");

    repeater.key('\r');

    auto page = repeater.render(24, 120);

    require(page.message.empty() && contains_line(page.status, "Last send #101: queued"), "A queued send must have one authoritative progress display.");

    PlayPacketEvent delivered;
    delivered.delivery = m1tmc::PlayPacketDelivery{101, true, {}};
    m1tmc::track_draft_send(fixture.sends, delivered);
    repeater.refresh(1);
    page = repeater.render(24, 120);

    require(
        page.message.empty() &&
        contains_line(page.status, "written to socket") &&
        !contains_line(page.status, "queued"),
        "Socket completion must replace queued feedback without implying Minecraft acceptance."
    );

    repeater.key('s');
    repeater.key('\r');
    page = repeater.render(24, 120);

    require(contains_line(page.status, "Last send #102: queued") && !contains_line(page.status, "written to socket"), "The newest send must supersede a prior socket write.");

    delivered.delivery = m1tmc::PlayPacketDelivery{102, false, "Operation cancelled"};
    m1tmc::track_draft_send(fixture.sends, delivered);
    repeater.refresh(1);
    page = repeater.render(24, 120);

    require(
        page.message.empty() &&
        contains_line(page.status, "failed: Operation cancelled") &&
        page.status_tones.back() == m1tmc::TuiTone::Error,
        "A failed or cancelled write must replace queued feedback and remain visibly unsuccessful."
    );
}

void test_repeater_availability_and_neighbor() {
    DraftFixture fixture;
    bool corrupt = false;
    auto access = fixture.access();
    const auto snapshot = access.snapshot;
    access.snapshot = [&](uint64_t session) {
        auto result = snapshot(session);

        if (corrupt && !result.drafts.empty()) {
            result.drafts.front().packet.payload = {byte{0}};
        }

        return result;
    };
    m1tmc::TuiRepeater repeater(access);

    repeater.refresh(1);

    const PacketHistoryEntry source{7, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(source);
    repeater.key('s');
    repeater.refresh(1, false);

    require(!repeater.input_active(), "Losing readiness must cancel a pending send review.");

    repeater.key('s');
    repeater.key('\r');

    require(fixture.sent == 0 && contains_line(repeater.render(30, 120).status, "Send unavailable"), "Unavailable send controls and shortcuts must never transmit.");

    repeater.key(27);
    repeater.refresh(1, true);
    corrupt = true;
    repeater.refresh(1, true);

    const auto invalid = repeater.render(30, 120);

    require(contains_line(invalid.status, "failed validation") && contains_line(invalid.status, "Send unavailable"), "Malformed drafts must reuse engine validation and explain why sending is unavailable.");

    repeater.key('s');

    require(!repeater.input_active() && fixture.sent == 0, "Invalid draft review must not proceed to a send confirmation.");

    corrupt = false;
    repeater.refresh(1, true);
    repeater.create(source);
    repeater.create(source);
    repeater.key('x');

    require(repeater.inspection_draft()->id == 2, "Deleting the final draft must select its nearest neighbor rather than jump to the first draft.");

    const auto page = repeater.render(30, 120);

    require(contains_line(page.status, "Draft #2 | Session #1 | Unchanged") && page.primary_columns < 120 / 2, "The selected draft must show its identity and local state while leaving room for editing details.");
}

void test_repeater_reviewed_payload_guards() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});
    repeater.key('s');

    require(fixture.store.edit(1, {byte{0}, byte{5}}).has_value(), "External edit fixture must be valid.");

    repeater.key('\r');

    require(
        fixture.sent == 0 &&
        !repeater.input_active() &&
        repeater.message.contains("Draft changed"),
        "A changed payload must invalidate its pending send confirmation before the backend is called."
    );

    repeater.key('e');
    repeater.key(21);

    for (const auto value : string("0003")) {
        repeater.paste_character(value);
    }
    require(fixture.store.edit(1, {byte{0}, byte{2}}).has_value(), "A second external edit fixture must be valid.");

    repeater.key('\r');

    require(
        fixture.store.find(1)->packet.payload[1] == byte{2} &&
        fixture.sent == 0 &&
        repeater.input_active(),
        "A stale hex editor must not overwrite a newer draft value or send traffic."
    );

    repeater.key(27);
}

void test_typed_repeater_edit() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});

    auto type = [&](string_view expression) {
        repeater.key(27);
        repeater.key('E');

        require(contains_line(render_test_page(repeater.render(24, 100), 100, 24), "slotId ="), "Typed editing must offer decoded fields without a manual path.");

        repeater.key('\r');
        repeater.key(21);

        m1tmc::test::type_keys(repeater, expression);

        repeater.key('\r');
    };
    type("5");

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Typed field editing must save locally without sending.");

    type("9");

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Typed field editing must retain existing packet validation and roll back invalid values.");

    repeater.key(27);
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);

    for (unsigned char c : string("2")) {
        repeater.paste_character(c);
    }

    repeater.paste_character('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Pasted newlines must not save typed edits.");

    repeater.key(27);
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Escape must cancel typed edits.");

    repeater.key(27);
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);

    for (unsigned char c : string("1")) {
        repeater.key(c);
    }

    repeater.refresh(2);
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Session switches must cancel typed edits.");

    repeater.refresh(1);
    repeater.create({8, {47, ProtocolState::Play, PacketDirection::ClientToServer}, {1, {byte{0}}}, false});
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);

    m1tmc::test::type_keys(repeater, string("hello"));

    repeater.key('\r');

    require(fixture.store.find(2)->packet.payload == vector<byte>{byte{5}, byte{'h'}, byte{'e'}, byte{'l'}, byte{'l'}, byte{'o'}} && fixture.sent == 0, "The field picker must encode plain string input without JSON quotes or sending.");
}

void test_rejected_unchanged_edits() {
    DraftFixture fixture;
    DraftWorkspaceAccess access = fixture.access();
    access.change = [](uint64_t, const DraftCommand&) -> expected<void, string> {
        return unexpected("Fixture rejected the edit.");
    };

    m1tmc::TuiRepeater repeater(access);

    repeater.refresh(1);

    const PacketHistoryEntry original{
        7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(original);
    repeater.key('J');
    repeater.key(19);

    require(repeater.input_active(), "A rejected unchanged document must keep its editor open.");
    require(contains_line(render_test_page(repeater.render(24, 120), 120, 24), "Fixture rejected the edit."), "A document rejection must display the backend error.");
    require(fixture.store.find(1)->packet.payload == original.packet.payload && fixture.sent == 0, "Rejected documents must preserve the draft and send nothing.");

    repeater.key(27);

    m1tmc::TuiByteInspector inspector;

    require(inspector.open_draft(1, *fixture.store.find(1), access), "The draft byte view must open.");

    inspector.field_mode = false;
    inspector.key('E');
    inspector.key('\r');

    require(inspector.input_active(), "A rejected unchanged byte edit must keep its editor open.");
    require(contains_line(render_test_page(inspector.render(24, 120), 120, 24), "Fixture rejected the edit."), "Byte editing must display a backend rejection instead of reporting a save.");
    require(fixture.store.find(1)->packet.payload == original.packet.payload && fixture.sent == 0, "Rejected byte edits must preserve the draft and send nothing.");
}

}
