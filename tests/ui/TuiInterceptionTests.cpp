// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/PacketHex.hpp"
#include "protocol/PacketCatalog.hpp"

#include <algorithm>
#include "control/PacketInterception.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/workspaces/TuiInterception.hpp"

#include <map>
#include <stdexcept>
#include <string_view>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_width;

using m1tmc::InterceptionAction;
using m1tmc::InterceptionCommand;
using m1tmc::InterceptionSnapshot;
using m1tmc::InterceptionWorkspaceAccess;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketHistoryEntry;
using m1tmc::PacketInterception;
using m1tmc::PlayPacketInterception;
using m1tmc::ProtocolState;
using m1tmc::TuiInterception;
using std::byte;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

const PacketHistoryEntry SELECTED{20, C2S, {0x34, {byte{0}, byte{7}}}, false};

struct HeldPacketFixture {
    PacketInterception queue;
    PacketInterception::Clock::time_point now{};

    bool active = true;
    vector<InterceptionCommand> commands;
    vector<byte> output;
    std::optional<PlayPacketInterception> last;
    std::optional<m1tmc::PlayPacketDelivery> last_write;

    InterceptionSnapshot snapshot(uint64_t number) {
        if (number != 2 || !active) {
            return {};
        }
        if (queue.expired(now)) {
            last = PlayPacketInterception{queue.head()->sequence, "timeout_forward", queue.queued_frames(), queue.queued_bytes()};
            output = queue.disable();
        }

        InterceptionSnapshot result;
        result.ready = true;
        result.armed = queue.armed();
        result.direction = queue.direction();
        result.identifier = queue.identifier();
        result.held = queue.head();
        result.edited = queue.edited();
        result.edit_revision = queue.revision();
        result.frames = queue.queued_frames();
        result.bytes = queue.queued_bytes();
        result.maximum_frames = queue.frame_limit();
        result.maximum_bytes = queue.byte_limit();
        result.hold_mode = queue.hold_mode();
        result.policy = queue.policy();
        result.remaining_ms = queue.deadline() ? std::chrono::duration_cast<milliseconds>(*queue.deadline() - now).count() : 0;
        result.last_decision = last;
        result.last_write = last_write;

        return result;
    }

    string command(uint64_t number, const InterceptionCommand& command) {
        require(number == 2 && active, "TUI must target only the active session.");

        commands.push_back(command);

        if (command.expected_revision &&
            (!queue.head() || queue.head()->sequence != command.sequence || queue.revision() != *command.expected_revision)) {
            return "Held packet changed; nothing applied.";
        }
        if (command.action == InterceptionAction::Arm) {
            const auto result = queue.arm(command.direction, command.identifier, command.hold_mode == m1tmc::InterceptionHoldMode::UntilReleased ? std::nullopt : std::optional<milliseconds>{milliseconds(command.timeout_ms)}, command.policy);

            return result ? "One-shot interception enabled. Timeout or queue overflow forwards unchanged and disarms." : result.error();
        }
        if (
            command.action == InterceptionAction::Edit ||
            command.action == InterceptionAction::EditField ||
            command.action == InterceptionAction::Reset
        ) {
            std::expected<void, string> result;

            if (command.action == InterceptionAction::Edit) {
                result = queue.edit(command.sequence, command.payload);
            } else if (command.action == InterceptionAction::EditField) {
                result = queue.edit_field(command.sequence, command.expression);
            } else {
                result = queue.reset(command.sequence);
            }

            return result ? "Edit saved locally" : result.error();
        }
        if (command.action == InterceptionAction::Disable) {
            output = queue.disable();

            return "Disabled";
        }

        const auto released =
            command.action == InterceptionAction::Forward ? queue.forward(command.sequence, std::nullopt) : queue.release(command.sequence, true);

        if (!released) {
            return released.error();
        }
        output = *released;

        return "Released";
    }

    InterceptionWorkspaceAccess access() {
        return {[this](auto number) { return snapshot(number); }, [this](auto number, const auto& request) { return command(number, request); }};
    }

    void hold(uint64_t sequence) {
        require(queue.arm(C2S.direction, 0x34, milliseconds(30000)).has_value(), "Fixture should arm.");

        queue.offer(SELECTED.packet, C2S, sequence, {byte{1}}, now);
        queue.offer(MinecraftPacket{99, {}}, C2S, sequence + 1, {byte{2}}, now);
    }
};

void select_held_field(TuiInterception& view, string_view path) {
    const auto page = view.render(40, 120);
    string prefix(path);
    prefix.append(" = ");

    for (std::size_t index = 0; index < page.primary.lines.size(); ++index) {
        if (page.primary.lines[index].starts_with(prefix)) {
            view.navigate(static_cast<int>(index) - static_cast<int>(*page.primary.selected));
            return;
        }
    }

    throw std::runtime_error("Missing held field: " + string(path));
}

void set_held_field(TuiInterception& view, string_view path, string_view value) {
    select_held_field(view, path);
    view.key('\r');

    require(view.input_active(), "An editable field must open a contextual value editor.");

    view.key(21);

    for (const auto character : value) {
        view.paste_character(character);
    }

    view.key('\r');

    require(!view.input_active(), "A valid local field edit must finish without forwarding.");
}

