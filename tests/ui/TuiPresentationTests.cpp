// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/TuiPreferences.hpp"
#include "ui/TuiModel.hpp"

#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>

using m1tmc::test::require;

namespace {

using m1tmc::load_tui_preferences;
using m1tmc::save_tui_preferences;
using m1tmc::tui_packet_family;
using m1tmc::TuiPacketFamily;
using m1tmc::TuiPage;
using m1tmc::TuiPageAreas;
using m1tmc::TuiPreferences;
using m1tmc::test::screen_lines;
using std::string;

struct Directory {
    std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("m1tmc-presentation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    Directory() {
        std::filesystem::create_directories(root);
    }

    ~Directory() {
        std::filesystem::remove_all(root);
    }
};

string read(const std::filesystem::path& file) {
    std::ifstream input(file);

    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_shared_list_viewports_and_scrollbars() {
    const auto previous_quirks = ftxui::Terminal::GetQuirks();

    for (const bool ascii : {false, true}) {
        auto quirks = previous_quirks;
        quirks.SetComponentAscii(ascii);
        ftxui::Terminal::SetQuirks(quirks);

        for (const std::size_t width : {79, 119, 159}) {
            m1tmc::TuiListViewports viewports;

            TuiPage page;
            page.primary.title = "Items";
            page.primary.wrap = false;
            page.primary.selectable = true;
            page.primary.selected = 50;
            page.secondary = page.primary;
            page.secondary.title = "Other items";
            page.secondary.selected = 0;

            for (int row = 0; row < 100; ++row) {
                page.primary.lines.push_back("item " + std::to_string(row));
                page.secondary.lines.push_back("other " + std::to_string(row));
            }

            TuiPageAreas areas;
            std::size_t height = 30;

            const auto render = [&] {
                viewports.apply(page.primary, "primary");
                viewports.apply(page.secondary, "secondary");

                const auto frame = m1tmc::render_tui_page(page, width, height, &areas);
                viewports.remember(page.primary, areas.primary, "primary");
                viewports.remember(page.secondary, areas.secondary, "secondary");

                return frame;
            };
            const auto frame = render();
            const auto first = areas.primary.first_row;
            const auto visible = areas.primary.visible_rows;

            require(areas.primary.track_rows == visible && areas.primary.thumb_rows == std::max(std::size_t{1}, visible * visible / 100), "Scrollbar geometry must use the actual viewport and proportional thumb size.");
            require(frame.contains(ascii ? "#" : "┃"), "Scrollbar glyphs must follow the established ASCII/Unicode setting.");
            require(!areas.primary.row_at(areas.primary.scrollbar.x_min, areas.primary.scrollbar.y_min), "Scrollbar cells must not hit a list row.");

            page.primary.selected = first + visible / 2;
            viewports.reveal(page.primary, "primary");
            render();

            require(areas.primary.first_row == first, "Selecting a visible middle row must leave the viewport stationary.");

            page.primary.selected = first + visible;
            viewports.reveal(page.primary, "primary");
            render();

            require(areas.primary.first_row == first + 1, "Keyboard navigation must scroll only one row beyond the bottom edge.");

            viewports.scroll_to(page.primary, 0, "primary");
            render();
            render();

            require(areas.primary.first_row == 0 && *page.primary.selected == first + visible, "Manual scrolling must retain an offscreen selection without snapping back.");

            ftxui::Mouse mouse;
            mouse.button = ftxui::Mouse::Left;
            mouse.motion = ftxui::Mouse::Pressed;
            mouse.x = areas.primary.scrollbar.x_min;
            mouse.y = areas.primary.scrollbar.y_max;

            require(viewports.mouse(page.primary, areas.primary, mouse, "primary"), "The track must accept clicks through shared mouse handling.");

            render();

            require(areas.primary.first_row > 0 && areas.secondary.first_row == 0, "Track clicks must scroll the correct list independently.");

            const auto selected = page.primary.selected;
            mouse.y = areas.primary.scrollbar.y_min + static_cast<int>(areas.primary.thumb_start);

            require(viewports.mouse(page.primary, areas.primary, mouse, "primary"), "The thumb must accept a drag gesture.");

            const auto drag_offset = areas.primary.first_row;
            mouse.motion = ftxui::Mouse::Moved;
            viewports.mouse(page.primary, areas.primary, mouse, "primary");
            render();

            require(areas.primary.first_row == drag_offset, "A thumb drag without vertical movement must not quantize or jump the viewport.");

            mouse.y = areas.primary.scrollbar.y_min;
            viewports.mouse(page.primary, areas.primary, mouse, "primary");
            mouse.motion = ftxui::Mouse::Released;
            viewports.mouse(page.primary, areas.primary, mouse, "primary");
            render();

            require(areas.primary.first_row == 0 && page.primary.selected == selected, "Thumb dragging must change only the viewport.");

            viewports.scroll_to(page.primary, 20, "primary");
            render();
            page.primary.lines.insert(page.primary.lines.begin(), "inserted item");
            render();

            require(areas.primary.first_row == 21, "Inserting before the viewport must preserve its top-row identity.");

            height = 24;
            render();

            require(areas.primary.first_row == 21 && areas.primary.track_rows == areas.primary.visible_rows, "Resizing must retain a valid viewport and update scrollbar geometry.");

            page.primary.lines.resize(2);
            page.primary.selected = 0;
            render();

            require(areas.primary.first_row == 0 && areas.primary.track_rows == 0, "Shrinking to a fully visible list must clamp the offset and remove the scrollbar.");

            page.primary.text_area = true;
            page.primary.lines.resize(100, "editor text");
            render();

            require(areas.primary.track_rows == 0, "Text editors must not acquire list scrollbar semantics.");
        }
    }
    ftxui::Terminal::SetQuirks(previous_quirks);
}

void test_context_menu_opaque_background() {
    for (const int width : {79, 119, 159}) {
        m1tmc::TuiContextMenu menu([](unsigned char) {});

        const auto background = [&] {
            ftxui::Elements left_rows;
            ftxui::Elements right_rows;
            left_rows.push_back(ftxui::text("Packets"));
            right_rows.push_back(ftxui::text("Details"));

            for (int row = 1; row < 24; ++row) {
                left_rows.push_back(ftxui::text(string(width / 2 - 1, '@') + "│"));
                right_rows.push_back(ftxui::text(string(width - width / 2, '%')));
            }

            return ftxui::hbox({ftxui::vbox(left_rows) | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, width / 2), ftxui::vbox(right_rows)}) |
                   ftxui::bold | ftxui::bgcolor(ftxui::Color::Blue);
        };
        const auto render = [&](bool populated) {
            auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(width), ftxui::Dimension::Fixed(24));
            ftxui::Render(screen, menu.render(populated ? background() : ftxui::emptyElement(), width, 24));

            return screen;
        };
        const auto baseline = render(true);
        int left = width / 2 - 11;
        int top = 8;

        const auto open = [&] {
            menu.open({{"Inspect packet", 'u'}, {"Unavailable action", 'x', false}, {"Pin", 'b'}}, left, top);
        };
        const auto verify = [&] {
            const auto populated = render(true);
            const auto empty = render(false);

            for (int y = 0; y < 24; ++y) {
                for (int x = 0; x < width; ++x) {
                    const bool inside = menu.visible() && x >= left && x < left + 22 && y >= top && y < top + 5;
                    const auto& expected = inside ? empty.PixelAt(x, y) : baseline.PixelAt(x, y);
                    const auto& actual = populated.PixelAt(x, y);

                    require(
                        actual.character == expected.character &&
                        actual.background_color == expected.background_color &&
                        actual.foreground_color == expected.foreground_color &&
                        actual.bold == expected.bold &&
                        actual.dim == expected.dim,
                        "Menu cells must obscure underlying glyphs and styles while leaving both surrounding panels intact at " +
                        std::to_string(x) + "," + std::to_string(y) + ": expected '" + expected.character + "', received '" + actual.character + "'."
                    );
                }
            }
        };
        open();
        verify();
        menu.escape("\x1b[B");
        verify();

        const auto frame = render(true).ToString();
        const auto hover = m1tmc::test::mouse_at(frame, "Inspect packet", 35);
        const auto event = m1tmc::decode_terminal_mouse(hover, width, 24);

        require(event.has_value(), "The menu must remain available for mouse hover over populated panels.");

        menu.mouse(*event, hover);
        verify();
        menu.key(27);
        verify();
        left = width - 22;
        top = 19;
        menu.open({{"Inspect packet", 'u'}, {"Unavailable action", 'x', false}, {"Pin", 'b'}}, width - 1, 23);
        verify();
        left = 0;
        top = 0;
        open();
        verify();
        menu.key(27);
        verify();
    }
}

