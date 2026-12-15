// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketTestRunWorkspace.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

namespace m1tmc {

class TuiTestResults {
public:
    explicit TuiTestResults(std::filesystem::path directory = {});
    void open();
    void close();
    bool go_back();

    bool input_active() const;
    void cancel_input();
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);

    void navigate(int offset);
    void scroll_to(std::size_t offset);
    std::string copy_selection() const;

    bool inspecting_bytes() const;
    bool select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend);
    bool byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse);
    void cancel_byte_drag();

    TuiPage render(std::size_t rows, std::size_t columns = 120, const TuiPaneSize& byte_pane = {}, bool toolbar = false);

private:
    enum class View { Files, Run, Settings, Variants, Comparison };
    enum class Input { None, File, Directory, Filter };

    void refresh_files();
    void preview_file();
    bool load_file(const std::filesystem::path& file);
    void inspect_packet();
    static std::string investigation_summary(const SavedPacketInvestigation& investigation);

    TuiTextInput text_input;
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
    std::vector<std::string> file_labels;

    std::filesystem::path current_file;
    std::filesystem::path baseline_file;
    std::string current_label;
    std::string baseline_label;

    std::optional<PacketTestRunSnapshot> current;
    std::optional<PacketVariantBatch> variants;
    std::optional<SavedPacketInvestigation> preview;
    std::filesystem::path preview_path;
    std::string preview_error;
    std::string filter;
    std::optional<PacketTestRunSnapshot> baseline;
    std::optional<PacketTestRunSettings> settings;

    TuiByteInspector inspector;
    View view = View::Files;
    Input editing = Input::None;

    std::size_t selected = 0;
    std::size_t selected_case = 0;
    std::size_t selected_response = 0;
    std::size_t detail_offset = 0;
    bool responses = false;
    bool technical = false;

    std::string input;
    std::string directory_error;
    std::string message;
};

}
