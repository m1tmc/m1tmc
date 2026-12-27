// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/workspaces/CaptureBrowser.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::type_keys;
using m1tmc::test::contains_line;
using m1tmc::test::mouse_at;
using m1tmc::test::screen_lines;

using m1tmc::CaptureBrowser;
using m1tmc::CaptureIndex;
using nlohmann::json;
using std::string;
using std::string_view;
using std::vector;

struct CaptureFileFixture {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("m1tmc-browser-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".jsonl");

    ~CaptureFileFixture() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    void write(string_view data) {
        std::ofstream output(path, std::ios::binary);
        output << data;
    }
};

json packet(string session, int sequence, bool full = true) {
    json record{
        {"schema_version", 3},
        {"payload_mode", full ? "full" : "metadata"},
        {"event", "play_packet_processed"},
        {"session_id", session},
        {"sequence", sequence},
        {"timestamp_unix_us", 100},
        {"elapsed_us", 10},
        {"dropped_events_before", 0},
        {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8},
        {"state", "play"},
        {"direction", "client_to_server"},
        {"processing_status", "ok"},
        {"transform", {{"action", "pass"}, {"rules", json::array()}}},
        {"original", {{"id", 52}, {"payload_size", 2}}},
        {"result", {{"ref", "original"}}}
    };
    if (full) {
        record["original"]["payload_hex"] = "0005";
    }

    return record;
}

void click(CaptureBrowser& browser, const string& frame, string_view label) {
    auto pressed = mouse_at(frame, label, 0);
    auto released = pressed;
    released.back() = 'm';

    auto view = browser.view();

    view.escape(pressed);
    view.escape(released);
}

void test_index_locations() {
    CaptureFileFixture file;
    const auto first = packet("first", 1).dump();
    const auto second = packet("second", 1, false).dump();
    file.write(first + "\r\n{broken}\n" + second);

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Capture index must open.");
    require(
        index.entries().size() == 2 &&
        index.stats().invalid == 1 &&
        index.sessions().size() == 2,
        "Index must preserve sessions and count corrupt records."
    );

    const auto loaded = index.load(1);

    require(
        loaded &&
        loaded->session == "second" &&
        !loaded->original->payload,
        "Seek must recover the last record without a newline after an invalid line."
    );
    require(index.entries()[1].location.line == 3 && index.entries()[1].location.offset == first.size() + 11, "Location must include CRLF and invalid record bytes.");
    require(index.load(0)->original->payload->size() == 2, "Backward seeks must still resolve full bytes.");

    CaptureIndex limited(file.path, 1);

    require(
        limited.open().has_value() &&
        limited.limited() &&
        limited.entries().size() == 1 &&
        limited.stats().records == 2,
        "Index limits must be explicit while scanning statistics remain complete."
    );

    require(std::ranges::any_of(limited.problems(), [](const auto& problem) { return problem.contains("1 records / 1024 sessions"); }), "A custom index budget must report its actual record bound rather than the desktop default.");

    auto changed = packet("first", 1);
    changed["original"]["payload_hex"] = "0008";
    file.write(changed.dump() + "\r\n{broken}\n" + second);

    require(!index.load(0), "Same-sized changes must not silently invalidate the index.");

    file.write("");

    require(!index.load(1), "Truncated indexed files must fail cleanly.");
}

void test_lifecycle_index_entries() {
    CaptureFileFixture file;
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer};
    m1tmc::PlayPacketEventSource source;

    auto injected = source.make_event({52, {std::byte{0}, std::byte{5}}}, context);
    injected.injected = true;

    const auto delivered = source.make_delivery_event(injected.sequence, context, 52, true, "");
    auto released = source.make_interception_event(context, 52, injected.sequence, "forward_edited", 1, 4);
    released.interception->replacement = m1tmc::MinecraftPacket{52, {std::byte{0}, std::byte{8}}};

    const auto receipt = source.make_delivery_event(released.sequence, context, 52, false, "cancelled", injected.sequence);
    string data;

    for (const auto& event : {injected, delivered, released, receipt}) {
        data += m1tmc::serialize_play_packet_event_json(event) + '\n';
    }

    file.write(data);

    CaptureIndex index(file.path);

    require(index.open().has_value() && index.entries().size() == 4, "All lifecycle records must be indexed in file order.");