void test_context_menu_overlay() {
    for (const std::size_t width : {79, 119, 159}) {
        unsigned char activated = 0;
        m1tmc::TuiContextMenu menu([&](unsigned char value) { activated = value; });

        menu.open({{"Inspect", 'u'}, {"Unavailable", 'x', false}, {"Draft", 'n'}}, static_cast<int>(width - 1), 23);

        const auto render = [&] {
            auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(static_cast<int>(width)), ftxui::Dimension::Fixed(24));
            ftxui::Render(screen, menu.render(ftxui::text("Underlying list"), width, 24));

            return screen.ToString();
        };
        auto frame = render();
        const auto lines = screen_lines(frame);

        require(lines.size() == 24 && m1tmc::test::contains_line(lines, "Inspect"), "Context menus must clamp into narrow and normal terminal boundaries.");

        auto event = m1tmc::decode_terminal_mouse(m1tmc::test::mouse_at(frame, "Unavailable", 0), width, 24);

        require(event.has_value(), "Disabled menu control must be visible inside the terminal.");

        menu.mouse(*event, m1tmc::test::mouse_at(frame, "Unavailable", 0));

        require(activated == 0 && menu.visible(), "Unavailable actions must not activate or dismiss the menu.");

        event = m1tmc::decode_terminal_mouse(m1tmc::test::mouse_at(frame, "Draft", 35), width, 24);
        menu.mouse(*event, m1tmc::test::mouse_at(frame, "Draft", 35));

        require(render() != frame && activated == 0, "Hover must update menu feedback without activation.");

        frame = render();
        event = m1tmc::decode_terminal_mouse(m1tmc::test::mouse_at(frame, "Draft", 0), width, 24);
        menu.mouse(*event, m1tmc::test::mouse_at(frame, "Draft", 0));

        require(activated == 'n' && !menu.visible(), "A mouse action must activate once and close the overlay.");

        activated = 0;
        menu.open({{"Inspect", 'u'}, {"Unavailable", 'x', false}, {"Draft", 'n'}}, 0, 0);
        render();
        menu.escape("\x1b[B");
        menu.key('\r');

        require(activated == 'n', "Keyboard navigation must skip disabled actions and activate the selected menu command.");

        menu.open({{"Inspect", 'u'}}, 0, 0);
        menu.key(27);

        require(!menu.visible(), "Esc must dismiss the context menu.");

        menu.open({{"Inspect", 'u'}}, 0, 0);
        render();
        ftxui::Mouse outside;
        outside.button = ftxui::Mouse::Left;
        outside.motion = ftxui::Mouse::Pressed;
        outside.x = static_cast<int>(width - 1);
        outside.y = 23;
        menu.mouse(outside, "");

        require(!menu.visible(), "An outside click must dismiss without passing through to the list.");
    }
}

