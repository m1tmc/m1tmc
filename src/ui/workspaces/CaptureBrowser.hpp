// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureComparison.hpp"
#include "capture/CaptureIndex.hpp"
#include "capture/CaptureInspection.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiTextInput.hpp"

namespace m1tmc {

struct CaptureFileAccess {
    std::function<void()> open = {};
    std::function<void()> reload = {};
    bool home = false;
};

class CaptureBrowser {
public:
    CaptureBrowser(CaptureIndex& index, CaptureInspectionOptions options, CaptureFileAccess files = {});
    CaptureBrowser(const CaptureBrowser&) = delete;
    CaptureBrowser& operator=(const CaptureBrowser&) = delete;

    TerminalView view();
    bool key(unsigned char value);
    void paste(unsigned char value);
    void back();
    void navigate(int amount);

    std::string render(std::size_t columns, std::size_t rows);
    std::size_t match_count() const { return matches.size(); }

private:
    enum class Input { None, PacketId, Name, Hex };

    static std::string packet_id(std::int32_t identifier);
    static std::string indexed_name(const CaptureIndexEntry& entry);

    struct HiddenPacketType {
        PacketContext context;
        std::int32_t identifier;
    };

    std::string input_label() const;
    std::string search_status() const;
    void filter();
    void load();
    void apply_input();
    void advance_search();
    void cycle_session();
    void cycle_event();
    void cycle_payload();
    void clear_filters();
    void open_byte_inspector();
    std::expected<CapturedPacketSnapshot, std::string> selected_snapshot() const;
    void refresh_comparison();
    void escape(std::string_view sequence);
    void mouse(std::string_view sequence);
    void scroll_details(int amount);

    TuiPage page(std::size_t columns, std::size_t rows);
    ftxui::Element screen_view();
    const CapturedPacket* payload() const;

    TuiTextInput text_input;

    CaptureIndex& index;
    CaptureInspectionOptions options;
    CaptureFileAccess files;
    std::vector<std::size_t> matches;
    std::vector<std::size_t> candidates;
    CaptureAnalysis analysis;
    std::size_t search_position = 0;
    std::size_t search_unavailable = 0;
    std::size_t search_errors = 0;
    bool searching = false;
    bool search_cancelled = false;
    std::vector<HiddenPacketType> hidden_types;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    std::optional<CaptureRecord> current;
    std::vector<std::string> details;
    std::optional<CapturedPacketSnapshot> baseline;
    std::vector<std::string> comparison;
    bool comparison_view = false;
    TuiByteInspector inspector;
    std::string name_filter;
    std::string input;
    std::string message;
    Input editing = Input::None;
    CapturePayloadSelection payload_variant = CapturePayloadSelection::Original;
    bool detail_view = false;
    bool help_view = false;
    bool statistics_view = false;
    TuiListViewports list_viewports;
    TuiPage displayed;
    TuiPageAreas areas;
    TuiActionBar action_bar;
    ftxui::Component root;
    std::size_t render_columns = 0;
    std::size_t render_rows = 0;
    bool view_dirty = true;
    bool drawable = false;
};

int run_capture_browser(const CaptureInspectionOptions& options, std::ostream& output, std::ostream& errors);

}
