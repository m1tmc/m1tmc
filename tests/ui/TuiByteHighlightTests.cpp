// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/components/TuiByteInspector.hpp"

#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <charconv>
#include <functional>
#include <iostream>
#include <limits>
#include <set>

using m1tmc::PacketDirection;
using m1tmc::PacketHistoryEntry;
using m1tmc::ProtocolState;
using m1tmc::TuiByteInspector;
using m1tmc::TuiPage;
using m1tmc::TuiPageAreas;
using m1tmc::test::require;
using std::byte;
using std::size_t;
using std::string;
using std::vector;

namespace {

PacketHistoryEntry packet(size_t count) {
    PacketHistoryEntry result{1, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {32767, {}}, false};
    for (size_t index = 0; index < count; ++index) {
        result.packet.payload.push_back(static_cast<byte>(index % 26 + 'A'));
    }
    return result;
}

void check_highlights(TuiByteInspector& inspector, size_t rows, size_t columns, size_t edited_bytes, const std::function<bool(size_t)>& selected,
    bool draft = false, bool comparing = false, size_t original_bytes = 0) {
    const auto page = inspector.render(rows, columns);

    require(!page.primary.highlight_selected_row, "Byte selection must never invert the whole active row.");

    TuiPageAreas areas;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(static_cast<int>(columns - 1)), ftxui::Dimension::Fixed(static_cast<int>(rows)));
    ftxui::Render(screen, m1tmc::tui_page_body(page, columns - 1, rows, &areas));
    size_t checked = 0;
    for (int y = areas.primary.box.y_min; y <= areas.primary.box.y_max; ++y) {
        string line;
        for (int x = areas.primary.box.x_min; x <= areas.primary.box.x_max; ++x) {
            line += screen.PixelAt(x, y).character.empty() ? " " : screen.PixelAt(x, y).character;
        }
        vector<bool> expected(line.size(), false);
        const size_t digits = comparing ? 6 : 8;
        size_t start = 0;
        const auto parsed = std::from_chars(line.data(), line.data() + std::min(digits, line.size()), start, 16);
        const bool hex = line.size() > digits + 2 && parsed.ec == std::errc{} && parsed.ptr == line.data() + digits &&
            line.substr(digits, comparing ? 3 : 2) == (comparing ? " O " : "  ");
        auto mark = [&](size_t column, size_t length) {
            for (size_t index = column; index < expected.size() && index - column < length; ++index) {
                expected[index] = true;
            }
        };
        if (hex) {
            ++checked;
            const auto marker = line.find(comparing ? " | E " : " |");

            require(marker != string::npos, "A visible hex row must retain its column separator.");

            const size_t stride = comparing ? 3 : draft ? 5 : 4;
            const size_t prefix = comparing ? 9 : 10;
            const size_t count = (marker - prefix) / stride;
            for (size_t index = 0; index < count; ++index) {
                const size_t position = start + index;
                if (!selected(position)) {
                    continue;
                }
                if (comparing) {
                    if (position < original_bytes) {
                        mark(prefix + index * 3 + 1, 2);
                    }
                    if (position < edited_bytes) {
                        mark(marker + 5 + index * 5 + 2, 2);
                    }
                } else if (position < edited_bytes) {
                    mark(prefix + index * stride + (draft ? 2 : 1), 2);
                    mark(marker + 2 + index, 1);
                }
            }
        }
        for (int x = areas.primary.box.x_min; x <= areas.primary.box.x_max; ++x) {
            const auto& pixel = screen.PixelAt(x, y);
            const auto column = static_cast<size_t>(x - areas.primary.box.x_min);

            require(pixel.inverted == expected[column],
                "Only selected byte digits and matching ASCII cells may be inverted; offsets, markers, gaps and details stay plain.");
            require(!expected[column] || pixel.bold, "Selected byte cells must remain high contrast without relying on packet colors.");
        }
    }

    require(!edited_bytes || checked, "Nonempty byte inspections must keep a visible hex row.");
}

void test_byte_ranges_and_resize() {
    TuiByteInspector inspector;
    auto entry = packet(97);
    entry.packet.payload[7] = byte{0x1b};
    entry.packet.payload[8] = byte{0};

    require(inspector.open(1, entry, "range"), "A byte snapshot must open.");

    for (const size_t columns : {80, 100, 120, 160, 200}) {
        for (const size_t rows : {24, 40}) {
            for (const auto& range : {std::pair<size_t, size_t>{6, 5}, {15, 3}, {31, 64}, {96, 8}, {0, 1}}) {
                inspector.offset = range.first;
                inspector.length = range.second;
                check_highlights(
                    inspector, rows, columns, 97, [&](size_t index) { return index >= range.first && index - range.first < range.second && index < 97; });
            }
        }
    }
    inspector.offset = 6;
    inspector.length = 5;
    const auto before = inspector.render(40, 120).primary.lines;
    inspector.key('t');

    require(inspector.render(40, 120).primary.lines == before, "Candidate endian must not change byte identities or selection markers.");

    check_highlights(inspector, 40, 120, 97, [](size_t index) { return index >= 6 && index < 11; });
    inspector.key('$');
    inspector.key('l');

    require(inspector.offset == 96, "End and right navigation must clamp the highlighted range to actual payload bytes.");

    inspector.open(1, packet(0), "empty");
    check_highlights(inspector, 24, 80, 0, [](size_t) { return false; });

    require(inspector.render(24, 80).primary.highlights.empty(), "Empty payloads must not leave stale spans from a previous inspection.");
}