void test_oversized_input_requires_explicit_clearing() {
    HeldPacketFixture fixture;
    fixture.hold(42);

    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open();
    view.key('e');
    view.key(21);

    for (const auto value : string("00 08")) {
        view.paste_character(value);
    }
    for (int index = 0; index < 262144; ++index) {
        view.paste_character(' ');
    }

    view.key('\n');

    require(
        fixture.commands.empty() &&
        !fixture.queue.edited() &&
        view.input_active(),
        "An oversized paste must not save its valid but truncated prefix."
    );
    require(contains_line(render_test_page(view.render(24, 120), 120, 24), "Input exceeds"), "Input overflow must be visible.");

    view.key(21);

    for (const auto value : string("0008")) {
        view.paste_character(value);
    }

    view.key('\n');

    require(fixture.queue.edited() && fixture.queue.edited()->payload[1] == byte{8}, "Explicit clearing must allow a fresh edit after overflow.");
}

void test_release_status_preserves_the_written_packet_identity() {
    HeldPacketFixture fixture;
    fixture.hold(42);

    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open();
    fixture.last_write = m1tmc::PlayPacketDelivery{100, true, "", 41};
    view.refresh(2);

    require(contains_line(render_test_page(view.render(24, 120), 120, 24), "held #41: written to socket"), "Write status must distinguish a prior held packet from the current one and avoid claiming acceptance.");

    fixture.last_write = m1tmc::PlayPacketDelivery{101, false, "Operation cancelled", 41};
    view.refresh(2);

    require(contains_line(render_test_page(view.render(24, 120), 120, 24), "FAILED: Operation cancelled"), "The TUI must expose failed release writes.");
}

void test_held_editing() {
    HeldPacketFixture fixture;
    fixture.hold(42);

    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open();
    view.key('E');

    for (const auto value : string("slotId=5")) {
        view.paste_character(value);
    }

    view.key('\n');

    require(
        fixture.queue.edited() &&
        fixture.queue.edited()->payload[1] == byte{5} &&
        fixture.output.empty(),
        "Saving a typed edit must not send traffic."
    );
    require(contains_line(render_test_page(view.render(30, 120), 120, 30), "Modified locally") && view.inspection_packet()->packet.payload[1] == byte{5}, "Both field view and byte inspector must expose the working copy.");

    view.key('c');

    require(
        contains_line(render_test_page(view.render(40, 120), 120, 40), "slotId: 7 -> 5") &&
        contains_line(render_test_page(view.render(40, 120), 120, 40), "offset 1: 07 -> 05"),
        "Compare must show original and edited values."
    );

    view.key('r');

    require(!fixture.queue.edited(), "Reset must restore the original without forwarding.");

    view.key('e');
    view.key(21);

    for (const auto value : string("00 08")) {
        view.paste_character(value);
    }

    view.key('\n');

    require(fixture.queue.edited()->payload[1] == byte{8}, "Hex editor must accept byte pairs separated by spaces.");

    view.key('f');

    require(contains_line(render_test_page(view.render(24, 120), 120, 24), "FORWARD MODIFIED PACKET"), "Forward confirmation must explicitly identify edited traffic.");
    require(fixture.queue.edit_field(42, "slotId=6").has_value(), "External edit fixture must change revision.");

    const auto before = fixture.commands.size();
    view.key('\n');

    require(fixture.commands.size() == before && fixture.queue.head(), "Changed edits must invalidate pending forwarding confirmation.");

    view.key('E');

    for (const auto value : string("slotId=4")) {
        view.paste_character(value);
    }

    fixture.now += milliseconds(30000);
    view.key('\n');

    require(
        !view.input_active() &&
        !fixture.queue.head() &&
        fixture.output == vector<byte>{byte{1}, byte{2}},
        "Expiry during editing must cancel input and release the original bytes."
    );
}

void test_interactive_held_fields() {
    const auto catalog = m1tmc::packet_catalog(C2S.protocol_version);
    const auto sign = std::find_if(catalog.begin(), catalog.end(), [](const auto& entry) {
        return entry.name == "update_sign" && entry.context.direction == C2S.direction;
    });

    require(sign != catalog.end(), "The sign fixture must use the protocol catalog's real packet ID.");

    MinecraftPacket packet{sign->identifier, vector<byte>(9)};

    for (const auto* text : {"first", "second", "third", "fourth"}) {
        const auto bytes = m1tmc::test::encode_minecraft_string(text);
        packet.payload.insert(packet.payload.end(), bytes.begin(), bytes.end());
    }

    HeldPacketFixture fixture;

    require(fixture.queue.arm(C2S.direction, packet.identifier, std::nullopt).has_value(), "The sign fixture must arm an unlimited hold.");

    fixture.queue.offer(packet, C2S, 42, {byte{1}}, fixture.now);

    TuiInterception view(fixture.access());

    view.refresh(2);

    for (const auto width : {80, 120, 160}) {
        const auto page = view.render(30, width);

        require(page.primary.selectable && contains_line(render_test_page(page, width, 30), "Selected field"), "Held fields and context must fit narrow and normal layouts.");
    }
    select_held_field(view, "text1");
    view.key('\r');

    require(view.render(30, 120).prompt.contains("first") && !view.render(30, 120).prompt.contains("\"first\""), "String editors must prefill plain text without JSON quotes.");

    view.key(27);
    set_held_field(view, "text1", "new \"text\" é");
    set_held_field(view, "text2", "another line");
    set_held_field(view, "isFrontText", "true");

    const auto edited = *fixture.queue.edited();

    require(edited.payload[8] == byte{1} && std::equal(packet.payload.begin(), packet.payload.begin() + 8, edited.payload.begin()), "Sequential text and boolean edits must preserve packed location bytes.");
    require(
        fixture.queue.head() &&
        fixture.output.empty() &&
        contains_line(view.render(30, 120).primary.lines, "[modified]"),
        "Edits must stay local and visibly marked."
    );

    view.key('c');

    require(contains_line(view.render(40, 120).primary.lines, "text1:") && contains_line(view.render(40, 120).primary.lines, "text2:"), "Comparison must retain both sequential modifications.");

    view.key('c');
    select_held_field(view, "text1.length");

    const auto before = fixture.commands.size();
    view.key('\r');

    require(
        !view.input_active() &&
        fixture.commands.size() == before &&
        !view.render(30, 120).message.empty(),
        "Structural length fields must explain why they cannot be edited."
    );

    select_held_field(view, "text1");
    view.key('\r');

    require(fixture.queue.edit_field(42, "text2=\"external\"").has_value(), "A concurrent local revision must be representable.");

    view.key('\r');

    require(!view.input_active() && fixture.commands.size() == before, "A stale typed editor must not apply after the held revision changes.");

    view.key('r');

    require(!fixture.queue.edited(), "Reset must restore all original fields.");

    view.key('\r');
    view.refresh(3);
    view.key('\r');

    require(fixture.commands.size() == before + 1, "Changing sessions must cancel the pending value editor without applying it.");
}

