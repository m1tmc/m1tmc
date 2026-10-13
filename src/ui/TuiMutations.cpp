#include "ui/TuiMutations.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_MUTATION_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_MUTATION_DETAIL_LINES = 16384;
constexpr size_t MUTATION_DISPLAY_ID_CHARACTERS = 12;

}

TuiMutations::TuiMutations(MutationWorkspaceAccess access, std::filesystem::path script_directory) : access(move(access)), script_directory(move(script_directory)) {}

void TuiMutations::open(uint64_t number, const PacketDraft& draft) {
    close();
    session = number;
    source = draft;
    visible = true;
    recipe_text = "bytes 16 772";
    message = "g opens the recipe editor. Generating, saving and copying cases sends nothing.";
    detail =
        "field <path> <value,value,...>\n"
        "field <path> boundaries\n"
        "bytes <1..64 cases> <seed> [payload offset]\n"
        "\n"
        "Examples:\n"
        "field slotId -1,0,1,8,9\n"
        "field x -1,0,1,100.5\n"
        "field flags.onGround false,true\n"
        "bytes 16 772\n"
        "bytes 16 772 1\n"
        "\n"
        "Each case starts from the same source snapshot. Byte cases xor one payload byte; packet ID, direction and protocol state stay unchanged.\n"
        "\n"
        "Limits: 64 cases, 4 KiB source/candidate payload. Rejected cases remain inspectable and cannot be copied to drafts or scripts. "
        "Validated means current validators passed; server acceptance is unverified. Opaque means layout is partial or unknown.\n"
        "\n"
        "Copy a case to a draft before using the existing send controls. Script export writes send statements but does not run them.\n"
        "\n"
        "r runs an explicit case range: <first case> <last case> <delay ms> [response ms]. Example: 1 4 250 500. "
        "Rejected cases are skipped. One case is queued at a time; pacing begins after its write confirmation. "
        "x or leaving this view cancels future cases. An already queued packet may still be written. "
        "Written confirms the socket write, not Minecraft acceptance.\n"
        "\n"
        "Response windows start after confirmed writes and do not overlap. The next case waits for both its delay and the response window. "
        "0 disables response observation. v shows retained original server packets; u opens a complete response in the read-only byte inspector. "
        "E saves the current run's evidence. Packet timing and packet-type summaries do not establish causation or acceptance.";
}

void TuiMutations::close() {
    if (visible && session && access.stop) {
        access.stop(*session);
    }
    visible = false;
    cancel_input();
    inspector.close();
    session.reset();
    source.reset();
    batch.reset();
    campaign.reset();
    selected = 0;
    detail_offset = 0;
    selected_response = 0;
    viewing_responses = false;
    message.clear();
    detail.clear();
}

void TuiMutations::cancel_input() {
    editing = Input::None;
    saving_run = 0;
    input.clear();
    inspector.cancel_input();
}

bool TuiMutations::input_active() const {
    return editing != Input::None || inspector.input_active();
}

void TuiMutations::describe_selection() {
    detail_offset = 0;
    if (batch && selected < batch->cases.size()) {
        detail = describe_packet_mutation_case(*batch, selected + 1);
    }
}

void TuiMutations::apply_input() {
    if (editing == Input::Recipe) {
        generate_cases();
    } else if (editing == Input::Campaign) {
        run_campaign();
    } else if (editing == Input::EvidencePath) {
        save_evidence();
    } else if (batch) {
        save_batch();
    }
    cancel_input();
}

void TuiMutations::generate_cases() {
    refresh_campaign();
    if (campaign && (campaign->status == PacketCampaignStatus::Running || campaign->status == PacketCampaignStatus::Stopping)) {
        message = "Stop the current campaign before generating another batch.";
        return;
    }
    const auto recipe = parse_packet_mutation_recipe(input);
    if (!recipe) {
        message = recipe.error();
        return;
    }
    if (!session || !source || !access.generate) {
        message = "Mutation workspace is unavailable for this session.";
        return;
    }

    auto generated = access.generate(*session, source->id, *recipe);
    if (!generated) {
        message = generated.error();
        return;
    }
    batch = move(*generated);
    campaign.reset();
    recipe_text = packet_mutation_recipe_text(batch->recipe);
    selected = 0;
    selected_response = 0;
    viewing_responses = false;
    describe_selection();
    message = "Generated " + to_string(batch->cases.size()) + " cases. Source draft unchanged; nothing sent.";
}

