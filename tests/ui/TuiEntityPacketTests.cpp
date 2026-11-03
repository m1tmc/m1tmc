// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TerminalTestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/workspaces/TuiEntities.hpp"
#include "ui/workspaces/TuiRepeater.hpp"

#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;

using boost::asio::io_context;
using boost::asio::steady_timer;
using m1tmc::DraftCommand;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::DraftWorkspaceSnapshot;
using m1tmc::EntityHistoryEntry;
using m1tmc::EntityHistorySnapshot;
using m1tmc::EntityRecord;
using m1tmc::EntitySnapshot;
using m1tmc::EntityState;
using m1tmc::EntityWorkspaceAccess;
using m1tmc::PacketDirection;
using m1tmc::PacketDraftStore;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryEntry;
using m1tmc::PacketHistorySnapshot;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalUi;
using m1tmc::TuiEntities;
using m1tmc::TuiRepeater;
using m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using std::byte;
using std::cout;
using std::expected;
using std::int32_t;
using std::move;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::ranges::all_of;
using std::ranges::any_of;
using std::ranges::find;

bool contains(const vector<string>& screen, string_view text) {
    return any_of(screen, [&](const auto& line) { return line.contains(text); });
}

int32_t velocity_id() {
    const auto& names = CLIENTBOUND_PLAY_PACKET_NAMES;
    const auto found = find(names, "entity_velocity");

    require(found != names.end(), "Velocity fixture requires the protocol 772 packet registry.");

    return static_cast<int32_t>(found - names.begin());
}

struct Fixture {
    PacketHistory history{1, 65536};
    PacketDraftStore drafts;
    EntityRecord entity;
    EntityHistoryEntry event;
    optional<PacketHistoryEntry> override_packet;
    uint64_t last_session = 0;
    size_t packet_reads = 0;
    size_t send_commands = 0;
    bool active = true;

    Fixture() {
        entity.id = 42;
        entity.generation = 7;
        entity.world = 2;
        entity.state = EntityState::Spawned;
        entity.name = "Alice";
        entity.first_sequence = 8;
        entity.last_sequence = 900;
        event.id = entity.id;
        event.generation = entity.generation;
        event.world = entity.world;
        event.sequence = 900;
        event.direction = PacketDirection::ServerToClient;
        event.packet_id = velocity_id();
        event.packet_name = "entity_velocity";
        event.action = "reference";
        event.name = "Alice";
        event.detail = "entityId=42";
        record(900, {byte{42}, byte{0}, byte{100}, byte{255}, byte{56}, byte{1}, byte{44}});
    }

    void record(uint64_t sequence, vector<byte> payload) {
        PlayPacketEvent packet;
        packet.sequence = sequence;
        packet.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, event.direction};
        packet.original.identifier = event.packet_id;
        packet.original.payload = move(payload);
        history.record(packet);
    }

    EntityWorkspaceAccess access() {
        EntityWorkspaceAccess result;
        result.snapshot = [this](uint64_t number, auto, bool) {
            EntitySnapshot snapshot;
            snapshot.enabled = active;
            if (active) {
                auto record = entity;
                if (number == 2) {
                    record.name = "Bob";
                }
                snapshot.entries.push_back(move(record));
                snapshot.matches = 1;
            }
            return snapshot;
        };
        result.history = [this](uint64_t number, int32_t, uint64_t) {
            EntityHistorySnapshot snapshot;
            snapshot.enabled = active;
            if (active) {
                auto lifetime = entity;
                auto entry = event;
                if (number == 2) {
                    lifetime.name = "Bob";
                    entry.name = "Bob";
                }
                snapshot.lifetimes.push_back(move(lifetime));
                snapshot.entries.push_back(move(entry));
                snapshot.matching_lifetimes = 1;
                snapshot.matching_events = 1;
            }
            return snapshot;
        };
        result.packet = [this](uint64_t number, uint64_t sequence) -> expected<PacketHistoryEntry, string> {
            ++packet_reads;
            last_session = number;
            if (!active) {
                return unexpected("Session is no longer active.");
            }
            if (override_packet) {
                return *override_packet;
            }
            const auto packet = history.find(sequence);
            if (!packet) {
                return unexpected("Raw packet is no longer retained or was skipped. Entity timeline metadata remains available.");
            }
            return *packet;
        };
        return result;
    }

    DraftWorkspaceAccess draft_access() {
        DraftWorkspaceAccess result;
        result.snapshot = [this](uint64_t) {
            return DraftWorkspaceSnapshot{drafts.snapshot(), {}};
        };
        result.create = [this](uint64_t, const PacketHistoryEntry& packet) -> expected<uint64_t, string> {
            if (!active) {
                return unexpected("Session is no longer active.");
            }
            return drafts.create(packet);
        };
        result.change = [](uint64_t, const DraftCommand&) -> expected<void, string> {
            return unexpected("Unexpected draft change.");
        };
        result.send = [this](uint64_t, uint64_t) -> expected<uint64_t, string> {
            ++send_commands;
            return 100;
        };
        return result;
    }
};

void timeline(TuiEntities& browser) {
    browser.open(1);
    browser.key('\r');
}