    const auto& entries = index.entries();

    require(
        CaptureIndex::event_name(entries[0].event) == "play_packet_injected" &&
        entries[0].payload_size == 2 &&
        entries[0].has_payload,
        "Injection entries must retain their original bytes."
    );
    require(
        CaptureIndex::event_name(entries[1].event) == "play_packet_delivery" &&
        entries[1].written &&
        !entries[1].has_payload,
        "Write receipts must retain their socket outcome without inventing a payload."
    );
    require(
        CaptureIndex::event_name(entries[2].event) == "play_packet_interception" &&
        entries[2].replacement_identifier == 52 &&
        entries[2].has_payload,
        "Release entries must retain the replacement selector and bytes."
    );
    require(
        CaptureIndex::event_name(entries[3].event) == "play_packet_interception_delivery" &&
        !entries[3].written &&
        !entries[3].has_payload,
        "Failed release receipts must remain separate lifecycle records."
    );

    m1tmc::CaptureAnalysis analysis;

    for (const auto& entry : entries) {
        analysis.add(entry.observation());
    }

    require(analysis.totals().injected == 1 && analysis.totals().bytes == 2, "Indexed replacement and receipt bytes must not be counted as additional packets.");
    require(index.load(2)->replacement->payload == released.interception->replacement->payload, "Indexed reload must recover the exact edited release payload.");
}

void test_browser_navigation() {
    CaptureFileFixture file;
    auto replacement = packet("second", 2);
    replacement["transform"]["action"] = "modify";
    replacement["result"] = {{"id", 52}, {"payload_size", 2}, {"payload_hex", "0008"}};
    file.write(packet("first", 1).dump() + "\n" + packet("second", 1, false).dump() + "\n" + replacement.dump() + "\n");

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Browser fixture must open.");

    CaptureBrowser browser(index, {});

    require(browser.match_count() == 3 && contains_line(screen_lines(browser.render(120, 40)), "OFFLINE CAPTURE"), "Browser must show all indexed records initially.");

    const auto compact = screen_lines(browser.render(80, 24));

    require(
        contains_line(compact, "Recorded packets") &&
        contains_line(compact, "Selected packet | original") &&
        contains_line(compact, "p Find bytes"),
        "A narrow capture must stack readable list/details panes and expose payload search."
    );

    browser.key('u');

    require(contains_line(screen_lines(browser.render(120, 40)), "Bytes |"), "Full capture bytes must open in the inspector.");

    browser.back();

    require(contains_line(screen_lines(browser.render(120, 40)), "OFFLINE CAPTURE"), "Escape must return from bytes to the list.");

    browser.navigate(1);
    browser.key('u');

    require(contains_line(screen_lines(browser.render(120, 40)), "Metadata only"), "Metadata must never become fabricated empty bytes.");

    browser.navigate(1);
    browser.key('v');
    browser.key('u');

    require(contains_line(screen_lines(browser.render(120, 40)), "offline result"), "Variant selection must inspect modified result bytes.");

    browser.back();
    browser.key('\n');

    require(contains_line(screen_lines(browser.render(120, 40)), "slotId: 8"), "Expanded details must decode both original and changed result.");

    browser.back();
    browser.key('\t');

    require(browser.match_count() == 1, "Tab must select the first session.");

    browser.key('\t');

    require(browser.match_count() == 2, "Tab must select the second session.");

    browser.key('\t');

    require(browser.match_count() == 3, "Tab must cycle back to all sessions.");

    browser.key('h');

    require(browser.match_count() == 0, "Hide must filter the selected packet type.");

    browser.key('x');

    require(browser.match_count() == 3, "Hidden types must be reversible.");

    browser.key('d');
    browser.key('d');

    require(browser.match_count() == 0, "Direction filter must apply.");

    browser.key('a');
    browser.key('/');
    type_keys(browser, "held_item\n");

    require(browser.match_count() == 3, "Name filters must match registry names.");

    browser.key('f');
    type_keys(browser, "0x26\n");

    require(browser.match_count() == 0, "Packet filters must combine with names.");

    browser.key('a');
    browser.key('s');

    require(contains_line(screen_lines(browser.render(120, 40)), "read-only"), "Offline send/edit keys must have no live action.");

    browser.key('?');

    require(contains_line(screen_lines(browser.render(120, 40)), "OFFLINE CAPTURE: no sockets"), "Help must explain offline mode.");

    browser.back();

    require(browser.key('q'), "q must request exit outside an editor.");
    require(screen_lines(browser.render(60, 10)).size() == 1, "Small terminals must have a resize message.");
}

