// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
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

void check_highlights(TuiByteInspector& inspector, size_t rows, size_t columns, size_t edited_bytes, const std::function<bool(size_t)>& selected, bool draft = false, bool comparing = false, size_t original_bytes = 0) {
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
        const size_t padding = std::min(line.find_first_not_of(' '), line.size());
        size_t start = 0;
        const auto parsed = std::from_chars(line.data() + padding, line.data() + padding + std::min(digits, line.size() - padding), start, 16);
        const bool hex =
            line.size() > padding + digits + 2 &&
            parsed.ec == std::errc{} &&
            parsed.ptr == line.data() + padding + digits &&
            line.substr(padding + digits, comparing ? 3 : 2) == (comparing ? " O " : "  ");

        auto mark = [&](size_t column, size_t length) {
            for (size_t index = column; index < expected.size() && index - column < length; ++index) {
                expected[index] = true;
            }
        };
        if (hex) {
            ++checked;

            const auto marker = line.find(comparing ? " | E " : " |");

            require(marker != string::npos, "A visible hex row must retain its column separator.");

            const size_t stride = comparing ? 3 : (draft ? 5 : 4);
            const size_t prefix = padding + (comparing ? 9 : 10);
            size_t count = 0;

            while (count < 16 && prefix + count * stride + (count ? (count - 1) / 4 : 0) < marker) {
                ++count;
            }
            for (size_t index = 0; index < count; ++index) {
                const size_t position = start + index;

                if (!selected(position)) {
                    continue;
                }
                if (comparing) {
                    if (position < original_bytes) {
                        mark(prefix + index * 3 + index / 4 + 1, 2);
                    }
                    if (position < edited_bytes) {
                        mark(marker + 5 + index * 5 + index / 4 + 2, 2);
                    }
                } else if (position < edited_bytes) {
                    mark(prefix + index * stride + index / 4 + (draft ? 2 : 1), 2);
                    mark(marker + 2 + index, 1);
                }
            }
        }
        for (int x = areas.primary.box.x_min; x <= areas.primary.box.x_max; ++x) {
            const auto& pixel = screen.PixelAt(x, y);
            const auto column = static_cast<size_t>(x - areas.primary.box.x_min);

            require(!pixel.inverted && (!hex || pixel.bold == expected[column]), "Only selected byte digits and matching ASCII cells use emphasis; semantic colors, offsets, markers and gaps stay intact.");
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

void test_scrollbar_and_pane_proportions() {
    TuiByteInspector inspector;
    inspector.open(1, packet(65536), "scrolling");

    auto page = inspector.render(40, 159);
    TuiPageAreas areas;
    m1tmc::render_tui_page(page, 159, 40, &areas);

    require(
        page.resizable &&
        areas.resizable &&
        areas.primary.track_rows > 0 &&
        areas.primary.thumb_rows < areas.primary.track_rows,
        "Large payloads must expose a proportional scrollbar and a resizable companion pane."
    );

    const auto selected = inspector.offset;
    ftxui::Mouse mouse;
    mouse.x = areas.primary.box.x_min + 2;
    mouse.y = areas.primary.box.y_min;
    mouse.button = ftxui::Mouse::WheelDown;
    mouse.motion = ftxui::Mouse::Pressed;

    require(inspector.mouse(areas, mouse), "Read-only byte grids must accept the mouse wheel.");

    page = inspector.render(40, 159);
    m1tmc::render_tui_page(page, 159, 40, &areas);

    require(
        page.primary.line_offset == 1 &&
        inspector.offset == selected &&
        !page.primary.selected,
        "Scrolling must move the byte window without changing or revealing an offscreen selection."
    );

    mouse.button = ftxui::Mouse::Left;
    mouse.x = areas.primary.scrollbar.x_min;
    mouse.y = areas.primary.scrollbar.y_max;

    require(inspector.mouse(areas, mouse), "Byte scrollbar tracks must accept clicks.");

    page = inspector.render(40, 159);
    m1tmc::render_tui_page(page, 159, 40, &areas);

    require(areas.primary.first_row > 1000 && inspector.offset == selected, "Track clicks must reach distant payload rows without selecting them.");

    mouse.y = areas.primary.scrollbar.y_min + static_cast<int>(areas.primary.thumb_start);

    require(inspector.mouse(areas, mouse), "The byte scrollbar thumb must accept dragging.");

    mouse.motion = ftxui::Mouse::Moved;
    mouse.y = areas.primary.scrollbar.y_min;

    require(inspector.mouse(areas, mouse), "Dragging must update the byte viewport.");

    mouse.motion = ftxui::Mouse::Released;
    inspector.mouse(areas, mouse);
    page = inspector.render(40, 159);

    require(page.primary.line_offset == 0 && inspector.offset == selected, "Dragging to the top must preserve selection.");

    inspector.scroll_bytes(100);
    inspector.key('l');
    page = inspector.render(40, 159);

    require(
        page.primary.line_offset == 0 &&
        inspector.offset == selected + 1 &&
        page.primary.selected == 0,
        "Keyboard byte navigation must reveal the cursor after independent scrolling."
    );

    const auto wide = inspector.render(40, 159, {65, 35});
    const auto narrow = inspector.render(40, 159, {40, 35});

    require(wide.primary_columns > narrow.primary_columns && narrow.primary.lines.front().size() < narrow.primary_columns, "Byte grids must adapt their columns to the saved divider width.");

    const auto top = inspector.render(40, 79, {65, 70});
    const auto bottom = inspector.render(40, 79, {65, 30});

    require(
        top.stacked &&
        bottom.stacked &&
        top.primary_rows > bottom.primary_rows,
        "Narrow terminals must apply the independent saved height proportion."
    );

    check_highlights(inspector, 24, 80, 65536, [&](size_t index) { return index >= inspector.offset && index < inspector.offset + inspector.length; });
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

    require(inspector.focus_field("location.x"), "The packed-position fixture must expose its X coordinate.");

    const auto ownership = inspector.render(40, 160);

    require(std::any_of(ownership.secondary.lines.begin(), ownership.secondary.lines.end(), [](const string& line) {
                return line.starts_with("Masks: owned bits per byte");
            }),
            "Packed field details must identify mask values as bit ownership rather than numeric candidates.");
    require(entry.packet.payload[4] == byte{0xc0}, "Highlighting shared-bit fields must not modify any packet bytes.");
    require(inspector.render(40, 120).status_tones.back() == m1tmc::TuiTone::Value, "A complete layout must use the success status tone.");

    entry.packet.payload = {byte{0}, byte{1}};
    inspector.open(1, entry, "malformed");
    inspector.key('$');

    const auto malformed = inspector.render(40, 120);

    require(
        malformed.status_tones.back() == m1tmc::TuiTone::Error &&
        m1tmc::test::contains_line(malformed.secondary.lines, "No decoded field"),
        "Malformed layouts must use an error status while leaving unmapped bytes opaque."
    );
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

            require(pixel.inverted == ((position >= 2 && position < 6) || (position >= 78 && position < 86)), "Wrapped, overlapping and unordered spans must highlight the same characters across row boundaries.");
        }
    }

    page.primary.wrap = false;
    page.primary.highlights = {{{75, std::numeric_limits<size_t>::max()}}};

    TuiPageAreas areas;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(screen, m1tmc::tui_page_body(page, 80, 24, &areas));

    require(
        !screen.PixelAt(areas.primary.box.x_min + 74, areas.primary.box.y_min).inverted &&
        screen.PixelAt(areas.primary.box.x_min + 75, areas.primary.box.y_min).inverted,
        "A span beyond the clipped line must be bounded without integer overflow or full-row inversion."
    );
}

