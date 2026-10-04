#pragma once

#include "capture/CaptureIndex.hpp"
#include "capture/CaptureInspection.hpp"
#include "capture/CaptureComparison.hpp"
#include "ui/TerminalUi.hpp"
#include "ui/TuiByteInspector.hpp"

namespace m1tmc {

class CaptureBrowser {
public:
    CaptureBrowser(CaptureIndex& index, CaptureInspectionOptions options);
    TerminalView view();
    bool key(unsigned char value);
    void paste(unsigned char value);
    void back();
    void navigate(int amount);
    std::vector<std::string> render(std::size_t columns, std::size_t rows);
    std::size_t match_count() const { return matches.size(); }

private:
    void filter();
    void load();
    void apply_input();
    void advance_search();
    std::expected<CapturedPacketSnapshot, std::string> selected_snapshot() const;
    void refresh_comparison();
    void escape(std::string_view sequence);
    const CapturedPacket* payload() const;
    CaptureIndex& index;
    CaptureInspectionOptions options;
    std::vector<std::size_t> matches;
    std::vector<std::size_t> candidates;
    CaptureAnalysis analysis;
    std::size_t search_position = 0;
    std::size_t search_unavailable = 0;
    std::size_t search_errors = 0;
    bool searching = false;
    bool search_cancelled = false;
    std::vector<PacketContext> hidden_contexts;
    std::vector<std::int32_t> hidden_ids;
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
    unsigned char editing = 0;
    unsigned int payload_variant = 0;
    bool input_overflow = false;
    bool detail_view = false;
    bool help_view = false;
    bool statistics_view = false;
};

int run_capture_browser(const CaptureInspectionOptions& options, std::ostream& output, std::ostream& errors);

}