void test_input_and_limits() {
    CaptureFileFixture file;
    file.write(packet("first", 1).dump());

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Input fixture must open.");

    CaptureBrowser browser(index, {});

    browser.key('f');
    type_keys(browser, "0x34");

    for (int count = 0; count < 130; ++count) {
        browser.paste(' ');
    }

    browser.key('\n');

    require(contains_line(screen_lines(browser.render(120, 40)), "Input exceeds"), "Oversized paste must not apply its truncated prefix.");

    browser.key(21);
    type_keys(browser, "0x26\n");

    require(browser.match_count() == 0, "Ctrl+U must recover from overflow.");

    browser.key('f');

    require(!browser.key('q'), "q in a filter must not exit the browser.");

    browser.back();
    browser.key('a');

    auto large = packet("first", 2);
    large["original"]["payload_size"] = 65537;
    large["original"]["payload_hex"] = string(65537 * 2, '0');
    file.write(large.dump());

    require(index.open().has_value(), "Large fixture must open.");

    CaptureBrowser large_browser(index, {});

    large_browser.key('u');

    require(contains_line(screen_lines(large_browser.render(120, 40)), "supports up to 64 KiB"), "Oversized byte-inspector payloads must explain the display limit.");

    const vector<string_view> args{"file", "--tui", "--packet", "0x34"};

    require(m1tmc::parse_capture_inspection_options(args)->tui, "TUI option must combine with filters.");

    const vector<string_view> invalid{"file", "--tui", "--details"};

    require(!m1tmc::parse_capture_inspection_options(invalid), "Conflicting text-output options must be rejected.");
}

void test_hidden_types_preserve_packet_context() {
    CaptureFileFixture file;
    auto login = packet("first", 1);
    login["state"] = "login";

    auto play = packet("first", 2);
    auto other_protocol = packet("second", 3);
    other_protocol["protocol"] = 769;

    auto other_direction = packet("first", 4);
    other_direction["direction"] = "server_to_client";
    file.write(login.dump() + '\n' + play.dump() + '\n' + other_protocol.dump() + '\n' + other_direction.dump());

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Mixed-context capture must open.");

    CaptureBrowser browser(index, {});

    browser.key('h');

    require(browser.match_count() == 3, "Hiding a type must preserve the same ID in other protocol states, versions and directions.");

    browser.key('x');

    require(browser.match_count() == 4, "Clearing hidden types must restore all packet contexts.");
}

void test_analysis_views() {
    CaptureFileFixture file;
    auto modified = packet("first", 2);
    modified["transform"]["action"] = "modify";
    modified["result"] = {{"id", 52}, {"payload_size", 2}, {"payload_hex", "0008"}};
    file.write(packet("first", 1).dump() + "\n" + modified.dump() + "\n" + packet("second", 1, false).dump());

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Analysis fixture must open.");

    CaptureBrowser browser(index, {});

    browser.key('i');

    require(contains_line(screen_lines(browser.render(160, 40)), "received=3") && contains_line(screen_lines(browser.render(160, 40)), "original_payload_bytes=6"), "TUI statistics must include metadata observations once.");

    browser.back();
    browser.key('p');
    type_keys(browser, "00 08\n");

    for (int tick = 0; tick < 10; ++tick) {
        screen_lines(browser.render(160, 40));
    }

    require(browser.match_count() == 1 && contains_line(screen_lines(browser.render(160, 40)), "unavailable 1"), "Hex search must separate missing bytes from nonmatches.");
    require(contains_line(screen_lines(browser.render(160, 40)), "Hex match: result payload offset 0"), "Selected matches must identify the result and offset.");

    browser.key('u');

    require(contains_line(screen_lines(browser.render(160, 40)), "offline result"), "Byte inspection must select the matched variant.");

    browser.back();
    browser.key('i');

    require(contains_line(screen_lines(browser.render(160, 40)), "received=1"), "Statistics must follow the hex-search result set.");

    browser.back();
    browser.key('w');

    for (int tick = 0; tick < 10; ++tick) {
        screen_lines(browser.render(160, 40));
    }

    require(browser.match_count() == 0, "Original-only scope must exclude result-only matches.");

    browser.key('a');

    require(browser.match_count() == 3, "Clear must remove the payload query too.");

    browser.key('p');
    type_keys(browser, "00\n");
    browser.back();

    require(contains_line(screen_lines(browser.render(160, 40)), "CANCELLED/PARTIAL"), "Cancelling a pending scan must label its incomplete results.");

    browser.key('i');

    require(contains_line(screen_lines(browser.render(160, 40)), "PARTIAL SEARCH"), "Partial search statistics must never appear complete.");

    browser.back();
    browser.key('a');
    browser.key('p');
    type_keys(browser, "xz\n");

    require(contains_line(screen_lines(browser.render(160, 40)), "requires hexadecimal"), "Invalid search input must remain editable.");

    browser.back();

    require(browser.match_count() == 3, "Rejected search input must not change active filters.");
}

