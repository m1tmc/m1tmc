#pragma once

#include "control/MutationWorkspace.hpp"
#include "ui/TuiByteInspector.hpp"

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
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns = 120);
    bool visible = false;

private:
    enum class Input { None, Recipe, JsonPath, ScriptPath, Campaign, EvidencePath };
    void apply_input();
    void generate_cases();
    void save_batch();
    void run_campaign();
    void refresh_campaign();
    void save_evidence();
    const PacketCampaignCase* selected_campaign_case() const;
    const PacketCampaignResponse* selected_campaign_response() const;
    void describe_selection();
    MutationWorkspaceAccess access;
    std::filesystem::path script_directory;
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
    Input editing = Input::None;
    std::string recipe_text = "bytes 16 772";
    std::string input;
    std::string message;
    std::string detail;
};

}
