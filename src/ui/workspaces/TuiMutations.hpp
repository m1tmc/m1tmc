// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/MutationWorkspace.hpp"
#include "control/PacketCampaignWorkspace.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <filesystem>

namespace m1tmc {

class TuiMutations {
public:
    explicit TuiMutations(MutationWorkspaceAccess access = {}, std::filesystem::path script_directory = {});
    void open(std::uint64_t session, const PacketDraft& draft);
    void close();
    void cancel_input();
    bool input_active() const;
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    void navigate(int offset);
    void scroll_to(std::size_t offset);
    TuiPage render(std::size_t rows, std::size_t columns = 120);
    bool visible = false;

private:
    TuiTextInput text_input;
    enum class Input { None, Recipe, JsonPath, ScriptPath, Campaign, EvidencePath, Timing, SettingsSave, SettingsLoad };
    void apply_input();
    void generate_cases();
    void save_batch();
    void run_campaign();
    void refresh_campaign();
    void save_evidence();
    void apply_settings();
    bool prepare_save_directory(const std::filesystem::path& file);
    const PacketCampaignCase* selected_campaign_case() const;
    const PacketCampaignResponse* selected_campaign_response() const;
    void describe_selection();
    static constexpr std::string_view DEFAULT_RECIPE = "bytes 16 0";
    MutationWorkspaceAccess access;
    std::filesystem::path script_directory;
    std::filesystem::path campaign_directory;
    TuiByteInspector inspector;
    std::optional<std::uint64_t> session;
    std::optional<PacketDraft> source;
    std::optional<PacketMutationBatch> batch;
    std::optional<PacketCampaignSnapshot> campaign;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    std::size_t selected_response = 0;
    std::uint64_t saving_run = 0;
    bool viewing_responses = false;
    bool configured_options = false;
    PacketCampaignOptions run_options;
    Input editing = Input::None;
    std::string recipe_text{DEFAULT_RECIPE};
    std::string input;
    std::string message;
    std::string detail;
};

}