void test_preferences() {
    Directory directory;
    const auto file = directory.root / "workbench.json";

    require(load_tui_preferences(file) == TuiPreferences{} && !std::filesystem::exists(file), "Missing UI preferences must use defaults without creating a file.");

    TuiPreferences preferences;
    preferences.packet_colors = false;
    preferences.panes["packets.live"] = {65, 40};
    preferences.panes["packets.catalog"] = {35, {}};

    require(save_tui_preferences(file, preferences).has_value() && load_tui_preferences(file) == preferences, "Pane orientations, per-view sizes and the color toggle must round-trip independently.");

    const auto saved_text = read(file);
    std::ofstream(file) << R"({"version":1})";

    require(load_tui_preferences(file) == TuiPreferences{}, "Missing optional appearance values must use defaults.");

    std::ofstream(file) << saved_text;

    require(
        m1tmc::parse_tui_pane_percent("auto")->has_value() == false &&
        !m1tmc::parse_tui_pane_percent("91") &&
        !m1tmc::parse_tui_pane_percent("40.5") &&
        *m1tmc::parse_tui_pane_percent("65") == 65,
        "Pane edits must support automatic sizing and share the persisted percentage bounds."
    );

    const auto previous = read(file);
    auto invalid = preferences;
    invalid.panes["packets.live"].width_percent = 0;

    require(!save_tui_preferences(file, invalid) && read(file) == previous, "Invalid proportions must not replace saved preferences.");

    for (const auto* text : {
        "{}",
        "{\"version\":2,\"packet_colors\":true,\"panes\":{}}",
        "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"width_percent\":-1}}}",
        "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"height_percent\":91}}}",
        "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"width_percent\":40.5}}}",
        "{\"version\":1,\"packet_colors\":true,\"panes\":{\"\":{}}}"
    }) {
        std::ofstream(file) << text;

        require(!load_tui_preferences(file), "Malformed, unsupported or out-of-range preferences must be rejected.");
    }
    std::ofstream(file) << string(16385, ' ');

    require(!load_tui_preferences(file), "Preference file reads must remain bounded.");

    std::filesystem::create_directory(directory.root / "blocked");

    require(!save_tui_preferences(directory.root / "blocked", preferences), "A failed atomic replacement must report failure without damaging the destination directory.");
    require(std::filesystem::is_directory(directory.root / "blocked"), "Failed saves must preserve the existing destination.");

    std::size_t files = 0;

    for (const auto& entry : std::filesystem::directory_iterator(directory.root)) {
        files += entry.is_regular_file();
    }

    require(files == 1, "Preference failures must clean up temporary files.");
}