void test_interactive_numeric_enum_and_bits() {
    for (const bool enumeration : {false, true}) {
        HeldPacketFixture fixture;
        const PacketContext context{C2S.protocol_version, ProtocolState::Play, enumeration ? PacketDirection::ServerToClient : C2S.direction};
        MinecraftPacket packet = enumeration ? MinecraftPacket{0x0a, {byte{1}, byte{0}}} : MinecraftPacket{0x1d, vector<byte>(25)};

        if (!enumeration) {
            packet.payload.back() = byte{0x82};
        }
        require(fixture.queue.arm(context.direction, packet.identifier, std::nullopt).has_value(), "Typed fixture must arm.");

        fixture.queue.offer(packet, context, 42, {byte{1}}, fixture.now);

        TuiInterception view(fixture.access());

        view.refresh(2);

        if (enumeration) {
            select_held_field(view, "difficulty");

            require(contains_line(view.render(30, 120).secondary.lines, "hard"), "Enum editors must expose schema-provided named choices.");

            set_held_field(view, "difficulty", "hard");

            require(fixture.queue.edited()->payload == vector<byte>{byte{3}, byte{0}}, "Named enum input must use the existing encoder and preserve other fields.");
        } else {
            select_held_field(view, "x");
            view.key('\r');
            view.key(21);

            for (const auto value : string("nan")) {
                view.key(value);
            }

            view.key('\r');

            require(view.input_active() && !fixture.queue.edited(), "Invalid numeric input must remain correctable without changing bytes.");

            view.key(27);
            set_held_field(view, "x", "101.5");
            set_held_field(view, "flags.onGround", "true");

            require(fixture.queue.edited()->payload.back() == byte{0x83}, "Nested bitfield editing must preserve reserved and neighboring bits.");
        }
        select_held_field(view, enumeration ? "difficulty" : "x");
        view.key('\r');

        const auto count = fixture.commands.size();
        fixture.queue.disable();
        view.key('\r');

        require(!view.input_active() && fixture.commands.size() == count, "Releasing a hold must cancel its pending typed editor.");
    }
}

void test_nested_array_field_editing() {
    const auto catalog = m1tmc::packet_catalog(C2S.protocol_version);
    const auto entry = std::find_if(catalog.begin(), catalog.end(), [](const auto& item) {
        return item.name == "window_click" && item.context.direction == C2S.direction;
    });

    require(entry != catalog.end(), "The nested fixture must use a catalog-defined packet.");

    const MinecraftPacket packet{
        entry->identifier,
        {byte{1}, byte{1}, byte{0}, byte{16}, byte{0}, byte{0}, byte{1}, byte{0}, byte{16}, byte{0}, byte{1}, byte{0x90}, byte{7}, byte{2}, byte{0}, byte{0}}
    };
    HeldPacketFixture fixture;

    require(fixture.queue.arm(C2S.direction, packet.identifier, std::nullopt).has_value(), "The nested fixture must arm.");

    fixture.queue.offer(packet, C2S, 42, {byte{1}}, fixture.now);

    TuiInterception view(fixture.access());

    view.refresh(2);
    set_held_field(view, "changedSlots[0].location", "17");

    auto expected = packet.payload;
    expected[8] = byte{17};

    require(fixture.queue.edited()->payload == expected, "Array field paths must reach the existing encoder without changing unrelated bytes.");

    select_held_field(view, "changedSlots.length");

    const auto count = fixture.commands.size();
    view.key('\r');

    require(!view.input_active() && fixture.commands.size() == count, "Structural array counts must remain read-only.");

    view.key('d');

    require(fixture.queue.head().has_value(), "Drop must require confirmation even after typed edits.");

    view.key('\r');

    require(!fixture.queue.head(), "Confirmed Drop must resolve the edited hold through the existing control layer.");
}