void TuiMutations::run_campaign() {
    const auto options = parse_packet_campaign_options(input);
    if (!options) {
        message = options.error();
        return;
    }
    if (!session || !batch || !access.run) {
        message = "Campaign workspace is unavailable for this session.";
        return;
    }
    const auto started = access.run(*session, batch->id, *options);
    if (!started) {
        message = started.error();
        return;
    }
    refresh_campaign();
    message = "Campaign started. x stops future cases; a queued packet may still be written.";
}

void TuiMutations::refresh_campaign() {
    if (!session || !batch || !access.campaign) {
        campaign.reset();
        return;
    }
    auto current = access.campaign();
    if (!current.run_id || current.session != *session || current.batch_id != batch->id) {
        campaign.reset();
        return;
    }
    if (!campaign || campaign->run_id != current.run_id || campaign->status != current.status || campaign->message != current.message) {
        message = current.message;
    }
    campaign = move(current);
}

const PacketCampaignCase* TuiMutations::selected_campaign_case() const {
    if (!campaign || !batch || selected >= batch->cases.size()) {
        return nullptr;
    }
    for (const auto& item : campaign->cases) {
        if (item.index == batch->cases[selected].index) {
            return &item;
        }
    }
    return nullptr;
}

const PacketCampaignResponse* TuiMutations::selected_campaign_response() const {
    const auto item = selected_campaign_case();
    if (!item || selected_response >= item->responses.packets.size()) {
        return nullptr;
    }
    return &item->responses.packets[selected_response];
}

void TuiMutations::save_evidence() {
    refresh_campaign();
    if (!campaign || campaign->run_id != saving_run) {
        message = "The campaign changed. Reopen the evidence save dialog.";
        return;
    }
    const auto saved = save_packet_campaign_evidence(input, *campaign);
    message = saved ? "Saved campaign evidence. Observations do not prove Minecraft acceptance." : saved.error();
}

void TuiMutations::save_batch() {
    if (input.empty()) {
        message = "A file path is required.";
        return;
    }
    const std::filesystem::path file(input);
    const bool script = editing == Input::ScriptPath;
    std::error_code error;
    if (script && !script_directory.empty() && file.parent_path() == script_directory) {
        std::filesystem::create_directories(script_directory, error);
    }
    if (error) {
        message = "Could not create the script directory: " + error.message();
        return;
    }

    const auto saved = script ? save_packet_mutation_script(file, *batch) : save_packet_mutations(file, *batch);
    if (!saved) {
        message = saved.error();
    } else if (script) {
        message = "Saved script; rejected cases omitted. Nothing run or sent.";
    } else {
        message = "Saved reproducible mutation batch. Nothing sent.";
    }
}

void TuiMutations::paste(unsigned char value) {
    size_t limit = MAXIMUM_MUTATION_PATH_CHARACTERS;
    if (editing == Input::Recipe) {
        limit = MAXIMUM_MUTATION_RECIPE_CHARACTERS;
    } else if (editing == Input::Campaign) {
        limit = MAXIMUM_CAMPAIGN_INPUT_CHARACTERS;
    }
    if (editing != Input::None && value >= ' ' && value < 127 && input.size() < limit) {
        input.push_back(static_cast<char>(value));
    }
}

void TuiMutations::navigate(int offset) {
    if (input_active()) {
        return;
    }
    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }
    if (viewing_responses) {
        refresh_campaign();
        const auto item = selected_campaign_case();
        if (item && !item->responses.packets.empty()) {
            selected_response = static_cast<size_t>(std::clamp(static_cast<long long>(selected_response) + offset, 0LL, static_cast<long long>(item->responses.packets.size() - 1)));
            detail_offset = 0;
        }
        return;
    }
    if (!batch || batch->cases.empty()) {
        return;
    }
    selected = static_cast<size_t>(std::clamp(static_cast<long long>(selected) + offset, 0LL, static_cast<long long>(batch->cases.size() - 1)));
    describe_selection();
}

void TuiMutations::escape(string_view sequence) {
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    }
    if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    }
    if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    }
    if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
    }
}