void test_paused_pane_accent() {
    TuiPage page;
    page.investigation = true;
    page.title = "Observation";
    page.primary.title = "Live data";
    page.primary.lines = {"Selected row"};
    page.primary.selected = 0;
    page.secondary.title = "Details";
    page.secondary.lines = {"Observation details"};

    TuiPageAreas areas;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(119), ftxui::Dimension::Fixed(30));
    ftxui::Render(screen, m1tmc::tui_page_body(page, 119, 30, &areas));

    const auto normal = screen.PixelAt(areas.primary_frame.x_min, areas.primary_frame.y_min).foreground_color;
    page.primary.paused = true;
    ftxui::Render(screen, m1tmc::tui_page_body(page, 119, 30, &areas));

    require(
        screen.ToString().contains("Paused") &&
        screen.PixelAt(areas.primary_frame.x_min, areas.primary_frame.y_min).foreground_color == m1tmc::tui_tone_color(m1tmc::TuiTone::Error) &&
        screen.PixelAt(areas.secondary_frame.x_min, areas.secondary_frame.y_min).foreground_color == normal,
        "Only the paused pane must use the red edge and an explicit readable state label."
    );

    page.primary.paused = false;
    ftxui::Render(screen, m1tmc::tui_page_body(page, 119, 30, &areas));

    require(!screen.ToString().contains("Paused") && screen.PixelAt(areas.primary_frame.x_min, areas.primary_frame.y_min).foreground_color == normal, "Resuming must restore the normal edge accent without changing selection.");
}

void test_action_focus_changes() {
    unsigned calls = 0;
    m1tmc::TuiActionBar bar([&](unsigned char) { ++calls; });
    bar.set({{"Open", 'o'}, {"Delete", 'x', true, false, true}}, true);
    bar.focus_next(false, true);

    require(bar.activate_focused() && calls == 1, "An explicitly focused action must activate.");

    bar.set({{"Open", 'o'}, {"Delete", 'x', false, false, true}}, true);

    require(bar.activate_focused() && calls == 2, "Availability changes must retain focus on the same enabled action.");

    bar.set({{"Delete", 'x', true, false, true}}, true);

    require(!bar.activate_focused() && calls == 2, "Removing the focused action must never activate its replacement.");

    bar.focus_next(false, true);

    require(bar.activate_focused() && calls == 3, "The replacement must require explicit focus before activation.");
    require(m1tmc::tui_button_row_count({"One", "Two"}, 10) == 2, "Action wrapping must account for the visible gap between adjacent buttons.");
}

void test_tall_context_menu() {
    unsigned char activated = 0;
    m1tmc::TuiContextMenu menu([&](unsigned char value) { activated = value; });
    std::vector<m1tmc::TuiAction> actions;

    for (unsigned char index = 1; index <= 30; ++index) {
        actions.push_back({"Operation " + std::to_string(index), index});
    }

    menu.open(actions, 79, 23);

    for (int index = 1; index < 30; ++index) {
        menu.key('j');
    }

    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(screen, menu.render(ftxui::text("Background"), 80, 24));

    require(screen.ToString().contains("Operation 30"), "A clipped context menu must scroll to keep its focused action visible.");

    menu.key('\r');

    require(activated == 30 && !menu.visible(), "The revealed menu item must activate once and dismiss the overlay.");
}