void test_mouse_selection() {
    for (const size_t columns : {80, 120, 160}) {
        TuiByteInspector inspector;
        const auto entry = packet(97);
        inspector.open(1, entry, "mouse");

        auto page = inspector.render(40, columns);
        TuiPageAreas areas;
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        const int padding = static_cast<int>(page.primary.lines.front().find_first_not_of(' '));
        const int first = areas.primary.box.x_min + padding;
        const int top = areas.primary.box.y_min;

        require(
            inspector.select_at(page, areas, first + 11 + 3 * 4, top) &&
            inspector.offset == 3 &&
            inspector.length == 1,
            "Clicking hexadecimal digits must select that exact byte."
        );

        page = inspector.render(40, columns);
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        const auto ascii = page.primary.lines.front().find(" |") + 2;

        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(ascii + 5), areas.primary.box.y_min) && inspector.offset == 5, "Clicking ASCII must select the corresponding hexadecimal byte.");

        page = inspector.render(40, columns);
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        require(
            inspector.select_at(page, areas, areas.primary.box.x_min + padding + 15, areas.primary.box.y_min, true) &&
            inspector.offset == 1 &&
            inspector.length == 5,
            "Shift-click must extend a byte range from the existing selection."
        );
        require(!inspector.select_at(page, areas, areas.primary.box.x_min + padding + 10, areas.primary.box.y_min), "Offsets, brackets and gaps must not be mistaken for byte cells.");

        inspector.key('f');

        require(!inspector.field_mode && entry.packet.payload == packet(97).packet.payload, "Opaque data must remain unmodified and must never gain invented fields.");

        const auto fields = std::find_if(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.key == 'f'; });

        require(fields != page.actions.end() && !fields->enabled, "Field controls must be visibly disabled when no mapping exists.");
    }
}

