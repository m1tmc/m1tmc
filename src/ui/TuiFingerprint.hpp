#pragma once

#include "research/FingerprintComparison.hpp"
#include "ui/TuiByteInspector.hpp"

#include <functional>

namespace m1tmc {

struct FingerprintWorkspaceAccess {
    std::function<FingerprintSnapshot()> snapshot = {};
    std::string target = {};
};

class TuiFingerprint {
public:
    explicit TuiFingerprint(FingerprintWorkspaceAccess access = {});
    void open();
    void close();
    void refresh();
    void key(unsigned char value);
    void escape(std::string_view sequence);
    void navigate(int offset);
    void paste_character(unsigned char value);
    void cancel_input();
    bool input_active() const;
    const FingerprintFinding* selected_finding() const;
    const FingerprintEvidence* selected_evidence() const;
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns);
    bool visible = false;

private:
    enum class View { Findings, Evidence, Packet };
    enum class Input { None, Filter, Export, Open, Compare, BaselineSession };
    void reload();
    void rebuild();
    void cycle_session();
    void open_evidence();
    void open_packet(bool bytes);
    void open_request();
    void clear_packet();
    void back();
    void begin_file(Input purpose);
    void finish_file_input();
    void export_snapshot();
    void select_baseline_session();
    void show_archive(FingerprintArchive loaded);
    void input_key(unsigned char value);
    void page_key(unsigned char value);
    void comparison_key(unsigned char value);
    void select_comparison_side(unsigned char value);
    std::string view_name() const;
    std::string snapshot_label() const;
    std::string source_label() const;
    std::string finding_label(const FingerprintFinding& finding) const;
    std::string input_prompt() const;
    std::string input_label() const;
    void render_footer(std::vector<std::string>& screen, std::size_t width) const;
    void open_comparison();
    void change_comparison_side();
    const FingerprintSnapshot& evidence_snapshot() const;
    std::vector<std::string> render_comparison(std::vector<std::string> screen, std::size_t columns);
    std::vector<std::string> details() const;
    FingerprintWorkspaceAccess access;
    FingerprintSnapshot snapshot;
    FingerprintReport findings;
    std::optional<FingerprintArchive> archive;
    std::optional<FingerprintArchive> pending_current;
    std::optional<FingerprintArchive> pending_baseline;
    std::optional<FingerprintComparison> comparison;
    std::size_t comparison_selected = 0;
    bool comparing = false;
    bool comparison_evidence = false;
    bool comparison_after = true;
    std::vector<std::size_t> finding_rows;
    std::vector<std::size_t> evidence_rows;
    std::vector<std::uint64_t> sessions;
    std::optional<FingerprintFinding> parent;
    std::optional<FingerprintEvidence> pinned;
    std::vector<std::string> packet_details;
    TuiByteInspector inspector;
    View view = View::Findings;
    std::uint64_t session = 0;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    std::string filter;
    std::string input;
    std::string message;
    bool paused = false;
    Input input_purpose = Input::None;
    bool input_overflow = false;
};

}