void test_packet_connection_presentation() {
    m1tmc::TuiModel model;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.client_address = "127.0.0.1:60748";
    model.sessions = {session};
    model.session = session.number;

    for (const size_t width : {79, 119, 159}) {
        auto page = model.render(width, 28);

        require(page.status.front() == "Play | protocol 772 | Sending: ready", "Ordinary packet inspection must show phase and readiness without an ephemeral client port.");

        const auto frame = m1tmc::render_tui_page(page, width, 28);

        require(frame.contains("Play | protocol 772 | Sending: ready") && !frame.contains(session.client_address), "Packet status must remain legible at supported terminal widths.");
    }
    require(std::ranges::any_of(model.status_lines(), [&](const auto& line) { return line.contains(session.client_address); }), "Technical status must retain the selected client's endpoint.");

    session.number = 8;
    session.client_address = "127.0.0.1:60749";
    model.sessions.push_back(session);

    auto page = model.render(120, 28);

    require(page.status[1].contains("Connection 1 of 2") && page.status[1].contains("Session #7"), "Multiple clients must retain distinct selected session identities.");

    model.next_session();
    page = model.render(120, 28);

    require(page.status[1].contains("Connection 2 of 2") && page.status[1].contains("Session #8"), "Tab navigation must identify the newly selected client session.");
}

void test_packet_colors() {
    const auto previous = ftxui::Terminal::ColorSupport();
    ftxui::Terminal::SetColorSupport(ftxui::Terminal::TrueColor);

    require(tui_packet_family("position_look") == TuiPacketFamily::Movement, "Movement packets must have a stable visual family.");
    require(tui_packet_family("entity_metadata") == TuiPacketFamily::Entity && tui_packet_family("entity_equipment") == TuiPacketFamily::Inventory, "More specific equipment naming must take precedence over generic entity naming.");
    require(
        tui_packet_family("chat_message") == TuiPacketFamily::Chat &&
        tui_packet_family("map_chunk") == TuiPacketFamily::World &&
        tui_packet_family("keep_alive") == TuiPacketFamily::Connection,
        "Chat, world and connection packet groups must remain distinct."
    );
    require(tui_packet_family("unknown") == TuiPacketFamily::Other, "Unknown packet names must retain the default foreground.");

    TuiPage page;
    page.title = "Presentation";
    page.investigation = true;
    page.primary.title = "Packets";
    page.primary.wrap = false;
    page.primary.lines = {"1 position", "2 entity_metadata", "3 unknown"};
    page.primary.selected = 0;
    m1tmc::tui_highlight_packet(page.primary, 0, "position");
    m1tmc::tui_highlight_packet(page.primary, 1, "entity_metadata");
    m1tmc::tui_highlight_packet(page.primary, 2, "unknown");

    const auto plain = m1tmc::render_tui_page(page, 119, 30);
    page.primary.packet_colors = true;

    const auto colored = m1tmc::render_tui_page(page, 119, 30);

    require(colored != plain && screen_lines(colored) == screen_lines(plain), "Packet colors must change styling while preserving all copyable names and direction text.");

    page.primary.lines = {"1 position"};

    const auto selected_color = m1tmc::render_tui_page(page, 119, 30);
    page.primary.packet_colors = false;

    const auto selected_plain = m1tmc::render_tui_page(page, 119, 30);

    require(selected_color != selected_plain && screen_lines(selected_color) == screen_lines(selected_plain), "A selected packet must retain its family color without changing its copyable text.");

    ftxui::Terminal::SetColorSupport(previous);
}