void test_field_mouse_selection() {
    auto entry = packet(0);
    entry.packet.identifier = m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "block_dig");
    entry.packet.payload = {byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};

    for (const size_t columns : {80, 120, 160}) {
        TuiByteInspector inspector;
        inspector.open(1, entry, "mapped mouse");
        inspector.key('f');

        auto page = inspector.render(40, columns);
        TuiPageAreas areas;
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        size_t row = 0;
        bool found = false;
        const size_t width = static_cast<size_t>(areas.secondary.box.x_max - areas.secondary.box.x_min + 1);

        for (const auto& line : page.secondary.lines) {
            if (line.contains("location.z =")) {
                found = true;
                break;
            }
            row += std::max(size_t{1}, m1tmc::wrap_terminal_lines(line, width).size());
        }
        require(
            found &&
            inspector.select_at(page, areas, areas.secondary.box.x_min + 2, areas.secondary.box.y_min + static_cast<int>(row)) &&
            inspector.field_mode &&
            inspector.offset == 4 &&
            inspector.length == 4,
            "Clicking a decoded field must select its exact payload range in stacked and split layouts."
        );

        page = inspector.render(40, columns);
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        const int padding = static_cast<int>(page.primary.lines.front().find_first_not_of(' '));

        require(
            inspector.select_at(page, areas, areas.primary.box.x_min + padding + 28, areas.primary.box.y_min) &&
            !inspector.field_mode &&
            inspector.offset == 4 &&
            inspector.length == 1,
            "Clicking a shared byte must return from field navigation to byte selection."
        );

        page = inspector.render(40, columns);

        require(m1tmc::test::contains_line(page.secondary.lines, "[partial]"), "A shared byte must expose the fields only partially covered by the selection.");

        check_highlights(inspector, 40, columns, entry.packet.payload.size(), [](size_t index) { return index == 4; });
    }
}

void test_large_payload_rendering() {
    TuiByteInspector inspector;
    inspector.open(1, packet(65536), "large");
    inspector.key('$');

    for (const size_t columns : {80, 120, 160}) {
        const auto page = inspector.render(40, columns);

        require(
            inspector.offset == 65535 &&
            page.primary.lines.size() <= 40 &&
            page.primary.styles.size() <= 40,
            "Full-payload navigation must only prepare visible byte rows and their styles."
        );

        check_highlights(inspector, 40, columns, 65536, [](size_t index) { return index == 65535; });
    }

    const auto page = inspector.render(70, 120);
    TuiPageAreas areas;
    m1tmc::render_tui_page(page, 119, 70, &areas);

    size_t first = 0;
    const auto& line = page.primary.lines.front();
    const size_t padding = line.find_first_not_of(' ');
    const auto parsed = std::from_chars(line.data() + padding, line.data() + padding + 8, first, 16);

    require(parsed.ec == std::errc{} && 65535 - first >= 64, "The bounded viewport must expose a distant byte for range selection.");
    require(
        inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(padding) + 11, areas.primary.box.y_min, true) &&
        inspector.offset == first &&
        inspector.length == 64,
        "Long Shift-click selections must include the clicked byte while retaining the existing 64-byte range limit."
    );
    require(inspector.render(70, 120).message.contains("64 bytes"), "A clipped range must make its selection limit visible.");
}

