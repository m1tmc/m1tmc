// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/TuiPreferences.hpp"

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

    Directory() { std::filesystem::create_directories(root); }

    ~Directory() { std::filesystem::remove_all(root); }
};

string read(const std::filesystem::path& file) {
    std::ifstream input(file);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_preferences() {
    Directory directory;
    const auto file = directory.root / "workbench.json";

    require(
        load_tui_preferences(file) == TuiPreferences{} && !std::filesystem::exists(file), "Missing UI preferences must use defaults without creating a file.");

    TuiPreferences preferences;
    preferences.packet_colors = false;
    preferences.panes["packets.live"] = {65, 40};
    preferences.panes["packets.catalog"] = {35, {}};

    require(save_tui_preferences(file, preferences).has_value() && load_tui_preferences(file) == preferences,
        "Pane orientations, per-view sizes and the color toggle must round-trip independently.");

    const auto previous = read(file);
    auto invalid = preferences;
    invalid.panes["packets.live"].width_percent = 0;

    require(!save_tui_preferences(file, invalid) && read(file) == previous, "Invalid proportions must not replace saved preferences.");

    for (const auto* text : {"{}", "{\"version\":2,\"packet_colors\":true,\"panes\":{}}",
             "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"width_percent\":-1}}}",
             "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"height_percent\":91}}}",
             "{\"version\":1,\"packet_colors\":true,\"panes\":{\"packets.live\":{\"width_percent\":40.5}}}",
             "{\"version\":1,\"packet_colors\":true,\"panes\":{\"\":{}}}"}) {
        std::ofstream(file) << text;

        require(!load_tui_preferences(file), "Malformed, unsupported or out-of-range preferences must be rejected.");
    }
    std::ofstream(file) << string(16385, ' ');

    require(!load_tui_preferences(file), "Preference file reads must remain bounded.");

    std::filesystem::create_directory(directory.root / "blocked");

    require(!save_tui_preferences(directory.root / "blocked", preferences),
        "A failed atomic replacement must report failure without damaging the destination directory.");
    require(std::filesystem::is_directory(directory.root / "blocked"), "Failed saves must preserve the existing destination.");

    std::size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory.root)) {
        files += entry.is_regular_file();
    }

    require(files == 1, "Preference failures must clean up temporary files.");
}

void test_packet_colors() {
    require(tui_packet_family("position_look") == TuiPacketFamily::Movement, "Movement packets must have a stable visual family.");
    require(tui_packet_family("entity_metadata") == TuiPacketFamily::Entity && tui_packet_family("entity_equipment") == TuiPacketFamily::Inventory,
        "More specific equipment naming must take precedence over generic entity naming.");
    require(tui_packet_family("chat_message") == TuiPacketFamily::Chat && tui_packet_family("map_chunk") == TuiPacketFamily::World &&
            tui_packet_family("keep_alive") == TuiPacketFamily::Connection,
        "Chat, world and connection packet groups must remain distinct.");
    require(tui_packet_family("unknown") == TuiPacketFamily::Other, "Unknown packet names must retain the default foreground.");

    TuiPage page;
    page.title = "Presentation";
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

    require(colored != plain && screen_lines(colored) == screen_lines(plain),
        "Packet colors must change styling while preserving all copyable names and direction text.");

    page.primary.lines = {"1 position"};
    const auto selected_color = m1tmc::render_tui_page(page, 119, 30);
    page.primary.packet_colors = false;

    require(selected_color == m1tmc::render_tui_page(page, 119, 30), "The selected row must retain its normal high-contrast selection styling.");
}

void test_divider_geometry() {
    const auto wrapped = m1tmc::wrap_terminal_lines("Select a packet and inspect its fields", 20);
    require(wrapped.size() == 2 && wrapped.front() == "Select a packet and " && wrapped.back() == "inspect its fields",
        "Narrow panels should wrap at a nearby space without losing text or splitting words.");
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

    require(areas.divider_at(areas.primary_frame.x_max, areas.primary_frame.y_min + 1) &&
            areas.divider_at(areas.secondary_frame.x_min, areas.secondary_frame.y_min + 1),
        "Both adjacent pane borders must accept divider drags.");
    require(!areas.divider_at(areas.primary_frame.x_min + 1, areas.primary_frame.y_min + 1) &&
            !areas.divider_at(areas.primary_frame.x_max, areas.primary_frame.y_min),
        "Pane contents and title corners must not begin drags.");
    require(areas.primary_frame.x_max - areas.primary_frame.x_min + 1 == 70, "The rendered border geometry must match the actual pane width.");

    page.primary_columns = 118;
    m1tmc::render_tui_page(page, 119, 30, &areas);

    require(areas.secondary_frame.x_max - areas.secondary_frame.x_min + 1 >= 24, "Pane widths must preserve a usable minimum for the other pane.");

    page.stacked = true;
    page.primary_rows = 7;
    m1tmc::render_tui_page(page, 79, 30, &areas);

    require(areas.divider_at(10, areas.primary_frame.y_max) && areas.divider_at(10, areas.secondary_frame.y_min),
        "Stacked panes must expose their horizontal border as a divider.");

    page.resizable = false;
    m1tmc::render_tui_page(page, 79, 30, &areas);

    require(!areas.divider_at(10, areas.primary_frame.y_max), "Read-only inspector layouts and editor surfaces must be able to disable divider capture.");
}

}

int main() {
    test_preferences();
    test_packet_colors();
    test_divider_geometry();
}