void test_investigation_styles_and_fallbacks() {
    const auto previous = ftxui::Terminal::GetQuirks();
    TuiPage page;
    page.investigation = true;
    page.title = "Packets";
    page.primary.title = "Hex and ASCII";
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.lines = {"1 position", "2 position", "世界: 915"};
    page.primary.selected = 0;
    page.primary.packet_colors = true;
    m1tmc::tui_highlight_packet(page.primary, 0, "position");
    m1tmc::tui_highlight_packet(page.primary, 1, "position");

    for (const auto palette : {ftxui::Terminal::Palette1, ftxui::Terminal::Palette16, ftxui::Terminal::Palette256, ftxui::Terminal::TrueColor}) {
        auto quirks = previous;
        quirks.SetColorSupport(palette);
        quirks.SetComponentAscii(palette == ftxui::Terminal::Palette1);
        ftxui::Terminal::SetQuirks(quirks);

        for (const std::size_t columns : {80, 120, 160}) {
            TuiPageAreas areas;
            auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(static_cast<int>(columns)), ftxui::Dimension::Fixed(24));
            ftxui::Render(screen, m1tmc::tui_page_body(page, columns, 24, &areas));

            const auto& selected = screen.PixelAt(areas.primary.box.x_min + 2, areas.primary.box.y_min);
            const auto& ordinary = screen.PixelAt(areas.primary.box.x_min + 2, areas.primary.box.y_min + 1);

            require(
                !selected.inverted &&
                selected.bold &&
                selected.foreground_color == ordinary.foreground_color,
                "Selection must preserve packet-family color and remain recognizable without inversion."
            );
            require(selected.background_color != ordinary.background_color, "Selected rows must have a distinct background.");

            const auto lines = screen_lines(screen.ToString());

            require(lines.size() == 24, "Investigation views must retain the terminal height.");
            require(m1tmc::test::contains_line(lines, "世界: 915"), "Unicode field text must remain intact.");
            require(std::any_of(lines.begin(), lines.end(), [&](const string& line) {
                        return line.contains(quirks.ComponentAscii() ? "> Hex and ASCII" : "▸ Hex and ASCII");
                    }),
                    "Focused panels must use the terminal's Unicode or ASCII selection marker.");

            for (const auto& line : lines) {
                require(m1tmc::test::screen_width(line) <= columns, "Semantic styling must not affect display width.");
            }
        }
    }
    ftxui::Terminal::SetQuirks(previous);

    require(m1tmc::tui_button_row_count({"▸ Bytes", "世界"}, 16) == 1, "Action wrapping must count terminal columns rather than UTF-8 bytes.");
}

void test_packet_columns_and_preview() {
    m1tmc::TuiModel model;
    model.session = 1;

    const m1tmc::PacketContext outbound{772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer};
    auto inbound = outbound;
    inbound.direction = m1tmc::PacketDirection::ServerToClient;
    model.history.entries = {
        {9, outbound, {0, {std::byte{0}}}, false},
        {123456, inbound, {32767, std::vector<std::byte>(4096, std::byte{'A'})}, true}
    };
    model.history.retained = 2;

    for (const std::size_t columns : {80, 120, 160}) {
        auto page = model.render(columns, 24);

        require(page.primary.heading.contains("DIR") && page.primary.heading.contains("SIZE"), "Packet columns must have a stable visible heading.");
        require(
            page.primary.lines[0].find("c2s") == page.primary.lines[1].find("s2c") &&
            page.primary.lines[0].find("0x0") == page.primary.lines[1].find("0x7fff") &&
            page.primary.lines[0].find("B ") == page.primary.lines[1].find("B "),
            "Directions, identifiers and byte counts must align across different sequence, identifier and payload sizes."
        );
        require(page.primary.packet_labels[0]->offset == page.primary.packet_labels[1]->offset, "Packet names must start at the same column regardless of injection or other metadata.");

        model.selected = 1;
        page = model.render(columns, 24);

        require(
            m1tmc::test::contains_line(page.secondary.lines, "00000000  41 41 41 41  41 41 41 41") &&
            m1tmc::test::contains_line(page.secondary.lines, "|AAAAAAAA|"),
            "The compact payload preview must keep hexadecimal pairs and ASCII aligned without decoding opaque bytes."
        );
        require(m1tmc::test::contains_line(page.secondary.lines, "+4064 B"), "A truncated preview must identify retained bytes available in the full inspector.");
        require(page.secondary.divider_row && page.secondary.lines[*page.secondary.divider_row] == "Payload preview", "The divider must mark the existing preview heading without inserting extra content rows.");

        page.secondary.offset = *page.secondary.divider_row;

        const auto frame = m1tmc::test::render_test_page(page, columns, 30);
        const auto heading = std::find_if(frame.begin(), frame.end(), [](const auto& line) { return line.contains("Payload preview"); });

        require(heading != frame.end() && (heading->contains("─") || heading->contains("--")), "The preview heading must render a thin rule at each supported pane width.");
        require(m1tmc::test::contains_line(frame, "|AAAAAAAA|"), "Adding the divider must preserve the aligned ASCII preview below it.");
    }
}