void TuiMutations::key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE) {
        if (input_active()) {
            cancel_input();
        } else {
            close();
        }
        return;
    }
    if (inspector.visible) {
        if (value == 'u') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return;
    }
    if (editing != Input::None) {
        if (value == '\r' || value == '\n') {
            apply_input();
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            if (!input.empty()) {
                input.pop_back();
            }
        } else {
            paste(value);
        }
        return;
    }
    if (value == 'g') {
        input = recipe_text;
        editing = Input::Recipe;
        return;
    }
    if (value == 'j') {
        navigate(1);
        return;
    }
    if (value == 'k') {
        navigate(-1);
        return;
    }
    if (value == '[') {
        detail_offset = detail_offset > 5 ? detail_offset - 5 : 0;
        return;
    }
    if (value == ']') {
        detail_offset = min(detail_offset + 5, MAXIMUM_MUTATION_DETAIL_LINES);
        return;
    }
    if (value == 'x') {
        message = session && access.stop ? access.stop(*session) : "No active campaign workspace.";
        return;
    }
    if (value == 'E') {
        refresh_campaign();
        if (!campaign) {
            message = "Run a campaign before saving evidence.";
            return;
        }
        saving_run = campaign->run_id;
        input = "campaign-" + to_string(saving_run) + "-evidence.json";
        editing = Input::EvidencePath;
        return;
    }
    if (value == 'v') {
        refresh_campaign();
        if (!selected_campaign_case()) {
            message = "Select a case included in the current campaign.";
            return;
        }
        viewing_responses = !viewing_responses;
        selected_response = 0;
        detail_offset = 0;
        return;
    }
    if (viewing_responses && value == 'u') {
        const auto response = selected_campaign_response();
        if (!response) {
            message = "No retained response packet selected.";
        } else if (response->payload_truncated) {
            message = "This payload is incomplete. Its metadata and hex prefix remain in the response details.";
        } else {
            const PacketHistoryEntry entry{response->sequence, response->context, response->packet, false};
            inspector.open(session.value_or(0), entry, "campaign response #" + to_string(response->sequence) + " read-only original server packet");
        }
        return;
    }
    if (!batch || selected >= batch->cases.size()) {
        message = "Generate a mutation preview first. Nothing sent.";
        return;
    }
    const auto& item = batch->cases[selected];
    if (viewing_responses && (value == 'r' || value == 'd')) {
        message = "Press v to return to cases before running or staging a candidate.";
        return;
    }
    if (value == 'r') {
        input = to_string(item.index) + " " + to_string(item.index) + " " + to_string(DEFAULT_CAMPAIGN_DELAY_MS) + " " + to_string(DEFAULT_CAMPAIGN_RESPONSE_MS);
        editing = Input::Campaign;
    } else if (value == 'd') {
        if (!session || !access.stage) {
            message = "No active draft workspace.";
        } else {
            const auto created = access.stage(*session, batch->id, item.index);
            message = created ? "Created draft " + to_string(*created) + " from case " + to_string(item.index) + ". Nothing sent; F2 opens drafts." : created.error();
        }
    } else if (value == 'u') {
        if (!item.packet) {
            message = "This rejected value has no encoded candidate payload.";
        } else {
            const PacketHistoryEntry candidate{batch->source.source_sequence, batch->source.context, *item.packet, false};
            const auto title = "mutation " + batch->id.substr(0, MUTATION_DISPLAY_ID_CHARACTERS) + ":" + to_string(item.index) + " read-only candidate";
            inspector.open(session.value_or(0), candidate, title);
        }
    } else if (value == 'w' || value == 'S') {
        editing = value == 'S' ? Input::ScriptPath : Input::JsonPath;
        const auto name = "mutations-" + batch->id.substr(0, MUTATION_DISPLAY_ID_CHARACTERS);
        input = value == 'S' ? (script_directory / (name + ".m1t")).string() : name + ".json";
    }
}