void test_field_prompt_preserves_unicode_at_the_viewport_edge() {
    for (const auto& [character, columns] : std::vector<std::pair<string, std::size_t>>{{"é", 80}, {"界", 81}}) {
        HeldPacketFixture fixture;
        fixture.hold(42);

        TuiInterception view(fixture.access());

        view.refresh(2);
        view.open();
        view.key('E');

        const auto expression = character + string(71, 'x');

        for (const unsigned char value : expression) {
            view.paste_character(value);
        }

        const auto page = view.render(24, columns);

        require(page.prompt == "Field: " + expression + '_', "Field prompts must fit terminal columns without splitting UTF-8 or discarding characters that fit.");
        require(fixture.commands.empty() && fixture.queue.head(), "Rendering an unfinished field edit must not issue interception commands or release traffic.");
    }
}

void test_held_grid_edits() {
    for (const auto policy : {m1tmc::InterceptionPolicy::SelectedOnly, m1tmc::InterceptionPolicy::PreserveOrder}) {
        HeldPacketFixture fixture;

        require(fixture.queue.arm(C2S.direction, 0x34, std::nullopt, policy).has_value(), "A manual hold must arm with either policy.");

        fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}}, fixture.now);

        TuiInterception view(fixture.access());

        view.refresh(2);
        view.open();
        m1tmc::TuiByteInspector inspector;

        require(view.open_bytes(inspector), "Held packets must open in the shared writable byte viewer.");

        inspector.offset = 1;
        inspector.key('e');
        inspector.key('0');
        inspector.key('5');

        require(fixture.commands.empty() && !fixture.queue.edited(), "Working hex edits must remain local to the editor until Apply.");

        const auto revision = fixture.queue.revision();
        inspector.key(19);

        require(
            fixture.queue.head() &&
            fixture.queue.edited()->payload == vector<byte>{byte{0}, byte{5}} &&
            fixture.output.empty() &&
            fixture.commands.size() == 1 &&
            fixture.commands.back().expected_revision == revision,
            "Apply must use the held sequence and revision without forwarding or dropping traffic."
        );

        inspector.key('e');
        inspector.offset = 1;
        inspector.key('0');
        inspector.key('9');
        inspector.key(19);

        require(inspector.input_active() && fixture.queue.edited()->payload.back() == byte{5}, "Invalid known-packet edits must retain the working grid and previous valid edit.");

        inspector.key(27);
        inspector.key('e');

        require(fixture.queue.reset(42).has_value(), "The held reset fixture must succeed.");

        inspector.key(19);

        require(fixture.queue.head() && !fixture.queue.edited(), "Stale revisions must never overwrite a reset held packet.");

        inspector.refresh();

        require(!inspector.visible, "A reset must invalidate a stale held editor.");
        require(view.open_bytes(inspector), "A current held packet must reopen after reset.");

        inspector.key('e');
        fixture.queue.disable();
        inspector.refresh();

        require(!inspector.visible && !inspector.input_active(), "Release or disconnect must cancel held grid editing.");
    }

    HeldPacketFixture timed;
    timed.hold(42);
    m1tmc::TuiByteInspector inspector;

    require(inspector.open_held(2, timed.snapshot(2), timed.access()), "A timed held packet must open for grid editing.");

    inspector.key('e');
    inspector.key('f');
    timed.now += milliseconds(31000);
    inspector.key(19);
    inspector.refresh();

    require(
        !inspector.visible &&
        !timed.queue.head() &&
        timed.output == vector<byte>{byte{1}, byte{2}} &&
        timed.commands.empty(),
        "Timeout must cancel grid editing and forward unchanged through the existing fail-open path."
    );

    HeldPacketFixture disconnected;
    disconnected.hold(43);

    require(inspector.open_held(2, disconnected.snapshot(2), disconnected.access()), "A second held source must open independently.");

    inspector.key('e');
    disconnected.active = false;
    inspector.refresh();

    require(!inspector.visible && disconnected.commands.empty(), "Disconnect must cancel the editor without issuing a stale edit command.");
}

void test_arm_and_inspect() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open(&SELECTED);

    require(fixture.commands.empty() && !fixture.queue.armed(), "Opening Intercept must not change traffic.");

    view.key('a');

    require(view.input_active() && contains_line(render_test_page(view.render(24, 120), 120, 24), "c2s 0x34 unlimited"), "Selected packet must prefill a reviewable rule.");

    view.key(27);

    require(!view.input_active() && fixture.commands.empty(), "Cancelling the rule must not arm it.");

    view.key('a');
    view.key('\n');

    require(fixture.commands.size() == 1 && fixture.queue.armed(), "Enter should arm exactly once.");
    require(view.render(24, 120).message.empty(), "An armed snapshot must replace the earlier arming notice.");
    require(
        fixture.commands.back().identifier == 52 &&
        fixture.commands.back().hold_mode == m1tmc::InterceptionHoldMode::UntilReleased &&
        fixture.commands.back().direction == C2S.direction,
        "Rule must preserve selector and timeout."
    );

    view.key('a');
    view.key('\n');

    require(view.render(24, 120).message == "One-shot interception enabled.", "Repeated rule feedback must stay operational and concise.");

    fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}, byte{2}}, fixture.now);
    view.refresh(2);

    const auto screen = render_test_page(view.render(24, 120), 120, 24);

    require(
        contains_line(screen, "HELD") &&
        contains_line(screen, "sequence 42") &&
        contains_line(screen, "slotId = 7"),
        "Panel must show the held outgoing packet and decoded fields."
    );
    require(
        !contains_line(screen, "frames") &&
        contains_line(screen, "Hold until released") &&
        contains_line(screen, "Hold selected packet only"),
        "Selective holds must expose their actual duration and policy without ordered-buffer counters."
    );

    auto page = view.render(24, 120);

    require(
        page.action_toolbar &&
        page.sections.empty() &&
        std::any_of(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.key == 'f' && action.enabled && action.primary; }) &&
        std::any_of(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.key == 'd' && action.dangerous; }),
        "Held actions must use the bottom toolbar with a primary Forward and distinct Drop control."
    );
    require(page.message.empty(), "A held snapshot must not retain an obsolete arming instruction.");

    auto inspected = view.inspection_packet();

    require(inspected && inspected->sequence == 42, "Byte inspection must use the held packet, not the live list selection.");

    inspected->packet.payload[1] = byte{1};

    require(view.inspection_packet()->packet.payload[1] == byte{7}, "Inspection snapshots must own their bytes.");

    view.close();

    require(!view.visible && fixture.queue.head(), "Leaving the panel must not release the hold.");
}

