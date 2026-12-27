// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/PacketHistory.hpp"
#include "ui/TerminalTestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspace.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/workspaces/TuiEntities.hpp"

#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <csignal>
#include <fstream>
#include <iostream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::type_keys;
using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;

using m1tmc::EntityState;
using m1tmc::EntityTracker;
using m1tmc::EntityWorkspaceAccess;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalUi;
using m1tmc::TuiEntities;
using std::byte;
using std::int32_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

void varint(vector<byte>& output, int32_t value) {
    const auto encoded = m1tmc::encode_varint(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

PlayPacketEvent packet(uint64_t sequence, string_view name, vector<byte> payload) {
    const auto& names = m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
    const auto found = std::ranges::find(names, name);

    require(found != names.end(), "Fixture packet must exist in protocol 772.");

    PlayPacketEvent event;
    event.sequence = sequence;
    event.elapsed_us = static_cast<std::int64_t>(sequence) * 1000000;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
    event.original.identifier = static_cast<int32_t>(found - names.begin());
    event.original.payload = std::move(payload);

    return event;
}

PlayPacketEvent spawn(uint64_t sequence, int32_t id, unsigned char uuid, int32_t type = 3) {
    vector<byte> bytes;
    varint(bytes, id);
    bytes.insert(bytes.end(), 15, byte{0});
    bytes.push_back(static_cast<byte>(uuid));
    varint(bytes, type);
    bytes.insert(bytes.end(), 34, byte{0});

    return packet(sequence, "spawn_entity", std::move(bytes));
}

PlayPacketEvent profile(uint64_t sequence, unsigned char uuid, string_view name) {
    vector<byte> bytes{byte{1}, byte{1}};
    bytes.insert(bytes.end(), 15, byte{0});
    bytes.push_back(static_cast<byte>(uuid));
    varint(bytes, static_cast<int32_t>(name.size()));

    for (const unsigned char character : name) {
        bytes.push_back(static_cast<byte>(character));
    }

    bytes.push_back(byte{0});

    return packet(sequence, "player_info", std::move(bytes));
}

struct EntityBrowserFixture {
    EntityTracker first;
    EntityTracker second;
    std::size_t reads = 0;
    string last_filter;
    bool last_include_closed = false;

    EntityBrowserFixture() {
        first.record(profile(1, 1, "Alice"));
        first.record(spawn(2, 42, 1));
        first.record(packet(3, "entity_destroy", {byte{1}, byte{42}}));
        first.record(profile(4, 2, "Bob"));
        first.record(spawn(5, 42, 2));
        second.record(profile(1, 3, "OtherSession"));
        second.record(spawn(2, 42, 3));
    }

    EntityWorkspaceAccess access() {
        EntityWorkspaceAccess result;
        result.snapshot = [this](uint64_t session, string_view filter, bool closed) {
            ++reads;
            last_filter = filter;
            last_include_closed = closed;

            return (session == 1 ? first : second).snapshot(filter, closed);
        };
        result.history = [this](uint64_t session, int32_t id, uint64_t generation) {
            ++reads;

            return (session == 1 ? first : second).history(id, generation);
        };

        return result;
    }
};

void add_observed_state(EntityBrowserFixture& fixture) {
    fixture.first.record(spawn(10, 99, 9, 145));
    fixture.first.record(packet(11, "entity_metadata", {byte{99}, byte{9}, byte{3}, byte{0x41}, byte{0x8c}, byte{0}, byte{0}, byte{255}}));
    fixture.first.record(packet(12, "entity_equipment", {byte{99}, byte{5}, byte{1}, byte{0x9d}, byte{7}, byte{0}, byte{0}}));
    fixture.first.record(packet(13, "entity_effect", {byte{99}, byte{0}, byte{1}, byte{0xc8}, byte{1}, byte{3}}));
}

void test_sorting_and_overview() {
    EntityBrowserFixture fixture;
    fixture.first.record(spawn(10, 99, 9, 145));

    auto access = fixture.access();
    const auto read = access.snapshot;
    bool stale = false;
    bool wrong_world = false;
    bool tied = false;
    access.snapshot = [&](uint64_t session, string_view filter, bool closed) {
        auto result = read(session, filter, closed);
        result.session = "observed-session";
        result.dimension = "minecraft:overworld";
        result.world_sequence = 1;
        m1tmc::EntityRecord player;
        player.local_player = true;
        player.state = m1tmc::EntityState::Spawned;
        player.protocol = 772;
        player.world = 1;
        player.position = m1tmc::EntityPosition{};
        result.local_player = player;

        for (auto& entity : result.entries) {
            entity.world = wrong_world ? 2 : 1;
            entity.position->x = !tied && entity.id == 99 ? 3 : 12;
            entity.position_issue = stale && entity.id == 99 ? "observation gap" : "";
        }

        return result;
    };
    TuiEntities browser(access);

    browser.open(1);

    require(browser.render(40, 160).primary.lines.front().starts_with("99"), "Initial sorting must put the nearest known entity first.");

    const auto generation = browser.selected_entity()->generation;
    browser.key('d');

    auto page = browser.render(40, 160);

    require(page.primary.lines.front().starts_with("99") && contains_line(page.secondary.lines, "Distance: 3.0 blocks"), "Distance must use the independent local-player snapshot and default to nearest first.");
    require(browser.selected_entity()->generation == generation, "Sorting must preserve the selected lifetime.");

    browser.key('v');

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Reversing distance must put the farthest known position first.");

    browser.key('t');

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Name sorting must be alphabetical.");

    browser.key('i');

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "ID sorting must compare numeric IDs.");

    browser.key('v');

    require(browser.render(40, 160).primary.lines.front().starts_with("99"), "ID sorting must support reverse order.");

    browser.key('/');
    browser.key(21);

    m1tmc::test::type_keys(browser, string("type:zombie\n"));
    require(browser.selected_entity()->generation == generation, "A matching filter must retain the lifetime selection.");
    require(!contains_line(browser.render(40, 160).secondary.lines, "Position source:"), "Overview must keep provenance behind technical disclosure.");

    stale = true;
    browser.refresh(1);

    require(contains_line(browser.render(40, 160).secondary.lines, "Distance: 3.0 blocks"), "Paused distances must retain their observed reference frame.");

    browser.key(' ');
    browser.refresh(1);

    require(contains_line(browser.render(40, 160).secondary.lines, "Distance: unavailable"), "A position gap must invalidate distance.");

    browser.key('x');
    browser.key('d');

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Unavailable distances must sort after valid distances.");

    browser.key('v');

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Unavailable distances must stay last when reversed.");

    stale = false;
    wrong_world = true;
    browser.key(' ');
    browser.refresh(1);

    require(contains_line(browser.render(40, 160).secondary.lines, "Distance: unavailable"), "World mismatch must invalidate distance.");

    wrong_world = false;
    tied = true;
    browser.refresh(1);

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Equal distances must use a deterministic ID tie-break.");

    browser.key('v');

    require(browser.render(40, 160).primary.lines.front().starts_with("42") && browser.selected_entity()->generation == generation, "Reversing tied distances must preserve tie order and lifetime selection.");
}

void test_live_selection() {
    EntityBrowserFixture fixture;
    auto access = fixture.access();
    const auto read = access.snapshot;
    bool moved = false;
    access.snapshot = [&](uint64_t number, string_view filter, bool closed) {
        auto result = read(number, filter, closed);
        result.session = "live-selection";
        result.dimension = "minecraft:overworld";
        result.world_sequence = 1;
        m1tmc::EntityRecord player;
        player.local_player = true;
        player.state = EntityState::Spawned;
        player.protocol = 772;
        player.world = 1;
        player.position = m1tmc::EntityPosition{};
        result.local_player = player;

        for (auto& entity : result.entries) {
            entity.world = 1;
            entity.position->x = entity.id == 42 ? (moved ? 30 : 2) : 10;
        }

        return result;
    };
    TuiEntities browser(access);

    browser.open(1);

    require(browser.selected_entity()->id == 42, "Distance sorting must initially select the nearest entity.");

    browser.navigate(0);

    const auto lifetime = browser.selected_entity()->generation;
    const auto reads = fixture.reads;
    fixture.first.record(spawn(6, 99, 9));
    moved = true;
    browser.refresh(1);

    auto page = browser.render(40, 160);

    require(
        fixture.reads > reads &&
        !page.primary.paused &&
        page.title.contains("live") &&
        page.primary.lines.front().starts_with("99") &&
        browser.selected_entity()->generation == lifetime &&
        page.primary.selected == 1,
        "Selection must remain live and follow the same lifetime when distances reorder the list."
    );

    browser.navigate(-1);

    const auto next_lifetime = browser.selected_entity()->generation;
    fixture.first.record(profile(7, 9, "Nearby"));
    browser.refresh(1);

    require(
        browser.selected_entity()->generation == next_lifetime &&
        browser.selected_entity()->name == "Nearby" &&
        !browser.render(40, 160).primary.paused,
        "Keyboard selection must keep receiving identity updates."
    );

    browser.key(' ');

    require(browser.render(40, 160).primary.paused, "Explicit Pause must accent the entity snapshot.");

    browser.key(' ');

    require(!browser.render(40, 160).primary.paused, "Resume must restore the normal entity pane.");

    browser.key('t');
    browser.refresh(1);

    require(browser.render(40, 160).primary.lines.front().starts_with("42"), "Live refresh must retain deliberate name sorting.");
}

void test_local_aliases() {
    const auto directory = m1tmc::test::temporary_directory("m1t-alias-");

    const auto file = directory / "aliases.json";
    EntityBrowserFixture fixture;
    std::optional<m1tmc::EntityAliasServer> server = m1tmc::EntityAliasServer{"example.org", 25565};

    auto access = fixture.access();
    access.server = [&](uint64_t) {
        return server;
    };
    access.aliases_file = file;
    access.named_snapshot = [&](uint64_t number, string_view filter, bool closed, std::span<const string> named) {
        return (number == 1 ? fixture.first : fixture.second).snapshot(filter, closed, 50, named);
    };
    TuiEntities browser(access);

    browser.open(1);
    browser.key('r');

    require(browser.input_active(), "An observed UUID and server must enable local rename.");

    type_keys(browser, "Home trader\n");

    require(
        !browser.input_active() &&
        contains_line(browser.render(40, 160).primary.lines, "Home trader [local]") &&
        browser.selected_entity()->name == "Bob",
        "Saving must add a distinct local label without changing the observed name."
    );

    browser.key('/');
    type_keys(browser, "hOmE tRaDeR\n");

    require(browser.selected_entity() && browser.selected_entity()->name == "Bob", "Alias searches must match the visible local label without replacing observed names.");

    browser.key('x');
    browser.key('/');
    type_keys(browser, "name:home trader\n");

    require(browser.selected_entity() && browser.selected_entity()->name == "Bob", "Name searches must also match saved aliases.");

    browser.key('x');
    browser.key('m');

    require(contains_line(browser.render(40, 160).secondary.lines, "Alias scope: example.org:25565 + observed UUID"), "Alias details must disclose the exact upstream scope.");

    browser.key('r');
    browser.key(21);
    type_keys(browser, "Cancelled");
    browser.cancel_input();

    require(contains_line(browser.render(40, 160).primary.lines, "Home trader [local]"), "Escape cancellation must leave the saved alias intact.");

    browser.key('r');
    browser.key(21);

    for (const unsigned char value : string("Injected\r\nlabel\x1b[2J")) {
        browser.paste_character(value);
    }

    require(browser.input_active() && contains_line(browser.render(40, 160).primary.lines, "Home trader [local]"), "Pasted controls must not save labels or run entity commands.");

    browser.cancel_input();
    browser.key('r');
    browser.key(21);
    type_keys(browser, string(97, 'x'));
    browser.key('\n');

    require(browser.input_active() && contains_line(browser.render(40, 160).primary.lines, "Home trader [local]"), "An overflowed alias must not save a truncated label.");

    browser.key(21);
    type_keys(browser, "商人 🐈\n");

    require(contains_line(browser.render(40, 160).primary.lines, "商人 🐈 [local]"), "Clearing overflow must allow a valid UTF-8 label.");

    browser.key('\n');

    const auto event_name = browser.selected_event()->name;
    browser.key('r');
    browser.key(21);
    type_keys(browser, "Lifetime label\n");

    require(browser.selected_event()->name == event_name && fixture.first.history(42).lifetimes.front().name == "Bob", "Timeline alias changes must not rewrite packet evidence or tracker records.");

    browser.close();
    fixture.first.record(packet(6, "entity_destroy", {byte{1}, byte{42}}));
    fixture.first.record(spawn(7, 99, 2));

    TuiEntities reconnected(access);

    reconnected.open(1);

    require(reconnected.selected_entity()->id == 99 && contains_line(reconnected.render(40, 160).primary.lines, "Lifetime label [local]"), "Reopening with a new numeric ID and the same UUID must restore its persisted alias.");

    fixture.first.record(spawn(8, 99, 9));
    reconnected.refresh(1);

    require(!contains_line(reconnected.render(40, 160).primary.lines, "Lifetime label [local]"), "Numeric ID reuse with a new UUID must not reuse a local alias.");
    reconnected.refresh(1);
    require(!reconnected.selected_entity() && !reconnected.render(40, 160).primary.selected, "Refreshing a reused ID must not select or highlight the new lifetime.");

    reconnected.navigate(1);
    require(reconnected.selected_entity() && reconnected.selected_entity()->id == 99, "Navigation must allow deliberate selection of the replacement.");

    fixture.first.record(spawn(9, 100, 2));
    reconnected.refresh(1);
    reconnected.navigate(-2147483647);
    reconnected.key('r');
    reconnected.key(21);
    type_keys(reconnected, "Wrong server");
    server = m1tmc::EntityAliasServer{"other.org", 25565};
    reconnected.key('\n');

    require(!reconnected.input_active() && reconnected.render(40, 160).message.contains("cancelled"), "Saving must recheck the upstream scope even before the next periodic refresh.");

    reconnected.refresh(1);

    require(!contains_line(reconnected.render(40, 160).primary.lines, "Lifetime label [local]"), "A server change within the same selected session must clear the old alias scope.");

    server = m1tmc::EntityAliasServer{"example.org", 25565};
    reconnected.refresh(1);

    require(contains_line(reconnected.render(40, 160).primary.lines, "Lifetime label [local]"), "Returning to the original server must restore that scope's alias.");

    reconnected.key('r');
    reconnected.key(21);
    type_keys(reconnected, "Unsaved");
    reconnected.refresh(2);

    require(!reconnected.input_active() && !contains_line(reconnected.render(40, 160).primary.lines, "Unsaved"), "Switching sessions must discard unfinished alias input.");

    reconnected.key('r');
    reconnected.refresh(std::nullopt);

    require(!reconnected.input_active() && !reconnected.selected_entity(), "Disconnecting must cancel alias input and clear live entity data.");

    reconnected.open(1);
    reconnected.key('r');
    reconnected.key(21);
    reconnected.key('\n');

    TuiEntities removed(access);

    removed.open(1);

    require(!contains_line(removed.render(40, 160).primary.lines, "Lifetime label [local]"), "Clearing a local alias must persist across a fresh UI instance.");

    fixture.first.record(packet(10, "entity_status", {byte{0}, byte{0}, byte{0}, byte{101}, byte{2}}));
    removed.refresh(1);
    removed.navigate(-2147483647);
    removed.key('r');

    require(removed.selected_entity()->id == 101 && !removed.input_active(), "An entity with no observed UUID must not support persistent renaming.");

    std::ofstream(file) << "malformed";

    TuiEntities broken(access);

    broken.open(1);
    broken.key('r');

    require(!broken.input_active() && !broken.render(40, 160).message.empty(), "Malformed alias files must surface an error without opening a writable rename input.");

    std::filesystem::remove_all(directory);
}

void test_alias_filter_outside_initial_results() {
    const auto directory = m1tmc::test::temporary_directory("m1t-alias-filter-");
    const auto file = directory / "aliases.json";
    EntityBrowserFixture fixture;
    const m1tmc::EntityAliasServer server{"example.org", 25565};
    m1tmc::EntityAliases aliases;

    require(aliases.load(file).has_value() && aliases.set(server, *fixture.first.snapshot().entries.front().uuid, "Home trader").has_value(), "The filter fixture must save a local alias.");

    for (uint64_t sequence = 6; sequence < 66; ++sequence) {
        fixture.first.record(spawn(sequence, static_cast<int32_t>(sequence + 100), static_cast<unsigned char>(sequence)));
    }

    auto access = fixture.access();
    access.aliases_file = file;
    access.server = [server](auto) { return std::optional{server}; };
    access.named_snapshot = [&](uint64_t, string_view filter, bool closed, std::span<const string> named) {
        return fixture.first.snapshot(filter, closed, 50, named);
    };
    TuiEntities browser(access);

    browser.open(1);

    require(!contains_line(browser.render(40, 160).primary.lines, "Home trader"), "The aliased entity must start outside the newest-50 result window.");

    browser.key('/');
    type_keys(browser, "hOmE tRaDeR\n");

    const auto page = browser.render(40, 160);

    require(
        browser.selected_entity() &&
        browser.selected_entity()->id == 42 &&
        browser.selected_entity()->name == "Bob" &&
        contains_line(page.primary.lines, "Home trader [local]") &&
        page.primary.lines.size() == 1,
        "Alias filtering must search before the result limit while preserving observed name and identity."
    );

    browser.key('x');
    browser.key('/');
    type_keys(browser, "uuid:000000000002\n");

    require(browser.selected_entity() && browser.selected_entity()->id == 42, "Original UUID searches must remain available alongside local aliases.");

    std::filesystem::remove_all(directory);
}

void test_lifetimes_and_filters() {
    EntityBrowserFixture fixture;
    TuiEntities browser(fixture.access());

    browser.open(1);

    require(browser.selected_entity() && browser.selected_entity()->name == "Bob", "Initial list must show the open lifetime, not an old identity with the same ID.");

    browser.key('m');

    auto screen = render_test_page(browser.render(40, 160), 160, 40);

    require(contains_line(screen, "Technical details") && contains_line(screen, "Name source: player_info @ sequence 4"), "Identity details must show the source of the name and observation policy.");

    browser.key('a');

    require(fixture.last_include_closed && contains_line(render_test_page(browser.render(30, 160), 160, 30), "Alice"), "All must include closed lifetimes without merging names.");

    browser.key('\r');

    const auto bob_generation = browser.selected_entity()->generation;

    require(browser.selected_event() && browser.selected_event()->name == "Bob", "Timeline must start on the selected lifetime.");

    browser.key(']');

    require(browser.selected_entity()->name == "Alice" && browser.selected_entity()->state == EntityState::Removed, "Lifetime navigation must show the removed entity's identity and status.");
    require(browser.selected_event()->name == "Alice" && browser.selected_event()->generation != bob_generation, "The old lifetime's events must not be relabeled with the current name.");

    browser.escape("\x1b[D");

    require(browser.selected_entity()->generation == bob_generation, "Left arrow must switch back to the newer lifetime.");

    browser.key('b');
    browser.key('/');
    browser.key(21);
    type_keys(browser, "aLiCe\n");

    require(fixture.last_filter == "aLiCe" && browser.selected_entity()->name == "Alice", "Name filters must use tracker case-insensitive matching and retain the all toggle.");

    browser.key('/');
    browser.key(21);
    type_keys(browser, "uuid:000000000002\n");

    require(browser.selected_entity()->name == "Bob", "UUID substring filters must resolve the matching lifetime.");

    browser.key('/');
    browser.key(21);
    type_keys(browser, "43\n");

    require(!browser.selected_entity() && contains_line(render_test_page(browser.render(30, 160), 160, 30), "No retained lifetimes match"), "An unmatched ID must show no entity, not a stale selection.");

    browser.key('x');
    browser.key('/');
    type_keys(browser, "42\n");

    require(browser.selected_entity()->name == "Bob" && !fixture.last_include_closed, "Clear must restore open entities and exact-ID filters must work.");

    const auto reads = fixture.reads;
    browser.key('/');
    browser.key(21);
    type_keys(browser, string(129, 'q'));
    browser.key('\n');

    require(
        browser.input_active() &&
        fixture.reads == reads &&
        contains_line(render_test_page(browser.render(30, 160), 160, 30), "Input exceeds"),
        "Overlong filters must not silently become a truncated query."
    );

    browser.cancel_input();

    require(browser.selected_entity()->name == "Bob", "Cancelling a filter must preserve the displayed entity.");

    browser.key('/');
    browser.key(21);
    browser.paste_character(27);
    browser.paste_character('\n');
    browser.paste_character('4');
    browser.paste_character('2');
    browser.key('\n');

    require(fixture.last_filter == "42", "Pasted filter controls must not become actions or terminal escapes.");
}

void test_types_positions_and_stale_views() {
    EntityBrowserFixture fixture;
    fixture.first.record(spawn(10, 99, 9, 145));

    TuiEntities browser(fixture.access());

    browser.open(1);
    browser.key('m');

    for (const std::size_t columns : {80, 120, 160}) {
        const auto page = browser.render(40, columns);
        const auto screen = render_test_page(page, columns, 40);

        require(
            contains_line(page.primary.lines, "Zombie") &&
            contains_line(screen, "Type: Zombie (#145)") &&
            contains_line(screen, "XYZ: x=0 y=0 z=0"),
            "Unnamed mobs must display their type and observed coordinates at narrow and wide sizes."
        );
        require(contains_line(screen, "Server-reported") && contains_line(screen, "Position source: spawn_entity"), "Coordinates must expose their packet provenance.");
    }
    require(contains_line(render_test_page(browser.render(24, 60), 60, 24), "Resize"), "The Workbench must retain its explicit narrow-terminal fallback.");

    browser.key(' ');

    require(contains_line(render_test_page(browser.render(40, 160), 160, 40), "Position: last observed | paused snapshot"), "Paused coordinates must explicitly identify their snapshot scope.");

    fixture.first.record(packet(11, "rel_entity_move", {byte{99}, byte{0}}));
    browser.refresh(1);

    require(browser.selected_entity()->position_issue.empty(), "Paused snapshots must remain unchanged when newer malformed movement arrives.");

    browser.key(' ');

    auto screen = render_test_page(browser.render(40, 160), 160, 40);

    require(
        contains_line(screen, "Position stale |") &&
        contains_line(screen, "XYZ: x=0 y=0 z=0") &&
        contains_line(screen, "[stale]"),
        "A skipped movement must keep the last-known coordinates visible while marking them stale."
    );

    fixture.first.record(packet(12, "entity_destroy", {byte{1}, byte{99}}));
    browser.refresh(1);
    browser.key('a');
    browser.navigate(-10000);
    screen = render_test_page(browser.render(40, 160), 160, 40);

    require(browser.selected_entity()->id == 99 && contains_line(screen, "Position stale | lifetime removed"), "Closed lifetime coordinates must never be presented as current positions.");

    browser.key('/');
    browser.key(21);

    m1tmc::test::type_keys(browser, string("type:zOmBiE\n"));

    require(browser.selected_entity() && browser.selected_entity()->id == 99, "The entity browser must pass explicit type searches through to the tracker.");
}

void test_observed_state_presentation() {
    EntityBrowserFixture fixture;
    add_observed_state(fixture);

    TuiEntities browser(fixture.access());

    browser.open(1);

    const auto overview = browser.render(40, 160);

    require(
        contains_line(overview.secondary.lines, "Type: Zombie") &&
        contains_line(overview.secondary.lines, "Health: 17.5") &&
        contains_line(overview.secondary.lines, "Helmet: Diamond Helmet x1") &&
        !contains_line(overview.secondary.lines, "Position source:"),
        "Unified overview must show identity and available state together, without packet diagnostics."
    );

    browser.key('m');

    auto screen = render_test_page(browser.render(60, 160), 160, 60);

    require(
        contains_line(screen, "Health: 17.5") &&
        contains_line(screen, "Equipment: helmet: diamond_helmet") &&
        contains_line(screen, "Effect: Speed (#0): amplifier 1"),
        "Entity details must show received health, named equipment and effect observations."
    );
    require(
        contains_line(screen, "Food and saturation unknown") &&
        contains_line(screen, "entity_equipment @ sequence 12") &&
        contains_line(screen, "Other equipment slots: unknown"),
        "State details must retain provenance and distinguish unobserved values."
    );

    browser.key(' ');
    fixture.first.record(packet(14, "entity_metadata", {byte{99}, byte{9}, byte{3}, byte{0x40}, byte{0}, byte{0}, byte{0}, byte{255}}));
    browser.refresh(1);

    require(contains_line(render_test_page(browser.render(60, 160), 160, 60), "Health: 17.5 [snapshot]"), "Paused state observations must remain frozen.");

    browser.key(' ');

    require(contains_line(render_test_page(browser.render(60, 160), 160, 60), "Health: 2"), "Resuming must refresh observed state.");

    fixture.first.record(packet(15, "entity_destroy", {byte{1}, byte{99}}));
    browser.refresh(1);
    browser.key('a');
    browser.navigate(-10000);
    screen = render_test_page(browser.render(60, 160), 160, 60);

    require(
        contains_line(screen, "Health: 2 [stale]") &&
        contains_line(screen, "diamond_helmet (#925) x1") &&
        contains_line(screen, "[stale]"),
        "Closed lifetimes must retain state as stale observations."
    );

    browser.key('m');
    browser.key('\r');
    browser.navigate(4);
    screen = render_test_page(browser.render(70, 180), 180, 70);

    require(
        contains_line(screen, "Health=17.5") &&
        browser.selected_event()->sequence == 11 &&
        !contains_line(browser.render(70, 180).secondary.lines, "Health: 2"),
        "Timeline event summaries must remain distinct from latest lifetime state."
    );
}

void test_semantic_overview_and_timeline() {
    EntityBrowserFixture fixture;
    add_observed_state(fixture);
    fixture.first.record(packet(14, "entity_metadata", {byte{99}, byte{0}, byte{0}, byte{32}, byte{6}, byte{21}, byte{0}, byte{99}, byte{1}, byte{7}, byte{255}}));

    auto access = fixture.access();
    const auto read = access.snapshot;
    access.snapshot = [read](uint64_t session, string_view filter, bool closed) {
        auto snapshot = read(session, filter, closed);

        for (auto& entity : snapshot.entries) {
            if (entity.id == 99) {
                entity.local_player = true;
                entity.state = EntityState::ReferenceOnly;
            }
        }

        return snapshot;
    };
    TuiEntities browser(access);

    browser.open(1);

    auto page = browser.render(40, 160);

    require(
        contains_line(page.primary.lines, "[you]") &&
        contains_line(page.secondary.lines, "local player") &&
        contains_line(page.secondary.lines, "No spawn observed"),
        "Local player and reference-only identity must remain explicit."
    );
    require(
        contains_line(page.secondary.lines, "Vitals") &&
        contains_line(page.secondary.lines, "Pose: Standing") &&
        contains_line(page.secondary.lines, "Entity flags: invisible") &&
        contains_line(page.secondary.lines, "Speed: Level 2") &&
        contains_line(page.secondary.lines, "Helmet: Diamond Helmet x1"),
        "Overview must group known state, named effects and equipment using shared interpretations."
    );
    require(
        contains_line(page.secondary.lines, "Uninterpreted observations: 1") &&
        contains_line(page.secondary.lines, "Metadata #99: 7") &&
        !contains_line(page.secondary.lines, "[stale]"),
        "Uninterpreted values must be directly readable, and reference-only observations are not closed-lifetime evidence."
    );

    browser.key('m');
    page = browser.render(40, 160);

    require(
        contains_line(page.secondary.lines, "Metadata #99: 7") &&
        contains_line(page.secondary.lines, "Metadata: shared_flags: 32") &&
        contains_line(page.secondary.lines, "entity_metadata @ sequence 14"),
        "Technical details must retain raw unknown values, masks and exact provenance."
    );

    browser.key('m');
    browser.key('\r');
    page = browser.render(40, 160);

    require(
        page.secondary.title == "Event at observation" &&
        contains_line(page.primary.lines, "Metadata | Entity flags=invisible") &&
        contains_line(page.primary.lines, "Equipment | Helmet=Diamond Helmet x1") &&
        contains_line(page.primary.lines, "Effect received | Speed=Level 2"),
        "Timeline rows must prioritize meaningful event changes over packet names."
    );

    browser.navigate(4);
    page = browser.render(40, 160);

    require(contains_line(page.secondary.lines, "Spawned") && contains_line(page.secondary.lines, "XYZ: 0.00, 0.00, 0.00"), "Spawn and movement summaries must use compact coordinates while keeping original packet navigation.");

    const auto selected_sequence = browser.selected_event()->sequence;
    browser.key('[');
    browser.key(']');
    page = browser.render(40, 160);

    require(
        browser.selected_event()->sequence == selected_sequence &&
        std::ranges::none_of(page.actions, [](const auto& action) { return (action.key == '[' || action.key == ']') && action.enabled; }),
        "Unavailable lifetime navigation must preserve the selected event and agree with disabled controls."
    );

    for (const auto columns : {80U, 110U, 160U, 200U}) {
        const auto screen = render_test_page(browser.render(24, columns), columns, 24);

        require(screen.size() == 24 && std::ranges::all_of(screen, [columns](const auto& line) { return screen_width(line) < columns; }), "Semantic entity timelines must remain bounded at practical narrow and wide terminal sizes.");
    }
}

void test_metadata_groups_and_evidence() {
    EntityBrowserFixture fixture;
    fixture.first.record(spawn(10, 99, 9, 20));
    fixture.first.record(packet(11, "entity_metadata", {byte{99}, byte{17}, byte{0}, byte{5}, byte{18}, byte{13}, byte{0}, byte{22}, byte{1}, byte{14}, byte{99}, byte{1}, byte{7}, byte{255}}));

    TuiEntities browser(fixture.access());

    browser.open(1);

    auto page = browser.render(40, 160);

    require(
        contains_line(page.secondary.lines, "Appearance") &&
        contains_line(page.secondary.lines, "Collar color: Red") &&
        contains_line(page.secondary.lines, "Relationships") &&
        contains_line(page.secondary.lines, "Owner UUID: Not set (observed)") &&
        contains_line(page.secondary.lines, "Taming and stance: sitting; tamed"),
        "Observed appearance and relationships must be grouped with explicit empty optional values."
    );
    require(contains_line(page.secondary.lines, "Metadata #99: 7") && !contains_line(page.secondary.lines, "Index 22"), "Unknown decoded values must remain directly available without putting encoding details in the overview.");

    browser.key('m');
    page = browser.render(40, 160);

    require(
        contains_line(page.secondary.lines, "Metadata: collar_color: 14") &&
        contains_line(page.secondary.lines, "Index 22 | serializer int (#1)") &&
        contains_line(page.secondary.lines, "Index 18 | serializer optional_uuid (#13)") &&
        contains_line(page.secondary.lines, "entity_metadata @ sequence 11"),
        "Technical details must preserve exact raw values, field indices, serializers and source evidence."
    );

    for (const auto& dimensions : {std::pair{72, 24}, std::pair{100, 30}, std::pair{180, 48}}) {
        const auto screen = render_test_page(browser.render(dimensions.second, dimensions.first), dimensions.first, dimensions.second);

        require(std::ranges::all_of(screen, [&](const auto& line) { return screen_width(line) < static_cast<std::size_t>(dimensions.first); }), "Entity metadata rendering must fit practical narrow and wide terminals.");
    }

    browser.key('m');
    browser.key('\r');
    page = browser.render(40, 160);

    require(contains_line(page.primary.lines, "Collar color=Red") && contains_line(page.primary.lines, "Owner UUID=Not set (observed)"), "Timeline summaries must reuse semantic changes while retaining original packet navigation.");
}

void test_entity_mouse_actions() {
    EntityBrowserFixture fixture;
    add_observed_state(fixture);
    m1tmc::TerminalLog logs;
    m1tmc::TuiWorkspace workspace([] { return vector<SessionSnapshot>{{1, ProtocolState::Play, 772, true, true}}; },
                                  [](auto, const auto&) { return m1tmc::PacketHistorySnapshot{}; }, {}, {}, {}, {}, logs);
    workspace.set_entities(fixture.access());
    workspace.refresh();
    workspace.escape("\x1bOS");

    auto frame = workspace.render(160, 50);
    auto click = [&](string_view label) {
        const auto pressed = m1tmc::test::mouse_at(frame, label, 0);
        auto released = pressed;
        released.back() = 'm';
        workspace.mouse(pressed);
        workspace.mouse(released);
        frame = workspace.render(160, 50);
    };
    require(contains_line(screen_lines(frame), "Helmet: Diamond Helmet x1"), "The shared shell must render interpreted entity observations.");

    click("m Technical details");

    require(contains_line(screen_lines(frame), "Equipment: helmet: diamond_helmet"), "Mouse disclosure must open raw evidence for the selected entity.");

    click("m Overview");
    click("Enter Timeline");
    click("Effect received");

    require(
        contains_line(screen_lines(frame), "Event at observation") &&
        contains_line(screen_lines(frame), "Level 2") &&
        contains_line(screen_lines(frame), "entity_effect"),
        "Clicking a semantic timeline row must select that event and its original packet identity."
    );

    workspace.key(27);
    frame = workspace.render(160, 50);

    require(contains_line(screen_lines(frame), "Type: Zombie"), "Leaving history must retain the prior entity selection.");

    workspace.escape("\x1b[Z");
    workspace.render(160, 50);
    workspace.key(27);
    workspace.escape("\x1b[B");

    require(contains_line(screen_lines(workspace.render(160, 50)), "Name: Bob"), "Leaving action focus must restore ordinary entity row navigation.");
}

void test_motion_updates_and_retention() {
    EntityTracker tracker({128, 32, 64, 65536});
    tracker.record(spawn(1, 42, 1));
    tracker.record(spawn(2, 99, 2));

    TuiEntities browser({[&tracker](auto, auto filter, bool closed) { return tracker.snapshot(filter, closed); },
                         [&tracker](auto, auto id, auto generation) { return tracker.history(id, generation); }});
    browser.open(1);

    const auto lifetime = browser.selected_entity()->generation;

    for (uint64_t sequence = 3; sequence <= 1002; ++sequence) {
        const auto id = sequence % 2 ? byte{42} : byte{99};
        tracker.record(packet(sequence, "rel_entity_move", {id, byte{16}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{1}}));

        if (sequence % 100 == 0) {
            browser.refresh(1);

            require(browser.selected_entity()->generation == lifetime, "Rapid motion updates must retain the selected lifetime.");
        }
    }

    browser.refresh(1);

    require(
        browser.selected_entity()->position->x == 500 &&
        tracker.snapshot().stats.history == 64 &&
        tracker.snapshot().stats.evicted_history > 0,
        "Motion must retain accurate positions while obeying the configured history bound."
    );

    browser.key('\r');

    const auto sequence = browser.selected_event()->sequence;

    for (uint64_t next = 1003; next <= 1102; ++next) {
        tracker.record(packet(next, "rel_entity_move", {byte{99}, byte{16}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{1}}));
    }

    browser.refresh(1);

    require(browser.selected_event()->sequence == sequence, "Paused histories must retain their owned event snapshot during motion.");

    browser.key(' ');

    const auto page = browser.render(24, 80);

    require(
        browser.selected_event()->sequence == 1102 &&
        page.message.find("Selected event no longer available") != string::npos &&
        contains_line(page.primary.lines, "Movement | XYZ: 600.00"),
        "Resuming after eviction must disclose selection replacement and render compact current movement values."
    );
}

void test_dropped_item_presentation() {
    EntityBrowserFixture fixture;
    fixture.first.record(spawn(10, 99, 9, 69));
    m1tmc::PacketHistory packets;

    auto access = fixture.access();
    access.packet = [&packets](uint64_t, uint64_t sequence) -> std::expected<m1tmc::PacketHistoryEntry, string> {
        if (auto found = packets.find(sequence)) {
            return *found;
        }

        return std::unexpected("Original packet is no longer retained.");
    };
    TuiEntities browser(access);

    browser.open(1);

    require(contains_line(browser.render(40, 160).secondary.lines, "Dropped item: not observed"), "A spawned item must distinguish missing stack metadata from an observed empty stack.");

    vector<byte> payload{byte{99}, byte{8}, byte{7}, byte{3}};
    varint(payload, 862);
    payload.insert(payload.end(), {byte{1}, byte{0}, byte{3}, byte{9}, byte{255}});

    const auto event = packet(11, "entity_metadata", payload);
    fixture.first.record(event);
    packets.record(event);
    browser.refresh(1);

    auto page = browser.render(40, 160);

    require(
        contains_line(page.primary.lines, "Diamond x3") &&
        contains_line(page.secondary.lines, "Dropped item: Diamond x3") &&
        !contains_line(page.secondary.lines, "Uninterpreted observations:"),
        "Dropped contents must identify the item and quantity in the list and overview."
    );

    browser.key('m');
    page = browser.render(40, 160);

    require(
        contains_line(page.secondary.lines, "itemId=862") &&
        contains_line(page.secondary.lines, "damage (3)") &&
        contains_line(page.secondary.lines, "entity_metadata @ sequence 11"),
        "Technical details must preserve item identifiers, components and source evidence."
    );

    browser.key('\r');
    browser.key('\r');
    page = browser.render(50, 160);

    const auto original = browser.packet_for_draft();

    require(
        contains_line(page.secondary.lines, "damage (3)") &&
        original &&
        original->packet.payload == event.original.payload,
        "Original packet inspection must preserve full component data and exact metadata bytes."
    );

    browser.key('b');
    browser.key('b');
    browser.key('m');
    fixture.first.record(spawn(12, 99, 8, 69));
    browser.key(' ');
    page = browser.render(40, 160);

    require(contains_line(page.secondary.lines, "Dropped item: not observed") && !contains_line(page.primary.lines, "Diamond x3"), "Reused entity IDs must not display the former item's contents.");

    fixture.first.record(packet(13, "entity_metadata", {byte{99}, byte{8}, byte{7}, byte{0}, byte{255}}));
    browser.refresh(1);

    require(contains_line(browser.render(40, 160).secondary.lines, "Dropped item: Empty (observed)"), "An explicit empty stack must remain distinct from unobserved contents.");
}

void test_pause_and_session_changes() {
    EntityBrowserFixture fixture;
    TuiEntities browser(fixture.access());

    browser.open(1);
    browser.key(' ');

    const auto reads = fixture.reads;
    fixture.first.record(spawn(6, 99, 9));
    browser.refresh(1);

    require(fixture.reads == reads && browser.selected_entity()->id == 42, "A paused snapshot must own its records and avoid refresh reads while traffic continues.");

    browser.key(' ');

    require(browser.selected_entity()->id == 42, "Live refresh must preserve the selected lifetime when the list reorders.");

    fixture.first.record(packet(7, "entity_destroy", {byte{1}, byte{42}}));
    browser.refresh(1);

    require(browser.selected_entity()->id == 99 && contains_line(render_test_page(browser.render(30, 160), 160, 30), "Previous lifetime is outside these results"), "Removing the selected entity must disclose that the selection changed.");

    browser.key('a');
    browser.key('/');
    type_keys(browser, "42\n");
    browser.key('\n');

    require(browser.selected_entity()->name == "Bob", "Closed entity histories must remain browsable.");

    browser.refresh(2);

    require(
        browser.selected_entity()->name == "OtherSession" &&
        !browser.selected_event() &&
        !fixture.last_include_closed &&
        fixture.last_filter.empty(),
        "Changing session must clear timeline, filters and all prior-session identities."
    );

    browser.key('\n');
    browser.navigate(1);
    browser.key('/');
    browser.refresh(std::nullopt);

    require(
        !browser.input_active() &&
        !browser.selected_entity() &&
        !browser.selected_event() &&
        contains_line(render_test_page(browser.render(30, 160), 160, 30), "No Minecraft connection selected"),
        "Session closure must clear even paused snapshots and active input."
    );

    browser.close();

    const auto closed_reads = fixture.reads;
    browser.refresh(1);

    require(!browser.visible && fixture.reads == closed_reads, "A hidden browser must not poll or retain session data.");
}

void test_event_identity_and_eviction() {
    EntityBrowserFixture fixture;
    fixture.first.record(spawn(6, 90, 8));
    fixture.first.record(profile(7, 8, "LateName"));

    TuiEntities browser(fixture.access());

    browser.open(1);
    browser.key('\n');
    browser.navigate(1);

    require(browser.selected_entity()->name == "LateName" && !browser.selected_event()->name, "Current name evidence must not rewrite an earlier event's unknown identity.");
    require(contains_line(render_test_page(browser.render(40, 160), 160, 40), "Name at event: not observed"), "Event details must explicitly display what was known at the time.");

    const auto sequence = browser.selected_event()->sequence;

    for (uint64_t next = 8; next < 80; ++next) {
        fixture.first.record(packet(next, "entity_metadata", {byte{90}, byte{0}, byte{127}}));
    }

    browser.refresh(1);

    require(browser.selected_event()->sequence == sequence, "A paused event snapshot must remain inspectable when it leaves the newest-40 event window.");

    browser.key(' ');

    require(browser.selected_event()->sequence == 79 && contains_line(render_test_page(browser.render(40, 160), 160, 40), "Selected event no longer available"), "Resuming must disclose an evicted displayed event and select the newest retained one.");

    require(contains_line(browser.render(40, 160).secondary.lines, "Entity ID validated. Packet body not decoded."), "The event overview must distinguish partial metadata from fully observed state.");

    browser.key('m');

    const auto partial = render_test_page(browser.render(40, 160), 160, 40);

    require(contains_line(partial, "partial ID references: 72") && contains_line(partial, "Only the entity ID prefix was validated") && contains_line(partial, "undecoded"), "Partial entity-ID references must not look like fully decoded metadata.");

    EntityTracker limited_tracker({1, 2, 10, 65536});
    limited_tracker.record(spawn(1, 42, 1));

    EntityWorkspaceAccess access{[&limited_tracker](auto, auto filter, bool closed) { return limited_tracker.snapshot(filter, closed); },
                                 [&limited_tracker](auto, auto id, auto generation) { return limited_tracker.history(id, generation); }};
    TuiEntities evicting(access);

    evicting.open(1);
    evicting.key('\n');
    limited_tracker.record(spawn(2, 43, 2));
    evicting.key(' ');

    require(
        !evicting.selected_entity() &&
        evicting.selected_event()->id == 42 &&
        contains_line(render_test_page(evicting.render(30, 160), 160, 30), "Lifetime details expired"),
        "Retained historical events must remain identified even when their lifetime record is evicted."
    );
}

void test_bounds_and_terminal_text() {
    EntityTracker tracker;

    for (uint64_t sequence = 1; sequence <= 60; ++sequence) {
        tracker.record(spawn(sequence, static_cast<int32_t>(sequence), 1));
    }

    EntityWorkspaceAccess access{[&tracker](auto, auto filter, bool closed) { return tracker.snapshot(filter, closed); },
                                 [&tracker](auto, auto id, auto generation) { return tracker.history(id, generation); }};
    TuiEntities browser(access);

    browser.open(1);

    require(contains_line(render_test_page(browser.render(24, 80), 80, 24), "Matches 50 of 60"), "Capped lists must disclose matches beyond the visible snapshot.");

    browser.key('/');
    type_keys(browser, "1\n");

    require(browser.selected_entity()->id == 1, "An ID filter must find records outside the initial newest-50 list.");

    browser.key('/');
    browser.key(21);
    type_keys(browser, "id:0002\n");

    require(browser.selected_entity()->id == 2, "Explicit ID searches must parse decimal values without UUID substring matches.");

    browser.key('/');
    browser.key(21);
    type_keys(browser, "2147483648\n");

    require(!browser.selected_entity(), "An out-of-range decimal query must not turn into a name or UUID search.");

    tracker.record(profile(61, 1, "1"));
    browser.key('/');
    browser.key(21);
    type_keys(browser, "name:1\n");

    require(browser.selected_entity() && browser.selected_entity()->name == "1", "Numeric player names must remain searchable with an explicit prefix.");

    browser.key('x');
    browser.escape("\x1b[F");

    require(browser.selected_entity()->id == 11, "End must clamp navigation to the oldest displayed record.");

    browser.escape("\x1b[H");

    require(browser.selected_entity()->id == 60, "Home must return to the newest displayed record.");

    browser.key('\n');
    browser.navigate(2147483647);
    browser.navigate(-2147483647);

    require(browser.selected_event()->id == 60, "Extreme navigation offsets must remain in bounds.");

    browser.key('{');
    browser.key('}');
    tracker.record(profile(62, 1, "unsafe\x1b[2J\n\r\tname"));
    browser.key(' ');
    browser.navigate(-m1tmc::TERMINAL_LIST_BOUNDARY_STEP);

    for (const auto columns : {80U, 120U, 200U}) {
        const auto screen = render_test_page(browser.render(40, columns), columns, 40);

        require(screen.size() == 40 && contains_line(screen, "unsafe?[2J???name"), "Untrusted names must be rendered without active terminal controls.");

        for (const auto& line : screen) {
            require(screen_width(line) < columns, "All entity-browser lines must fit the terminal.");
            require(std::ranges::all_of(line, [](unsigned char value) { return value >= 32 && value != 127; }), "Entity details and packet summaries must remain printable terminal text.");
        }
    }

    require(render_test_page(browser.render(10, 60), 60, 10).size() == 1, "Small terminals must display a resize message.");

    browser.close();
    browser.open(std::nullopt);

    require(!browser.selected_entity() && !browser.selected_event(), "Reopening without a session must release prior entity data.");
}

void run_terminal_fixture(bool disconnect, std::filesystem::path aliases_file = {}) {
    EntityBrowserFixture fixture;
    add_observed_state(fixture);
    boost::asio::io_context context;

    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true},
        {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}
    };
    const m1tmc::test::TerminalRestoreCheck terminal;

    boost::asio::signal_set signals(context, SIGINT, SIGTERM);
    signals.async_wait([&context](const auto& error, int) {
        if (!error) {
            context.stop();
        }
    });
    boost::asio::steady_timer closing(context);

    if (disconnect) {
        closing.expires_after(std::chrono::seconds(2));
        closing.async_wait([&sessions](const auto& error) {
            if (!error) {
                sessions.clear();
            }
        });
    }
    {
        TerminalUi ui(context, [&sessions] { return sessions; }, [](auto, const auto&) { return m1tmc::PacketHistorySnapshot{}; });
        auto access = fixture.access();
        access.aliases_file = std::move(aliases_file);
        access.server = [](uint64_t) {
            return std::optional<m1tmc::EntityAliasServer>{{"fixture.example", 25565}};
        };
        ui.set_entity_workspace(std::move(access));
        ui.start();
        context.run();
    }

    terminal.verify();

    std::cout << "Entity terminal restored.\n";
}

}

int main(int count, char** arguments) {
    return m1tmc::test::run([&] {
        if (count >= 2) {
            run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect", count >= 3 ? arguments[2] : std::filesystem::path{});
        } else {
            test_sorting_and_overview();
            test_live_selection();
            test_local_aliases();
            test_alias_filter_outside_initial_results();
            test_lifetimes_and_filters();
            test_types_positions_and_stale_views();
            test_observed_state_presentation();
            test_semantic_overview_and_timeline();
            test_metadata_groups_and_evidence();
            test_entity_mouse_actions();
            test_motion_updates_and_retention();
            test_dropped_item_presentation();
            test_pause_and_session_changes();
            test_event_identity_and_eviction();
            test_bounds_and_terminal_text();
            std::cout << "Entity browser tests passed.\n";
        }
        return 0;
    });
}