void test_packet_and_byte_views() {
    Fixture fixture;
    TuiEntities browser(fixture.access());
    timeline(browser);
    browser.key('\r');
    auto screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains(screen, "Entities | original packet") && contains(screen, "entityId: 42"),
        "Opening a timeline event must use the ordinary decoded packet inspection.");
    require(contains(screen, "Hex: 2a0064ff38012c") && contains(screen, "Name at event: Alice"),
        "Packet details must retain exact original bytes and identity at observation time.");
    require(fixture.packet_reads == 1 && fixture.last_session == 1, "Raw lookup must target the selected session and sequence once.");

    browser.key('u');
    screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains(screen, "Bytes | Read-only snapshot |") && contains(screen, "entity event 900 original"),
        "Byte inspection must label the entity event and original payload.");

    browser.escape("\x1b[C");
    browser.key('t');

    require(contains(render_test_page(browser.render(40, 180), 180, 40), "Payload offset 1"), "Byte navigation must be routed to the read-only inspector.");
    const auto byte_page = browser.render(40, 180);
    m1tmc::TuiPageAreas byte_areas;
    m1tmc::render_tui_page(byte_page, 180, 40, &byte_areas);
    const auto ascii = byte_page.primary.lines.front().find(" |") + 2;
    require(browser.select_bytes(byte_page, byte_areas, byte_areas.primary.box.x_min + static_cast<int>(ascii) + 3, byte_areas.primary.box.y_min, false) &&
            contains(browser.render(40, 180).status, "Payload offset 3"),
        "Entity packet byte views must route ASCII clicks to the shared selection and field ownership.");


    browser.key('u');

    require(
        contains(render_test_page(browser.render(40, 180), 180, 40), "Entities | original packet"), "Leaving bytes must return to the pinned packet details.");

    browser.key('b');

    require(!contains(render_test_page(browser.render(40, 180), 180, 40), "Entities | original packet") && browser.selected_event()->sequence == 900,
        "Back must preserve the selected event in the timeline.");

    browser.key('u');

    require(contains(render_test_page(browser.render(40, 180), 180, 40), "Bytes | Read-only snapshot |"),
        "A timeline event must also open directly in the byte inspector.");
    require(fixture.send_commands == 0, "Inspecting an event must never send traffic.");
}

void test_eviction_and_owned_snapshots() {
    Fixture fixture;
    TuiEntities browser(fixture.access());
    timeline(browser);
    browser.key('\r');
    fixture.record(901, {byte{43}});

    require(!fixture.history.find(900), "The fixture must evict the raw packet while retaining entity metadata.");

    browser.refresh(1);
    auto packet = browser.packet_for_draft();

    require(packet && packet->packet.payload.front() == byte{42}, "An open packet snapshot must survive backend history eviction.");

    packet->packet.payload.front() = byte{1};

    require(
        browser.packet_for_draft()->packet.payload.front() == byte{42}, "Draft requests must return owning copies without changing the inspection snapshot.");
    require(fixture.packet_reads == 1, "Pinned raw bytes must not be re-read on every render or draft request.");

    browser.key('b');
    browser.key('\r');

    require(contains(render_test_page(browser.render(40, 180), 180, 40), "no longer retained"),
        "A fresh lookup after eviction must explain that only entity metadata remains.");
    require(!browser.packet_for_draft(), "Evicted bytes must never be reconstructed from the entity detail text.");
    require(browser.selected_event() && browser.selected_event()->name == "Alice", "Raw eviction must preserve the timeline event and its observed identity.");
}

void test_context_and_limits() {
    for (int kind = 0; kind < 6; ++kind) {
        Fixture fixture;
        fixture.override_packet = fixture.history.find(900);
        auto& packet = *fixture.override_packet;
        if (kind == 0) {
            ++packet.sequence;
        }
        if (kind == 1) {
            packet.injected = true;
        }
        if (kind == 2) {
            packet.context.direction = PacketDirection::ClientToServer;
        }
        if (kind == 3) {
            packet.context.state = ProtocolState::Login;
        }
        if (kind == 4) {
            packet.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;
        }
        if (kind == 5) {
            ++packet.packet.identifier;
        }
        TuiEntities browser(fixture.access());
        timeline(browser);

        require(!browser.packet_for_draft(), "Mismatched sequence, origin, direction, state, version or ID must reject packet lookup.");
        require(contains(render_test_page(browser.render(40, 180), 180, 40), "does not match"), "A context mismatch must have a visible explanation.");
    }
    Fixture fixture;
    fixture.override_packet = fixture.history.find(900);
    fixture.override_packet->packet.payload.resize(65536);
    TuiEntities browser(fixture.access());
    timeline(browser);

    require(browser.packet_for_draft()->packet.payload.size() == 65536, "A retained packet at the byte limit must remain available.");

    browser.close();
    fixture.override_packet->packet.payload.push_back(byte{0});
    timeline(browser);

    require(!browser.packet_for_draft() && contains(render_test_page(browser.render(40, 180), 180, 40), "64 KiB"),
        "Oversized callback results must be rejected before inspection or drafting.");

    auto access = fixture.access();
    access.packet = {};
    TuiEntities unavailable(access);
    timeline(unavailable);

    require(!unavailable.packet_for_draft() && contains(render_test_page(unavailable.render(40, 180), 180, 40), "lookup is unavailable"),
        "An absent lookup callback must not fabricate a raw packet.");
}

