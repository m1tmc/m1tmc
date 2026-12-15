// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketVariationWorkspace.hpp"
#include "control/PacketTestRunWorkspace.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <filesystem>

namespace m1tmc {

class TuiPacketTesting {
public:
    explicit TuiPacketTesting(PacketVariationWorkspaceAccess access = {}, std::filesystem::path script_directory = {});
    void open(std::uint64_t session, const PacketDraft& draft);
    void close();

    bool input_active() const;
    void cancel_input();
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);

    void navigate(int offset);
    void scroll_to(std::size_t offset);
    bool select_control_row(std::size_t row);

    bool inspecting_bytes() const;
    bool select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend);
    bool byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse);
    void cancel_byte_drag();

    TuiPage render(std::size_t rows, std::size_t columns = 120, const TuiPaneSize& byte_pane = {}, bool toolbar = false);

    bool visible = false;

private:
    enum class Input { None, Recipe, JsonPath, ScriptPath, TestRun, EvidencePath, Timing, SettingsSave, SettingsLoad, Control, Confirmation };
    enum class Form { None, Variation, Fields, Execution };
    enum class Selection { Current, All, Range };

    static constexpr std::string_view DEFAULT_RECIPE = "bytes 16 0";

    void configure_variation();
    std::size_t control_count() const;
    void control_key(unsigned char value);
    void edit_control();
    void apply_control();
    void generate_configured_cases();

    void configure_execution();
    std::expected<PacketTestRunOptions, std::string> configured_execution() const;
    PacketTestRunOptions selected_options() const;
    std::size_t sendable_cases(const PacketTestRunOptions& options) const;

    void render_controls(TuiPage& page, std::size_t columns);
    bool program_running() const;
    void apply_input();

    bool generate_cases();
    bool generate_cases(const PacketVariationSettings& recipe);
    bool save_batch();

    bool review_test_run();
    void submit_test_run(const PacketTestRunOptions& options);
    void refresh_test_run();

    bool save_evidence();
    bool apply_settings();
    bool prepare_save_directory(const std::filesystem::path& file);
    const PacketTestRunCase* selected_test_run_case() const;
    const PacketTestRunResponse* selected_test_run_response() const;
    void describe_selection();

    TuiTextInput text_input;
    PacketVariationWorkspaceAccess access;
    std::filesystem::path script_directory;
    std::filesystem::path results_directory;
    TuiByteInspector inspector;

    std::optional<std::uint64_t> session;
    std::optional<PacketDraft> source;
    std::optional<PacketVariantBatch> batch;
    std::optional<PacketTestRunSnapshot> test_run;

    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    std::size_t selected_response = 0;
    std::uint64_t saving_run = 0;
    std::uint64_t preview_previous_run_id = 0;
    bool viewing_responses = false;
    bool configured_options = false;
    bool technical = false;

    Form form = Form::None;
    Selection selection = Selection::Current;
    PacketVariationMode variation = PacketVariationMode::FieldValues;
    std::vector<PacketFieldRange> fields;
    std::size_t selected_field = 0;
    std::size_t control_row = 0;

    std::string values;
    std::string byte_count = "16";
    std::string byte_seed = "0";
    std::string byte_offset;

    std::vector<std::string> execution;
    std::optional<PacketTestRunOptions> reviewed_options;
    PacketTestRunOptions run_options;

    Input editing = Input::None;
    std::string recipe_text{DEFAULT_RECIPE};
    std::string input;
    std::size_t input_cursor = 0;
    std::string message;
    std::string detail;
};

}