void test_catalog_target_selection() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());
    const vector<m1tmc::SessionSnapshot> sessions{{2, ProtocolState::Play, C2S.protocol_version, true, true}};
    view.refresh_browser(sessions, 2);
    view.open(&SELECTED);

    auto page = view.render(30, 120);

    require(
        page.primary.selectable &&
        contains_line(page.primary.lines, "held_item_slot") &&
        fixture.commands.empty(),
        "The browser must use catalog names and prepare the F1 packet without arming."
    );

    view.key('/');

    for (const auto value : string("keep_alive")) {
        view.key(value);
    }

    view.key('\r');
    view.key('d');
    view.key('d');
    page = view.render(30, 120);

    require(
        page.primary.lines.size() == 1 &&
        page.primary.lines.front().contains("s2c") &&
        page.primary.lines.front().contains("keep_alive"),
        "Search and direction filtering must select the server-to-client catalog definition."
    );

    const auto target = m1tmc::parse_interception_rule(page.secondary.lines[0].substr(string("Prepared target: ").size()) + " 5000");

    require(target && fixture.commands.empty(), "Searching and highlighting a target must not arm interception.");

    view.key('\r');

    require(fixture.commands.empty() && view.input_active(), "Arm must first review the prepared selector.");

    const auto review = view.render(30, 120);

    require(std::any_of(review.actions.begin(), review.actions.end(), [](const auto& action) {
                return action.label == "Enter Hold next matching packet" && action.dangerous;
            }),
            "The actual arming action must carry the consequential-action style.");

    view.key('\r');

    require(
        fixture.commands.size() == 1 &&
        fixture.commands.back().direction == PacketDirection::ServerToClient &&
        fixture.commands.back().identifier == target->identifier &&
        fixture.queue.armed(),
        "Explicit confirmation must arm the catalog packet through the control layer."
    );

    view.key('C');
    view.navigate(3);
    page = view.render(30, 120);

    require(
        contains_line(page.secondary.lines, "Enabled for s2c") &&
        contains_line(page.secondary.lines, "Browsing leaves the enabled rule unchanged") &&
        fixture.commands.size() == 1,
        "A newly highlighted target must remain distinct from the unchanged armed rule."
    );

    for (const size_t width : {80, 120, 160}) {
        page = view.render(30, width);

        const auto lines = render_test_page(page, width, 30);

        require(contains_line(lines, "Known packet types") && contains_line(lines, "Active interception"), "Both browser and interception settings must remain visible.");

        for (const auto& line : lines) {
            require(screen_width(line) < width, "Interception layout must fit the terminal width.");
        }
    }

    view.key('x');
    view.key('\r');

    require(!fixture.queue.armed(), "Disable must keep its existing confirmation and control command.");

    view.key('a');

    auto changed = sessions;
    changed.front().protocol = 769;
    view.refresh_browser(changed, 2);

    require(!view.input_active() && fixture.commands.size() == 2, "A protocol change must cancel pending arm input without executing it.");

    fixture.active = false;
    view.refresh_browser({}, {});
    page = view.render(24, 80);

    require(!page.primary.selectable && contains_line(page.primary.lines, "known protocol"), "Missing sessions must not show stale packet definitions as available targets.");

    view.key('\r');

    require(fixture.commands.size() == 2, "Unavailable interception must never issue an arm command.");
}

void test_catalog_search_requires_complete_input() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());
    view.refresh_browser({{2, ProtocolState::Play, C2S.protocol_version, true, true}}, 2);
    view.open(&SELECTED);

    const auto original_rows = view.render(30, 120).primary.lines;

    for (const auto& query : {string(65, 'a'), string("keep_alive\xc3"), string("keep_alive\xff")}) {
        view.key('/');

        for (const unsigned char value : query) {
            view.paste_character(value);
        }

        view.key('\r');

        require(view.input_active() && view.render(30, 120).primary.lines == original_rows, "Overflow, incomplete UTF-8 and invalid UTF-8 must leave the catalog search open and its applied filter unchanged.");

        view.key(21);

        for (const auto value : string("keep_alive")) {
            view.key(value);
        }

        view.key('\r');

        require(!view.input_active() && contains_line(view.render(30, 120).primary.lines, "keep_alive"), "Clearing failed input must allow a complete search to be applied.");

        view.key('C');
    }
    require(fixture.commands.empty(), "Editing a search must never arm interception.");
}