void test_pinned_comparison() {
    CaptureFileFixture file;
    auto second = packet("second", 1);
    second["original"]["payload_hex"] = "0008";
    file.write(packet("first", 1).dump() + "\n" + second.dump() + "\n" + packet("third", 1, false).dump());

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Comparison fixture must open.");

    CaptureBrowser browser(index, {});

    browser.key('c');

    require(contains_line(screen_lines(browser.render(160, 40)), "Pin a baseline"), "Comparison needs an explicit baseline.");

    browser.key('b');
    browser.navigate(1);
    browser.key('c');

    require(contains_line(screen_lines(browser.render(160, 40)), "1 changed field") && contains_line(screen_lines(browser.render(160, 40)), "offset 1: 05 -> 08"), "Pinned baseline must compare against another session's packet.");

    browser.back();
    browser.key('	');
    browser.key('	');
    browser.key('c');

    require(contains_line(screen_lines(browser.render(160, 40)), "baseline L1 original") && contains_line(screen_lines(browser.render(160, 40)), "1 changed field"), "Session filtering must preserve the pinned snapshot.");

    browser.back();
    browser.key('a');
    browser.navigate(2);
    browser.key('c');

    require(contains_line(screen_lines(browser.render(160, 40)), "Equal lengths do not guarantee identical bytes"), "TUI comparison must explain missing metadata bytes.");

    browser.back();
    browser.key('B');
    browser.key('c');

    require(contains_line(screen_lines(browser.render(160, 40)), "Pin a baseline"), "Explicit clear must release the baseline.");
}

void test_semantic_byte_view() {
    CaptureFileFixture file;
    auto record = packet("first", 1);
    record["original"] = {{"id", 40}, {"payload_size", 11}, {"payload_hex", "000000e4c0001a30720101"}};
    file.write(record.dump());

    CaptureIndex index(file.path);

    require(index.open().has_value(), "Offline semantic fixture must open.");

    CaptureBrowser browser(index, {});
    const auto view = browser.view();
    browser.key('u');
    browser.key('f');
    view.escape("\x1b[B");

    auto screen = screen_lines(browser.render(80, 24));

    require(
        contains_line(screen, "Decoded field") &&
        contains_line(screen, "location.x = 915") &&
        contains_line(screen, "@4=c0") &&
        contains_line(screen, "{c0}"),
        "Offline captures must share field selection and packed-bit highlighting with live packets."
    );

    view.escape("\x1b[F");

    require(contains_line(screen_lines(browser.render(80, 24)), "Field: sequence"), "Offline End navigation must reach the final field.");

    view.escape("\x1b[H");

    require(contains_line(screen_lines(browser.render(80, 24)), "Field: status"), "Offline Home navigation must return to the first field.");

    browser.key('f');

    for (int index = 0; index < 4; ++index) {
        view.escape("\x1b[C");
    }
    screen = screen_lines(browser.render(80, 24));

    require(
        contains_line(screen, "Fields overlapping selection: 2") &&
        contains_line(screen, "location.x") &&
        contains_line(screen, "location.z"),
        "An offline shared byte must list all overlapping coordinate fields."
    );

    browser.key('n');

    require(contains_line(screen_lines(browser.render(80, 24)), "Field: location.z"), "Offline overlap navigation must select a different owner without changing the bytes.");

    browser.back();

    require(contains_line(screen_lines(browser.render(80, 24)), "OFFLINE CAPTURE") && index.load(0)->fields["original"]["payload_hex"] == "000000e4c0001a30720101", "Leaving semantic inspection must return to captures without modifying the record.");
}