void test_packed_fields() {
    auto entry = packet(0);
    entry.packet.identifier = m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "block_dig");
    entry.packet.payload = {byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    TuiByteInspector inspector;

    require(inspector.open(1, entry, "packed"), "A packed block position must decode.");

    inspector.key('f');
    inspector.key('j');
    for (const std::set<size_t>& expected : {std::set<size_t>{1, 2, 3, 4}, {4, 5, 6, 7}, {7, 8}}) {
        for (const size_t columns : {80, 120, 200}) {
            check_highlights(inspector, 40, columns, 11, [&](size_t index) { return expected.contains(index); });
        }
        inspector.key('j');
    }

    require(entry.packet.payload[4] == byte{0xc0}, "Highlighting shared-bit fields must not modify any packet bytes.");
}

void test_draft_comparison() {
    const auto entry = packet(23);
    m1tmc::PacketDraft draft;
    draft.id = 1;
    draft.source_sequence = entry.sequence;
    draft.context = entry.context;
    draft.packet = entry.packet;
    draft.original_payload = entry.packet.payload;
    draft.original_payload.resize(18);
    draft.packet.payload[7] = byte{0};
    TuiByteInspector inspector;

    require(inspector.open_draft(1, draft, {}), "Draft bytes must open without sending or editing.");

    inspector.offset = 6;
    inspector.length = 5;
    for (const size_t columns : {80, 120, 200}) {
        check_highlights(inspector, 40, columns, 23, [](size_t index) { return index >= 6 && index < 11; }, true);
    }
    inspector.key('c');
    for (const size_t columns : {80, 120, 200}) {
        check_highlights(inspector, 40, columns, 23, [](size_t index) { return index >= 6 && index < 11; }, true, true, 18);
        inspector.offset = 17;
        inspector.length = 6;
        check_highlights(inspector, 40, columns, 23, [](size_t index) { return index >= 17 && index < 23; }, true, true, 18);
        inspector.offset = 6;
        inspector.length = 5;
    }
    draft.original_payload.resize(30, byte{'Z'});

    require(inspector.open_draft(1, draft, {}), "Removed original bytes must remain inspectable.");

    inspector.key('c');
    inspector.key('$');
    check_highlights(inspector, 40, 120, 23, [](size_t) { return false; }, true, true, 30);
}

void test_wrapped_spans_and_clipping() {
    TuiPage page;
    page.primary.title = "Wrapped selection";
    page.primary.lines = {string(180, 'x')};
    page.primary.highlights = {{{78, 8}, {2, 3}, {std::numeric_limits<size_t>::max(), 4}, {3, 3}}};
    page.primary.selected = 0;
    page.primary.highlight_selected_row = false;
    for (const size_t columns : {80, 100}) {
        TuiPageAreas areas;
        auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(static_cast<int>(columns)), ftxui::Dimension::Fixed(24));
        ftxui::Render(screen, m1tmc::tui_page_body(page, columns, 24, &areas));
        const size_t width = columns - 2;
        for (size_t position = 0; position < 180; ++position) {
            const auto& pixel =
                screen.PixelAt(areas.primary.box.x_min + static_cast<int>(position % width), areas.primary.box.y_min + static_cast<int>(position / width));

            require(pixel.inverted == ((position >= 2 && position < 6) || (position >= 78 && position < 86)),
                "Wrapped, overlapping and unordered spans must highlight the same characters across row boundaries.");
        }
    }
    page.primary.wrap = false;
    page.primary.highlights = {{{75, std::numeric_limits<size_t>::max()}}};
    TuiPageAreas areas;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(screen, m1tmc::tui_page_body(page, 80, 24, &areas));

    require(!screen.PixelAt(areas.primary.box.x_min + 74, areas.primary.box.y_min).inverted &&
            screen.PixelAt(areas.primary.box.x_min + 75, areas.primary.box.y_min).inverted,
        "A span beyond the clipped line must be bounded without integer overflow or full-row inversion.");
}

}

int main() {
    test_byte_ranges_and_resize();
    test_packed_fields();
    test_draft_comparison();
    test_wrapped_spans_and_clipping();
    std::cout << "Byte highlight tests passed.\n";
}