void test_retro_shell_contrast() {
    const auto previous = ftxui::Terminal::GetQuirks();
    auto quirks = previous;
    quirks.SetColorSupport(ftxui::Terminal::TrueColor);
    ftxui::Terminal::SetQuirks(quirks);

    TuiPage page;
    page.title = "Packet inspection";
    page.status = {"Connected", "Invalid modification"};
    page.status_tones = {m1tmc::TuiTone::Value, m1tmc::TuiTone::Error};
    page.primary.title = "Payload";
    page.primary.lines = {"Ordinary data"};

    TuiPageAreas areas;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(120), ftxui::Dimension::Fixed(24));
    auto body = m1tmc::tui_page_body(page, 120, 24, &areas) | ftxui::color(ftxui::Color::GreenLight) | ftxui::bgcolor(ftxui::Color::White);
    ftxui::Render(screen, body);

    const auto& ordinary = screen.PixelAt(areas.primary.box.x_min, areas.primary.box.y_min);

    require(ordinary.foreground_color == ftxui::Color::RGB(229, 218, 201) && ordinary.background_color == ftxui::Color::RGB(23, 20, 17), "Retro surfaces must supply aged-ivory text and warm-black backgrounds independently of unusual terminal colors.");
    require(screen.PixelAt(0, 1).foreground_color == ftxui::Color::RGB(155, 189, 146), "Healthy states must use sage rather than an active-navigation accent.");
    require(screen.PixelAt(0, 2).foreground_color == ftxui::Color::RGB(225, 109, 96) && screen.PixelAt(0, 2).bold, "Failures must use signal red and strong emphasis, distinct from ordinary vintage-red categories.");
    require(m1tmc::tui_tone_color(m1tmc::TuiTone::Overlap) != m1tmc::tui_tone_color(m1tmc::TuiTone::Error), "Non-error red relationships must remain distinct from failure styling.");

    const ftxui::EntryState inactive{"F2 Repeater", false, false, false, 0};
    auto buttons = ftxui::Screen::Create(ftxui::Dimension::Fixed(30), ftxui::Dimension::Fixed(1));
    ftxui::Render(buttons, m1tmc::tui_shell(m1tmc::tui_button_label(inactive)));

    require(buttons.PixelAt(1, 0).foreground_color == ftxui::Color::RGB(169, 154, 135) && !buttons.PixelAt(1, 0).bold, "Inactive navigation must remain quiet, readable and independent of terminal-default foreground colors.");

    ftxui::Terminal::SetQuirks(previous);
}

void test_packet_change_summary() {
    const m1tmc::PacketContext context{772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer};
    const auto identifier = m1tmc::test::play_packet_identifier(772, context.direction, "held_item_slot");
    const m1tmc::MinecraftPacket original{identifier, {std::byte{0}, std::byte{7}}};
    auto edited = original;
    edited.payload[1] = std::byte{5};

    auto panel = m1tmc::tui_packet_comparison(original, edited, context);

    require(
        std::any_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line == "slotId: 7 -> 5"; }) &&
        std::any_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line == "offset 1: 07 -> 05"; }),
        "Comparison must pair reliable semantic changes with the actual changed byte positions."
    );
    require(panel.field_paths.size() > 2 && panel.field_paths[2] == "slotId", "Changed fields must retain their reliable mapping for direct byte navigation.");

    m1tmc::TuiPage page;
    page.title = "Wrapped comparison";
    page.primary = panel;
    page.primary.lines[2] = string(180, 'x');
    m1tmc::TuiPageAreas areas;
    m1tmc::render_tui_page(page, 79, 24, &areas);

    require(
        areas.primary.source_rows.size() >= 5 &&
        areas.primary.source_rows[2] == 2 &&
        areas.primary.source_rows[3] == 2 &&
        areas.primary.source_rows[4] == 2,
        "Every wrapped continuation must retain the original field row for accurate mouse targeting."
    );

    const auto unchanged = m1tmc::tui_packet_comparison(original, original, context);

    require(unchanged.lines.size() == 1 && unchanged.lines.front().contains("Unchanged payload"), "Unchanged drafts must not repeat two full descriptions.");

    const m1tmc::MinecraftPacket opaque{32767, {std::byte{0}, std::byte{7}}};
    panel = m1tmc::tui_packet_comparison(opaque, {32767, {std::byte{0}}}, context);

    require(
        std::any_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line == "offset 1: 07 -> --"; }) &&
        std::none_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line == "Changed fields"; }),
        "Opaque or length-changing layouts must preserve accurate byte differences without inventing fields."
    );

    const auto block = m1tmc::test::play_packet_identifier(772, context.direction, "block_dig");
    const m1tmc::MinecraftPacket packed{
        block,
        {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0xe4}, std::byte{0xc0}, std::byte{0}, std::byte{0x1a}, std::byte{0x30}, std::byte{0x72}, std::byte{1}, std::byte{1}}
    };
    edited = packed;
    edited.payload[4] = std::byte{0xc1};
    panel = m1tmc::tui_packet_comparison(packed, edited, context);

    require(
        std::any_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line.starts_with("location.z:"); }) &&
        std::none_of(panel.lines.begin(), panel.lines.end(), [](const string& line) { return line.starts_with("location.x:"); }),
        "A shared byte must only report packed fields whose decoded values actually changed."
    );
}