void test_hold_mode_controls() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open(&SELECTED);

    require(contains_line(view.render(24, 120).secondary.lines, "Hold until released"), "F3 must prefer unlimited holds for interactive inspection.");

    view.key('H');

    require(contains_line(view.render(24, 120).secondary.lines, "Timed hold"), "The hold-mode action must select a real timed hold.");

    view.key('H');
    view.key('R');

    require(view.select_rule_row(3) && contains_line(view.render(24, 120).primary.lines, "Timed hold"), "The structured mode row must select timed interception without arming.");

    view.key('H');
    view.key('a');
    fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}}, fixture.now);
    fixture.now += milliseconds(60000);
    view.refresh(2);

    auto page = view.render(24, 120);

    require(contains_line(page.status, "Hold until released") && !contains_line(page.status, "auto-forward in"), "Unlimited held packets must show no artificial countdown.");
    require(page.actions.front().enabled, "Forward and editing actions must remain enabled without a countdown.");

    view.key('e');
    view.key(21);
    view.key('0');
    view.key('0');
    view.key('0');
    view.key('5');
    view.key('\r');

    require(fixture.queue.edited().has_value(), "Unlimited held packets must remain editable after thirty seconds.");

    view.key('f');
    view.key('\r');

    require(!fixture.queue.head(), "Explicit Forward must release the unlimited hold after confirmation.");
}

void test_policy_controls() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open(&SELECTED);

    require(contains_line(view.render(30, 120).secondary.lines, "Hold selected packet only"), "New interactive targets must default to selected-only holding.");

    view.key('P');

    require(contains_line(view.render(30, 120).secondary.lines, "Hold in order"), "The policy control must offer ordered interception independently of duration.");

    view.key('a');
    view.key('\r');

    require(fixture.queue.policy() == m1tmc::InterceptionPolicy::PreserveOrder && fixture.queue.hold_mode() == m1tmc::InterceptionHoldMode::UntilReleased, "Arming must bind both policy and duration through the existing control layer.");

    view.key('P');

    auto page = view.render(30, 120);

    require(
        fixture.queue.policy() == m1tmc::InterceptionPolicy::PreserveOrder &&
        contains_line(page.status, "Hold in order") &&
        contains_line(page.secondary.lines, "Hold selected packet only"),
        "Changing a prepared policy must not alter the active rule."
    );

    view.key('x');
    view.key('\r');
    view.key('a');
    view.key('\r');
    fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}}, fixture.now);
    view.refresh(2);

    for (const auto width : {80, 120, 160}) {
        page = view.render(30, width);

        const auto lines = render_test_page(page, width, 30);

        require(
            contains_line(lines, "Hold selected packet only") &&
            !contains_line(lines, "Held storage:") &&
            !contains_line(lines, "Buffer:"),
            "Selective holding must identify its policy without showing ordered-buffer capacity."
        );
    }
}

void test_confirmations() {
    for (const auto key : {'f', 'd', 'x'}) {
        HeldPacketFixture fixture;
        fixture.hold(42);

        TuiInterception view(fixture.access());

        view.refresh(2);
        view.open();
        view.key(key);

        require(view.input_active() && fixture.commands.empty(), "Release must require explicit confirmation.");
        require(contains_line(render_test_page(view.render(24, 160), 160, 24), "packet sequence 42"), "Confirmation must identify the reviewed packet without exposing an internal session number.");

        view.key(27);

        require(fixture.queue.head() && fixture.commands.empty(), "Esc must cancel without releasing or dropping.");

        view.key(key);
        view.key('\r');
        view.key('\n');

        require(fixture.commands.size() == 1 && !fixture.queue.head(), "Enter must execute exactly one action.");
        require(fixture.commands.front().sequence == 42, "Release must use the displayed held sequence automatically.");
        require(fixture.commands.front().expected_revision.has_value(), "Held decisions must pass the reviewed edit revision to the engine.");
        require(fixture.output == (key == 'd' ? vector<byte>{byte{2}} : vector<byte>{byte{1}, byte{2}}), "Drop must remove only the head; forwarding and disable must preserve all frames.");
    }
}

void test_policy_specific_decisions() {
    for (const auto policy : {m1tmc::InterceptionPolicy::SelectedOnly, m1tmc::InterceptionPolicy::PreserveOrder}) {
        for (const auto key : {'f', 'd', 'x'}) {
            HeldPacketFixture fixture;

            require(fixture.queue.arm(C2S.direction, 0x34, std::nullopt, policy).has_value(), "The decision fixture must arm its selected policy.");

            fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}}, fixture.now);
            fixture.queue.offer(MinecraftPacket{99, {}}, C2S, 43, {byte{2}}, fixture.now);

            require(fixture.queue.edit(42, {byte{0}, byte{5}}).has_value(), "A reviewed local edit must be valid.");

            TuiInterception view(fixture.access());

            view.refresh(2);
            view.open();
            view.key(key);

            const auto page = view.render(30, 120);

            require(page.secondary.title == "Review decision" && fixture.commands.empty(), "Opening a decision must review its effect and execute nothing.");

            if (policy == m1tmc::InterceptionPolicy::SelectedOnly) {
                require(contains_line(page.secondary.lines, "None are queued for release") && !contains_line(page.status, "Buffer:"), "Selective confirmation must describe independently continuing traffic rather than releasing a queue.");
            } else {
                require(contains_line(page.secondary.lines, "Later buffered packets will be released unchanged") && contains_line(page.status, "Buffer:"), "Ordered confirmation must identify buffered following traffic and its capacity.");
            }
            if (key == 'x') {
                require(contains_line(page.secondary.lines, "Local edits will be discarded"), "Disable must disclose that it forwards originals and discards edits.");
            }

            view.key(27);

            require(fixture.commands.empty() && fixture.queue.head(), "Cancel must preserve the held packet and its edit.");

            view.key(key);
            view.key('\r');

            require(fixture.commands.size() == 1 && !fixture.queue.head(), "Confirm must execute exactly one reviewed decision.");

            if (key == 'd') {
                require(fixture.output == (policy == m1tmc::InterceptionPolicy::SelectedOnly ? vector<byte>{} : vector<byte>{byte{2}}), "Drop must release only the following traffic actually buffered by its policy.");
            } else if (key == 'x') {
                require(fixture.output == (policy == m1tmc::InterceptionPolicy::SelectedOnly ? vector<byte>{byte{1}} : vector<byte>{byte{1}, byte{2}}), "Disable must forward the held original and any actual ordered followers.");
            }
        }
    }
}