void test_centered_grid_geometry() {
    for (const size_t count : {1, 2, 4, 7, 8, 11, 97, 65536}) {
        for (const size_t columns : {80, 120, 160}) {
            for (const size_t rows : {24, 40}) {
                TuiByteInspector inspector;
                inspector.open(1, packet(count), "alignment");

                const auto page = inspector.render(rows, columns - 1);
                TuiPageAreas areas;
                auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(static_cast<int>(columns - 1)), ftxui::Dimension::Fixed(static_cast<int>(rows)));
                ftxui::Render(screen, m1tmc::tui_page_body(page, columns - 1, rows, &areas));

                const auto& first = page.primary.lines.front();
                const size_t padding = first.find_first_not_of(' ');
                const size_t width = static_cast<size_t>(areas.primary.box.x_max - areas.primary.box.x_min + 1);

                require(
                    first.size() <= width &&
                    padding <= width - first.size() + 1 &&
                    width - first.size() <= padding + 1,
                    "Byte grid must fit and center: payload " + std::to_string(count) + " at " + std::to_string(columns) + "x" + std::to_string(rows) +
                    ", padding " + std::to_string(padding) + ", line " + std::to_string(first.size()) + ", viewport " + std::to_string(width)
                );
                require(page.primary.heading.find("OFFSET") == padding && page.primary.heading.size() == first.size(), "Column headings must align with the entire grid rather than centering individual columns.");
                require(screen.PixelAt(areas.primary.box.x_min + static_cast<int>(padding) + 11, areas.primary.box.y_min).character == "4", "The visible grid must begin directly below its column heading without vertical padding.");

                if (count <= 8) {
                    if (columns >= 120) {
                        require(!page.stacked && !page.secondary.title.empty(), "Wide terminals must place short byte grids beside their details.");
                    } else {
                        require(page.stacked || page.secondary.title.empty(), "Narrow terminals must retain stacked or combined inspection.");
                        require(page.primary_rows <= 3, "Small payloads must not leave a tall empty byte pane.");
                    }
                }
                for (size_t row = 0; row < page.primary.lines.size(); ++row) {
                    const auto& line = page.primary.lines[row];

                    if (line.find_first_not_of(' ') == padding && line.substr(padding, 8).find_first_not_of("0123456789abcdef") == string::npos) {
                        require(line.size() == first.size(), "Partial final rows must retain the same offsets, hex groups and ASCII columns.");
                    }
                }
                require(!inspector.select_at(page, areas, areas.primary.box.x_min, areas.primary.box.y_min), "Centering margins must not become clickable payload bytes.");

                const size_t original_offset = inspector.offset;
                const auto ascii = first.find(" |") + 2;

                require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(ascii), areas.primary.box.y_min) && inspector.length == 1, "ASCII selection must follow the centered grid at every supported terminal width.");
                require(inspector.offset == original_offset, "Hex and ASCII must identify the same first payload byte.");

                inspector.key('l');

                const auto moved = inspector.render(rows, columns - 1);

                require(moved.primary.lines.front().size() == first.size() && moved.primary.lines.front().find_first_not_of(' ') == padding, "Moving the selection must not shift the grid or its columns.");
            }
        }
    }
}

void test_comparison_mouse_geometry() {
    const auto entry = packet(23);
    m1tmc::PacketDraft draft;
    draft.id = 1;
    draft.context = entry.context;
    draft.packet = entry.packet;
    draft.original_payload = entry.packet.payload;
    draft.packet.payload[3] = byte{0};

    for (const size_t columns : {80, 120, 160}) {
        TuiByteInspector inspector;
        inspector.open_draft(1, draft, {});
        inspector.key('c');

        auto page = inspector.render(40, columns - 1);
        TuiPageAreas areas;
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        const auto& line = page.primary.lines.front();
        const size_t padding = line.find_first_not_of(' ');

        require(page.primary.heading.contains("ORIGINAL") && page.primary.heading.contains("EDITED"), "Comparison columns must identify the original and edited payloads directly.");
        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(padding) + 16, areas.primary.box.y_min) && inspector.offset == 2, "Original-byte hit-testing must include the comparison grid's centering offset.");

        page = inspector.render(40, columns - 1);
        m1tmc::render_tui_page(page, columns - 1, 40, &areas);

        const size_t edited = page.primary.lines.front().find(" | E ") + 5;

        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(edited) + 17, areas.primary.box.y_min) && inspector.offset == 3, "Edited-byte hit-testing must use the same centered comparison and grouping geometry.");
        require(draft.original_payload[3] != draft.packet.payload[3], "Inspecting comparison geometry must preserve original and modified bytes.");
    }
}

}

int main() {
    test_byte_ranges_and_resize();
    test_scrollbar_and_pane_proportions();
    test_packed_fields();
    test_draft_comparison();
    test_wrapped_spans_and_clipping();
    test_mouse_selection();
    test_field_mouse_selection();
    test_large_payload_rendering();
    test_centered_grid_geometry();
    test_comparison_mouse_geometry();
    std::cout << "Byte highlight tests passed.\n";
}