void test_divider_geometry() {
    const auto wrapped = m1tmc::wrap_terminal_lines("Select a packet and inspect its fields", 20);

    require(
        wrapped.size() == 2 &&
        wrapped.front() == "Select a packet and " &&
        wrapped.back() == "inspect its fields",
        "Narrow panels should wrap at a nearby space without losing text or splitting words."
    );

    const auto hex = m1tmc::wrap_terminal_lines("000102030405", 6);

    require(hex == std::vector<string>{"000102", "030405"}, "Unbroken byte sequences must retain exact bounded chunks.");

    TuiPage page;
    page.title = "Resizable panes";
    page.primary.title = "List";
    page.primary.lines = {"row"};
    page.secondary.title = "Details";
    page.secondary.lines = {string(200, 'a')};
    page.resizable = true;
    page.primary_columns = 70;

    TuiPageAreas areas;
    m1tmc::render_tui_page(page, 119, 30, &areas);

    require(
        areas.divider_at(areas.primary_frame.x_max, areas.primary_frame.y_min + 1) &&
        areas.divider_at(areas.secondary_frame.x_min, areas.secondary_frame.y_min + 1),
        "Both adjacent pane borders must accept divider drags."
    );
    require(
        !areas.divider_at(areas.primary_frame.x_min + 1, areas.primary_frame.y_min + 1) &&
        !areas.divider_at(areas.primary_frame.x_max, areas.primary_frame.y_min),
        "Pane contents and title corners must not begin drags."
    );
    require(areas.primary_frame.x_max - areas.primary_frame.x_min + 1 == 70, "The rendered border geometry must match the actual pane width.");

    page.primary_columns = 118;
    m1tmc::render_tui_page(page, 119, 30, &areas);

    require(areas.secondary_frame.x_max - areas.secondary_frame.x_min + 1 >= 24, "Pane widths must preserve a usable minimum for the other pane.");

    page.stacked = true;
    page.primary_rows = 7;
    m1tmc::render_tui_page(page, 79, 30, &areas);

    require(areas.divider_at(10, areas.primary_frame.y_max) && areas.divider_at(10, areas.secondary_frame.y_min), "Stacked panes must expose their horizontal border as a divider.");

    page.resizable = false;
    m1tmc::render_tui_page(page, 79, 30, &areas);

    require(!areas.divider_at(10, areas.primary_frame.y_max), "Read-only inspector layouts and editor surfaces must be able to disable divider capture.");
}

}

int main() {
    return m1tmc::test::run([&] {
        test_shared_list_viewports_and_scrollbars();
        test_context_menu_opaque_background();
        test_context_menu_overlay();
        test_preferences();
        test_paused_pane_accent();
        test_action_focus_changes();
        test_tall_context_menu();
        test_packet_connection_presentation();
        test_packet_colors();
        test_investigation_styles_and_fallbacks();
        test_packet_columns_and_preview();
        test_retro_shell_contrast();
        test_packet_change_summary();
        test_divider_geometry();
        return 0;
    });
}