vector<string> TuiMutations::render(vector<string> screen, size_t columns) {
    refresh_campaign();
    if (inspector.visible) {
        return inspector.render(move(screen), columns);
    }
    if (columns < MINIMUM_TERMINAL_COLUMNS || screen.size() < MINIMUM_TERMINAL_ROWS) {
        return screen;
    }
    const size_t width = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    const size_t left_width = width / 3;
    const size_t right_width = width - left_width - 3;
    const size_t rows = screen.size() - 9;
    for (size_t row = 0; row < screen.size(); ++row) {
        screen[row].clear();
    }
    screen[0] = "MUTATION PREVIEW | Nothing sent";
    if (campaign) {
        size_t written = 0;
        size_t queued = 0;
        size_t skipped = 0;
        for (const auto& item : campaign->cases) {
            if (item.status == PacketCampaignCaseStatus::Written) {
                ++written;
            }
            if (item.status == PacketCampaignCaseStatus::Queued || item.status == PacketCampaignCaseStatus::Unconfirmed) {
                ++queued;
            }
            if (item.status == PacketCampaignCaseStatus::Skipped) {
                ++skipped;
            }
        }
        screen[0] = "MUTATIONS | Campaign " + to_string(campaign->run_id) + " " + string(packet_campaign_status_name(campaign->status));
        screen[1] = "Written " + to_string(written) + "/" + to_string(campaign->cases.size() - skipped) + " | queued " + to_string(queued)
            + " | skipped " + to_string(skipped) + " | response " + to_string(campaign->options.response_ms) + " ms";
    }
    if (source) {
        screen[2] = "Session " + to_string(session.value_or(0)) + " | source draft " + to_string(source->id) + " | " + packet_name(source->packet, source->context) + " | one saved source snapshot per batch";
    }
    screen[3] = "Recipe: " + (batch ? packet_mutation_recipe_text(batch->recipe) : recipe_text);
    screen[4] = batch ? "Batch " + batch->id.substr(0, MUTATION_DISPLAY_ID_CHARACTERS) + " | " + to_string(batch->cases.size()) + " cases | current validators only; server acceptance unverified" : "CASES | generate to preview field values or one-byte xor variations";
    string description = detail;
    if (campaign && batch && selected < batch->cases.size()) {
        for (const auto& item : campaign->cases) {
            if (item.index != batch->cases[selected].index) {
                continue;
            }
            description = "Campaign: " + string(packet_campaign_case_status_name(item.status)) + "\n"
                + (item.send_sequence ? "Send sequence: " + to_string(*item.send_sequence) + "\n" : "")
                + (item.error.empty() ? "" : item.error + "\n") + "\n" + describe_campaign_responses(item.responses) + "\n" + description;
            break;
        }
    }
    const auto active_case = selected_campaign_case();
    if (viewing_responses && active_case) {
        screen[4] = "SERVER OBSERVATIONS | case " + to_string(active_case->index) + " | " + to_string(active_case->responses.packets.size()) + " retained | v returns to cases";
        const auto response = selected_campaign_response();
        description = response ? describe_campaign_response(*response) : describe_campaign_responses(active_case->responses);
    }
    const auto details = wrap_terminal_lines(description, right_width);
    const size_t start = details.size() > rows ? min(detail_offset, details.size() - rows) : 0;
    const size_t cursor = viewing_responses ? selected_response : selected;
    const size_t first = cursor >= rows ? cursor - rows + 1 : 0;
    for (size_t row = 0; row < rows; ++row) {
        string left;
        if (viewing_responses && active_case && first + row < active_case->responses.packets.size()) {
            const auto& response = active_case->responses.packets[first + row];
            left = string(selected_response == first + row ? "> " : "  ") + "#" + to_string(response.sequence) + " " + packet_name(response.packet, response.context);
        } else if (!viewing_responses && batch && first + row < batch->cases.size()) {
            const auto& item = batch->cases[first + row];
            left = string(selected == first + row ? "> " : "  ") + to_string(item.index) + " " + string(packet_mutation_status_name(item.status));
            if (campaign) {
                for (const auto& sent : campaign->cases) {
                    if (sent.index == item.index) {
                        left += " | " + string(packet_campaign_case_status_name(sent.status));
                        break;
                    }
                }
            }
            left += " " + item.change;
        }
        left = terminal_text(left, left_width);
        left.resize(left_width, ' ');
        screen[6 + row] = left + " | " + (start + row < details.size() ? details[start + row] : "");
    }
    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = "g recipe | d draft | u bytes | r run | x stop | v replies | j/k";
    screen.back() = "[ ] details | w JSON | S script | E evidence | F2 drafts | Esc packets (stops)";
    if (editing != Input::None) {
        string prefix = "JSON path: ";
        if (editing == Input::Recipe) {
            prefix = "Recipe: ";
        } else if (editing == Input::ScriptPath) {
            prefix = "Script path: ";
        } else if (editing == Input::Campaign) {
            prefix = "Run first last delay response-ms: ";
        } else if (editing == Input::EvidencePath) {
            prefix = "Evidence path: ";
        }
        const auto available = width - prefix.size();
        screen[screen.size() - 2] = prefix + input.substr(input.size() > available ? input.size() - available : 0);
        screen.back() = "Enter applies locally | Ctrl+U clears | Esc cancels | Nothing sent; existing files are never overwritten";
        if (editing == Input::Campaign) {
            screen.back() = "Enter starts sending selected cases | Ctrl+U clears | Esc cancels";
        } else if (editing == Input::EvidencePath) {
            screen.back() = "Enter saves current run evidence | Ctrl+U clears | Esc cancels";
        }
    }
    for (auto& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

}