void test_replaced_rule_review() {
    HeldPacketFixture fixture;

    require(fixture.queue.arm(C2S.direction, 0x34, std::nullopt).has_value(), "The initial rule must arm.");

    TuiInterception view(fixture.access());

    view.refresh(2);
    view.key('x');
    fixture.queue.disable();

    require(fixture.queue.arm(C2S.direction, 0x35, std::nullopt).has_value(), "A replacement rule must arm.");

    view.key('\r');

    require(
        fixture.commands.empty() &&
        fixture.queue.armed() &&
        fixture.queue.identifier() == 0x35,
        "An obsolete Disable confirmation must not disable a different replacement target."
    );

    vector<m1tmc::SessionSnapshot> sessions{{2, ProtocolState::Play, C2S.protocol_version, true, true}};
    sessions.front().protocol_generation = 1;
    view.refresh_browser(sessions, 2);
    view.key('a');
    sessions.front().protocol_generation = 2;
    view.refresh_browser(sessions, 2);

    require(!view.input_active() && fixture.commands.empty(), "A protocol-generation change must cancel rule review even when the protocol number is unchanged.");
}

void test_unchanged_local_payload() {
    HeldPacketFixture fixture;
    fixture.hold(42);

    require(fixture.queue.edit(42, SELECTED.packet.payload).has_value(), "An unchanged local edit must remain valid.");

    TuiInterception view(fixture.access());

    view.refresh(2);

    const auto page = view.render(30, 120);

    require(std::any_of(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.label == "f Forward original"; }), "Saving identical bytes must not claim that the held payload was modified.");

    view.key('f');

    require(view.render(30, 120).prompt.contains("FORWARD ORIGINAL") && fixture.commands.empty(), "Review must describe unchanged payload content while leaving the explicit release pending.");
}

void test_stale_confirmations() {
    for (int change = 0; change < 4; ++change) {
        HeldPacketFixture fixture;
        fixture.hold(42);

        TuiInterception view(fixture.access());

        view.refresh(2);
        view.open();
        view.key('d');

        if (change == 0) {
            fixture.now += milliseconds(30000);
        }
        if (change == 1) {
            fixture.queue.clear();
            fixture.hold(99);
        }
        if (change == 2) {
            fixture.active = false;
        }
        if (change == 3) {
            view.refresh(3);
        }

        view.key('\n');

        require(fixture.commands.empty(), "Timeout, replacement, closure, or session switch must cancel a stale confirmation even before a render tick.");
        require(!view.input_active(), "Stale confirmation must leave input mode.");

        if (change == 1) {
            require(fixture.queue.head()->sequence == 99, "Stale drop must not affect a newer held packet.");
        }
    }
}

void test_disable_confirmation_during_match() {
    HeldPacketFixture fixture;

    require(fixture.queue.arm(C2S.direction, 52, milliseconds(30000)).has_value(), "Fixture should arm.");

    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open();
    view.key('x');

    require(view.input_active(), "Disarming a waiting rule requires confirmation.");

    fixture.queue.offer(SELECTED.packet, C2S, 42, {byte{1}}, fixture.now);
    view.key('\n');

    require(fixture.commands.empty() && fixture.queue.head(), "A hold arriving during disable confirmation must not be silently released.");
}

void test_rule_input_and_missing_sessions() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(1);
    view.open();
    view.key('a');
    view.key('f');

    require(!view.input_active() && fixture.commands.empty(), "Unavailable sessions must reject actions.");

    view.refresh(2);
    view.key('a');
    view.key(21);

    for (const auto value : string("s2c 0x0a 99")) {
        view.paste_character(value);
    }

    view.key('\n');

    require(view.input_active() && fixture.commands.empty(), "Invalid rules must stay editable without backend calls.");

    view.key(21);

    for (const auto value : string("s2c 0x0a 5000")) {
        view.paste_character(value);
    }

    view.paste_character('\n');

    require(fixture.commands.empty(), "Pasted newline must not arm a rule.");

    view.key('\n');

    require(fixture.queue.armed() && fixture.queue.direction() == PacketDirection::ServerToClient, "Manual rule must support the opposite direction.");

    view.key('x');

    const auto calls = fixture.commands.size();
    view.paste_character('\n');

    require(fixture.commands.size() == calls, "Pasting must never confirm a release or disable.");

    view.key('\n');

    require(!fixture.queue.armed(), "Explicit disable should disarm a waiting rule.");

    view.scroll(10000);

    require(render_test_page(view.render(10, 40), 40, 10).size() == 1, "Small terminals must show the shared resize message.");
}