void test_partial_and_unknown_packets() {
    for (const bool unknown : {false, true}) {
        Fixture fixture;
        if (unknown) {
            fixture.event.packet_id = 1000000;
            fixture.event.packet_name = "unknown";
        } else {
            fixture.event.action = "partial_reference";
        }
        fixture.record(900, {byte{42}});
        TuiEntities browser(fixture.access());
        timeline(browser);
        browser.key('\r');
        const auto packet = browser.packet_for_draft();

        require(
            packet && packet->packet.payload == vector<byte>{byte{42}}, "Incomplete schemas and opaque packets must preserve only the actual captured bytes.");
        require(contains(render_test_page(browser.render(40, 180), 180, 40), "Hex: 2a"), "Unknown or partial event packets must still offer raw inspection.");
    }
}

void test_draft_and_session_boundaries() {
    Fixture fixture;
    TuiEntities browser(fixture.access());
    timeline(browser);
    const auto packet = browser.packet_for_draft();
    TuiRepeater repeater(fixture.draft_access());
    repeater.refresh(1);
    repeater.create(*packet);
    const auto drafts = fixture.drafts.snapshot();

    require(repeater.visible && drafts.size() == 1 && drafts.front().source_sequence == 900,
        "Creating a draft must open the existing repeater and preserve the event source.");
    require(
        drafts.front().packet.payload == packet->packet.payload && fixture.send_commands == 0, "Draft creation must preserve original bytes without sending.");

    browser.key('u');
    browser.refresh(2);

    require(!browser.selected_event() && browser.selected_entity()->name == "Bob",
        "Changing sessions must clear event selection and pinned raw data even while paused.");
    require(
        !contains(render_test_page(browser.render(40, 180), 180, 40), "Bytes | Read-only snapshot |"), "Session changes must close the old entity byte view.");

    browser.key('\r');

    require(browser.packet_for_draft() && fixture.last_session == 2, "Reused sequence numbers must be resolved in the newly selected session.");

    browser.refresh(nullopt);

    require(!browser.packet_for_draft() && !browser.selected_event(), "Session closure must release packet snapshots and prevent draft creation from them.");

    fixture.active = false;
    repeater.create(*packet);

    require(fixture.drafts.snapshot().size() == 1 && repeater.message == "Session is no longer active.",
        "Backend session checks must reject a draft if closure wins the UI race.");
}

void test_rendering_and_feedback() {
    Fixture fixture;
    fixture.event.name = "unsafe\x1b[2J\nname";
    TuiEntities browser(fixture.access());
    timeline(browser);
    browser.key('\r');
    for (const auto columns : {80U, 120U, 200U}) {
        auto screen = render_test_page(browser.render(40, columns), columns, 40);

        require(contains(screen, "unsafe?[2J?name"), "Identity strings must not inject terminal controls into packet inspection.");

        browser.key('u');
        browser.escape("\x1b[F");
        browser.escape("\x1b[C");
        browser.report("Draft workspace rejected the snapshot.");
        screen = render_test_page(browser.render(40, columns), columns, 40);

        require(contains(screen, "Draft workspace rejected"), "Draft failures must remain visible in the nested byte view.");

        for (const auto& line : screen) {
            require(screen_width(line) < columns && all_of(line, [](unsigned char value) { return value >= 32 && value != 127; }),
                "Packet and byte screens must remain printable and fit the terminal.");
        }
        browser.key('b');
    }

    require(render_test_page(browser.render(10, 60), 60, 10).size() == 1, "Small terminals must show a resize message in packet views.");
}

void run_terminal_fixture(bool disconnect) {
    Fixture fixture;
    io_context context;
    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}, {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    const m1tmc::test::TerminalRestoreCheck terminal;

    steady_timer closing(context);
    if (disconnect) {
        closing.expires_after(std::chrono::seconds(2));
        closing.async_wait([&](const auto& error) {
            if (!error) {
                sessions.clear();
                fixture.active = false;
            }
        });
    }
    {
        TerminalUi ui(context, [&] { return sessions; }, [](auto, const auto&) { return PacketHistorySnapshot{}; }, fixture.draft_access());
        ui.set_entity_workspace(fixture.access());
        ui.start();
        context.run();
    }
    terminal.verify();
    require(fixture.send_commands == 0, "Terminal inspection and draft creation must not issue a send.");

    cout << "Entity packet terminal restored.\n";
}

}

int main(int count, char** arguments) {
    if (count == 2) {
        run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect");
    } else {
        test_packet_and_byte_views();
        test_eviction_and_owned_snapshots();
        test_context_and_limits();
        test_partial_and_unknown_packets();
        test_draft_and_session_boundaries();
        test_rendering_and_feedback();
        cout << "Entity packet tests passed.\n";
    }
}