void test_mouse_controls_and_large_lists() {
    CaptureFileFixture file;
    constexpr int RECORDS = 200;

    string data;

    for (int sequence = 1; sequence <= RECORDS; ++sequence) {
        data += packet("mouse", sequence).dump() + '\n';
    }

    file.write(data);

    CaptureIndex index(file.path);

    require(index.open().has_value(), "The multi-page capture must open.");

    CaptureBrowser browser(index, {});
    auto view = browser.view();
    auto frame = browser.render(80, 24);

    view.escape(mouse_at(frame, "u Bytes", 35));

    const auto hovered = browser.render(80, 24);

    require(hovered != frame && !contains_line(screen_lines(hovered), "Bytes |"), "Offline action buttons must highlight on hover without opening a view.");

    click(browser, hovered, "#2 ");
    frame = browser.render(80, 24);
    click(browser, frame, "u Bytes");

    const auto bytes = screen_lines(browser.render(80, 24));

    require(
        contains_line(bytes, "Bytes |") &&
        contains_line(bytes, "Value: 5") &&
        !contains_line(bytes, "No entries."),
        "The offline Bytes button must show the selected value in a compact pane without an empty second panel."
    );

    browser.back();
    browser.navigate(std::numeric_limits<int>::max());
    frame = browser.render(80, 24);

    require(contains_line(screen_lines(frame), "#200 "), "The final record must be reachable without rendering the whole indexed list.");

    browser.navigate(std::numeric_limits<int>::min());
    frame = browser.render(80, 24);

    require(contains_line(screen_lines(frame), "#1 "), "Navigation must clamp at the first indexed record.");

    click(browser, frame, "/ Name");
    type_keys(browser, string(90, 'a') + "tail");
    frame = browser.render(80, 24);

    require(contains_line(screen_lines(frame), "tail_"), "A long filter must keep its input cursor and latest characters visible.");

    click(browser, frame, "Esc Cancel");

    const auto valid = browser.render(80, 24);
    browser.render(40, 10);
    click(browser, valid, "u Bytes");

    require(!contains_line(screen_lines(browser.render(80, 24)), "Bytes |"), "A resize fallback must invalidate the offline browser's old controls.");

    std::ifstream saved(file.path, std::ios::binary);

    const string contents((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());

    require(contents == data, "Mouse navigation and inspection must preserve every byte of the capture file.");
}

void test_byte_viewport_mouse() {
    CaptureFileFixture file;
    auto record = packet("byte-scroll", 1);
    record["original"]["id"] = 32767;
    record["original"]["payload_size"] = 4096;

    string hex;

    for (int index = 0; index < 4096; ++index) {
        hex += "41";
    }

    record["original"]["payload_hex"] = hex;
    file.write(record.dump() + '\n');

    CaptureIndex index(file.path);

    require(index.open().has_value(), "The large-byte capture fixture must open.");

    CaptureBrowser browser(index, {});

    browser.key('u');

    auto frame = browser.render(120, 40);
    auto view = browser.view();

    view.escape(mouse_at(frame, "00000000", 65));
    frame = browser.render(120, 40);

    require(!contains_line(screen_lines(frame), "00000000") && contains_line(screen_lines(frame), "Payload offset 0"), "Capture bytes must scroll independently from the selected byte.");

    view.escape("\x1b[C");
    frame = browser.render(120, 40);

    require(contains_line(screen_lines(frame), "00000000") && contains_line(screen_lines(frame), "Payload offset 1"), "Keyboard movement must reveal a selected capture byte after scrolling.");

    click(browser, frame, "AAAAAAAA");

    require(contains_line(screen_lines(browser.render(120, 40)), "Payload offset 0 | selected 1 of 1 B"), "ASCII clicks in capture inspection must select the corresponding byte.");
}

}

int main() {
    test_index_locations();
    test_lifecycle_index_entries();
    test_browser_navigation();
    test_input_and_limits();
    test_hidden_types_preserve_packet_context();
    test_analysis_views();
    test_pinned_comparison();
    test_semantic_byte_view();
    test_mouse_controls_and_large_lists();
    test_byte_viewport_mouse();
}