void test_structured_rule_setup() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open(&SELECTED);
    view.key('R');

    auto page = view.render(24, 80);

    require(
        view.input_active() &&
        page.primary.compact &&
        page.primary.lines.size() == 5 &&
        fixture.commands.empty(),
        "Opening rule controls must show focused local settings without arming."
    );
    require(contains_line(page.primary.lines, "0x34") && contains_line(page.primary.lines, "Hold until released"), "Structured settings must preserve the selected packet and timeout.");

    view.key('d');
    view.key('I');
    view.key(21);

    for (const auto value : string("0x0a")) {
        view.paste_character(value);
    }

    view.paste_character('\n');

    require(fixture.commands.empty(), "Pasted rule fields must never arm a rule.");

    view.key('\r');
    view.key('T');
    view.key(21);
    view.paste_character('9');
    view.paste_character('9');
    view.key('\r');

    require(
        view.input_active() &&
        fixture.commands.empty() &&
        !fixture.queue.armed(),
        "Invalid timeouts must stay editable without backend calls."
    );

    view.key(21);

    for (const auto value : string("5000")) {
        view.paste_character(value);
    }

    view.key('\r');
    view.paste_character('a');

    require(fixture.commands.empty(), "Saving settings and pasting an action key must not arm interception.");

    view.key('a');

    require(
        fixture.commands.size() == 1 &&
        fixture.commands.front().direction == PacketDirection::ServerToClient &&
        fixture.commands.front().identifier == 10 &&
        fixture.commands.front().timeout_ms == 5000 &&
        fixture.queue.armed(),
        "Arm once must submit the reviewed direction, identifier and timeout through the existing parser."
    );

    view.key('R');
    view.key('I');
    view.key(27);

    require(view.input_active(), "Esc from one setting must return to the rule controls.");

    view.key(27);

    require(
        !view.input_active() &&
        fixture.queue.armed() &&
        fixture.commands.size() == 1,
        "Cancelling local rule controls must leave an existing rule untouched."
    );
}

void test_rule_controls_cancel_when_state_changes() {
    for (const bool disconnect : {false, true}) {
        HeldPacketFixture fixture;
        TuiInterception view(fixture.access());

        view.refresh(2);
        view.open(&SELECTED);
        view.key('R');

        if (disconnect) {
            fixture.active = false;
        } else {
            fixture.hold(42);
        }

        view.key('a');

        require(!view.input_active() && fixture.commands.empty(), "A hold or disconnect during setup must cancel pending rule configuration without a command.");
        require(disconnect || fixture.queue.head()->sequence == 42, "Rule configuration must not resolve a packet that arrived while settings were open.");
    }
}

void test_rule_controls_require_explicit_values() {
    HeldPacketFixture fixture;
    TuiInterception view(fixture.access());

    view.refresh(2);
    view.open();
    view.key('R');
    view.key('a');

    require(fixture.commands.empty() && !fixture.queue.armed(), "A missing packet ID must not reinterpret the timeout as a packet selector.");

    view.key('I');
    view.key('\r');

    require(view.input_active() && fixture.commands.empty(), "An empty packet ID must remain a focused setting.");

    for (const auto value : string("0x34 5000")) {
        view.paste_character(value);
    }

    view.key('\r');

    require(fixture.commands.empty() && !fixture.queue.armed(), "A single setting must not accept extra rule arguments.");

    view.key(21);

    for (const auto value : string("0x34")) {
        view.paste_character(value);
    }

    view.key('\r');
    view.key('T');
    view.key(21);
    view.key('\r');

    require(view.input_active() && fixture.commands.empty(), "An empty timeout must not silently save an invisible default.");

    view.key(27);
    view.key('a');

    require(
        fixture.commands.size() == 1 &&
        fixture.commands.front().identifier == 52 &&
        fixture.commands.front().timeout_ms == 5000,
        "Cancelling an empty timeout edit must preserve the last visible default for explicit arming."
    );
}

}

int main() {
    const vector<byte> bytes{byte{0}, byte{0xAF}, byte{0xFF}};

    require(m1tmc::encode_packet_hex(bytes) == "00afff" && *m1tmc::parse_packet_hex("00 Af FF") == bytes, "Hex editing must round-trip mixed-case byte pairs.");
    require(m1tmc::parse_packet_hex("-")->empty() && m1tmc::parse_packet_hex("")->empty(), "Empty payloads must be representable.");
    require(
        !m1tmc::parse_packet_hex("0") &&
        !m1tmc::parse_packet_hex("zz") &&
        !m1tmc::parse_packet_hex(string(131074, '0')),
        "Hex editing must reject malformed and oversized payloads."
    );

    test_oversized_input_requires_explicit_clearing();
    test_release_status_preserves_the_written_packet_identity();
    test_held_editing();
    test_interactive_held_fields();
    test_interactive_numeric_enum_and_bits();
    test_nested_array_field_editing();
    test_field_prompt_preserves_unicode_at_the_viewport_edge();
    test_held_grid_edits();
    test_arm_and_inspect();
    test_catalog_target_selection();
    test_catalog_search_requires_complete_input();
    test_hold_mode_controls();
    test_policy_controls();
    test_confirmations();
    test_policy_specific_decisions();
    test_replaced_rule_review();
    test_unchanged_local_payload();
    test_stale_confirmations();
    test_disable_confirmation_during_match();
    test_rule_input_and_missing_sessions();
    test_structured_rule_setup();
    test_rule_controls_cancel_when_state_changes();
    test_rule_controls_require_explicit_values();
}
