// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintComparison.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <functional>
#include <map>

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
    bool go_back();
    void escape(std::string_view sequence);
    void navigate(int offset);
    void paste_character(unsigned char value);
    void cancel_input();
    bool input_active() const;

    const FingerprintFinding* selected_finding() const;
    const FingerprintEvidence* selected_evidence() const;

    void scroll_to(std::size_t offset);
    std::string copy_selection() const;
    TuiPage render(std::size_t rows, std::size_t columns, const TuiPaneSize& byte_pane = {}, bool toolbar = false);

    bool select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend);
    bool byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse);
    void cancel_byte_drag();
    bool inspecting_bytes() const { return inspector.visible; }

    bool visible = false;

private:
    enum class View { Findings, Evidence, Packet };
    enum class Category { All, Observed, Claims, Inferences, Conflicts };
    enum class Input { None, Filter, Export, Open, Compare, BaselineSession };

    static std::string escaped_value(std::string_view value);
    static std::string field_label(std::string_view key);
    static std::string group_label(std::string_view key);
    static std::string kind_label(FingerprintFindingKind kind);
    static std::vector<std::string> evidence_lines(const FingerprintEvidence& evidence);

    void reload();
    void rebuild();
    const std::vector<std::size_t>* selected_group() const;
    std::string finding_summary(const FingerprintFinding& finding) const;
    bool matches_category(FingerprintFindingKind kind) const;
    void select_category(Category next);
    std::string category_name() const;
    std::string category_description() const;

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
    std::string input_prompt() const;
    void render_footer(TuiPage& page, std::size_t width) const;

    void open_comparison();
    void change_comparison_side();
    const FingerprintSnapshot& evidence_snapshot() const;
    TuiPage render_comparison(std::size_t rows, std::size_t columns);

    std::vector<std::string> details() const;

    TuiTextInput text_input;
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
    std::map<std::size_t, std::vector<std::size_t>> finding_groups;
    std::optional<std::pair<std::uint64_t, std::string>> group_scope;
    std::vector<std::size_t> evidence_rows;
    std::vector<std::uint64_t> sessions;
    std::optional<FingerprintFinding> parent;
    std::optional<FingerprintEvidence> pinned;
    std::vector<std::string> packet_details;
    TuiByteInspector inspector;
    View view = View::Findings;
    Category category = Category::All;
    std::uint64_t session = 0;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    std::string filter;
    std::string input;
    std::string message;
    bool paused = false;
    bool technical_details = false;
    Input input_purpose = Input::None;
};

}
