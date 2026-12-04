// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiMutations.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

namespace {

constexpr size_t MAXIMUM_MUTATION_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_MUTATION_DETAIL_LINES = 16384;
constexpr size_t MUTATION_DISPLAY_ID_CHARACTERS = 12;

}

TuiMutations::TuiMutations(MutationWorkspaceAccess access, std::filesystem::path script_directory) : access(std::move(access)), script_directory(std::move(script_directory)) {
    campaign_directory = this->script_directory.empty() ? std::filesystem::path("m1tmc-campaigns") : this->script_directory.parent_path() / "campaigns";
}

void TuiMutations::open(uint64_t number, const PacketDraft& draft) {
    close();
    session = number;
    source = draft;
    visible = true;

    recipe_text = DEFAULT_RECIPE;
    run_options = PacketCampaignOptions{};
    run_options.response_ms = DEFAULT_CAMPAIGN_RESPONSE_MS;
    configured_options = false;

    fields.clear();
    auto map = draft.packet.payload.size() <= MAXIMUM_MUTATION_PAYLOAD ? make_packet_field_map(draft.packet, draft.context) : PacketFieldMap{};

    if (map.status == StructuredDecodeStatus::Complete) {
        for (auto& field : map.fields) {
            if (field.encoding && !packet_field_value_type(*field.encoding).empty()) {
                fields.push_back(std::move(field));
            }
        }
    }

    selected_field = 0;
    selection = Selection::Current;
    variation = fields.empty() ? PacketMutationMode::ByteXor : PacketMutationMode::FieldValues;
    byte_count = "16";
    byte_seed = "0";
    byte_offset.clear();
    values.clear();

    technical = false;

    configure_variation();
}

void TuiMutations::close() {
    if (visible) {
        refresh_campaign();

        if (experiment_running() && session && access.stop) {
            access.stop(*session);
        }
    }

    visible = false;
    cancel_input();
    inspector.close();
    session.reset();
    source.reset();
    batch.reset();
    campaign.reset();

    preview_previous_run_id = 0;
    selected = 0;
    detail_offset = 0;
    selected_response = 0;
    viewing_responses = false;

    message.clear();
    detail.clear();
}

bool TuiMutations::input_active() const {
    return form != Form::None || editing != Input::None || inspector.input_active();
}

void TuiMutations::cancel_input() {
    editing = Input::None;
    form = Form::None;
    reviewed_options.reset();
    saving_run = 0;
    input.clear();
    text_input.reset();
    inspector.cancel_input();
}

void TuiMutations::key(unsigned char value) {
    if (inspector.visible) {
        if (value == 'u' || (value == TERMINAL_KEY_ESCAPE && !inspector.input_active())) {
            inspector.close();
        } else {
            inspector.key(value);
        }

        return;
    }

    if (value == TERMINAL_KEY_ESCAPE) {
        if (editing == Input::Control || editing == Input::Confirmation) {
            editing = Input::None;
            reviewed_options.reset();
            input.clear();
            text_input.reset();
        } else if (form == Form::Fields) {
            form = Form::Variation;
            control_row = 0;
        } else if (input_active()) {
            cancel_input();
        } else {
            close();
        }

        return;
    }

    if (editing == Input::Confirmation) {
        if ((value == '\r' || value == '\n') && reviewed_options) {
            const auto options = *reviewed_options;
            editing = Input::None;
            submit_campaign(options);
        }

        return;
    }

    if (editing == Input::Control) {
        if (value == '\r' || value == '\n') {
            apply_control();
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            input_cursor = 0;
            text_input.reset();
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            text_input.backspace(input, input_cursor);
        } else {
            paste(value);
        }

        return;
    }

    if (form != Form::None) {
        control_key(value);
        return;
    }

    if (editing != Input::None) {
        if (value == '\r' || value == '\n') {
            apply_input();
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            text_input.reset();
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            text_input.backspace(input);
        } else {
            paste(value);
        }

        return;
    }

    if (value == 'N') {
        configure_variation();
        return;
    }

    if (value == 's' || value == 'r') {
        configure_execution();
        return;
    }

    if (value == 'i') {
        technical = !technical;
        describe_selection();
        return;
    }

    if (value == 'g') {
        input = recipe_text;
        editing = Input::Recipe;
        return;
    }

    if (value == 't' || value == 'p' || value == 'l') {
        if (value == 't') {
            input = to_string(run_options.first_case) + " " + to_string(run_options.last_case) + " " + to_string(run_options.delay_ms) + " " +
                to_string(run_options.response_ms);
            editing = Input::Timing;
        } else {
            input = value == 'p' ? (campaign_directory / "campaign-settings.json").string() : "";
            editing = value == 'p' ? Input::SettingsSave : Input::SettingsLoad;
        }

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
        message = session && access.stop ? access.stop(*session) : community_messages().text("tui.mutations.no_active_campaign_workspace");
        return;
    }

    if (value == 'E') {
        refresh_campaign();

        if (!campaign) {
            message = community_messages().text("tui.mutations.run_a_campaign_before_saving_evidence");
            return;
        }

        saving_run = campaign->run_id;
        const auto saved_at = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        input = (campaign_directory / ("campaign-" + to_string(saving_run) + "-" + to_string(saved_at) + "-evidence.json")).string();
        editing = Input::EvidencePath;
        return;
    }

    if (value == 'v') {
        refresh_campaign();

        if (!selected_campaign_case()) {
            message = community_messages().text("tui.mutations.select_a_case_included_in_the_current_campaign");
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
            message = community_messages().text("tui.mutations.no_retained_response_packet_selected");
        } else if (response->payload_truncated) {
            message = community_messages().text("tui.mutations.this_payload_is_incomplete_its_metadata_and_hex_prefix");
        } else {
            const PacketHistoryEntry entry{response->sequence, response->context, response->packet, false};
            inspector.open(session.value_or(0), entry, community_messages().text("tui.mutations.campaign_response_read_only_original_server_packet", {{"response_sequence", to_string(response->sequence)}}));
        }

        return;
    }

    if (!batch || selected >= batch->cases.size()) {
        message = community_messages().text("tui.mutations.generate_a_mutation_preview_first");
        return;
    }

    const auto& item = batch->cases[selected];

    if (viewing_responses && (value == 'R' || value == 'd')) {
        message = community_messages().text("tui.mutations.press_v_to_return_to_cases_before_running_or");
        return;
    }

    if (value == 'R') {
        const auto first = configured_options ? run_options.first_case : item.index;
        const auto last = configured_options ? run_options.last_case : item.index;
        input = to_string(first) + " " + to_string(last) + " " + to_string(run_options.delay_ms) + " " + to_string(run_options.response_ms);
        editing = Input::Campaign;
    } else if (value == 'd') {
        if (!session || !access.stage) {
            message = community_messages().text("tui.mutations.no_active_draft_workspace");
        } else {
            const auto created = access.stage(*session, batch->id, item.index);
            message = created ? community_messages().text("tui.mutations.created_draft_from_case_open_f2_repeater_to_edit", {{"created", to_string(*created)}, {"item_index", to_string(item.index)}}) : created.error();
        }
    } else if (value == 'o') {
        const PacketHistoryEntry original{batch->source.source_sequence, batch->source.context, batch->source.packet, false};
        inspector.open(session.value_or(0), original, community_messages().text("tui.mutations.experiment_original_read_only_source_snapshot"));
    } else if (value == 'u') {
        if (!item.packet) {
            message = community_messages().text("tui.mutations.rejected_candidate");
        } else {
            const PacketHistoryEntry candidate{batch->source.source_sequence, batch->source.context, *item.packet, false};
            const auto title = community_messages().text("tui.mutations.read_only_candidate", {{"batch", batch->id.substr(0, MUTATION_DISPLAY_ID_CHARACTERS)}, {"index", to_string(item.index)}});
            inspector.open(session.value_or(0), candidate, title);
        }
    } else if (value == 'w' || value == 'S') {
        editing = value == 'S' ? Input::ScriptPath : Input::JsonPath;
        const auto name = "mutations-" + batch->id.substr(0, MUTATION_DISPLAY_ID_CHARACTERS);
        input = value == 'S' ? (script_directory / (name + ".m1t")).string() : (campaign_directory / (name + ".json")).string();
    }
}

void TuiMutations::paste(unsigned char value) {
    size_t limit = MAXIMUM_MUTATION_PATH_CHARACTERS;

    if (editing == Input::Recipe) {
        limit = MAXIMUM_MUTATION_RECIPE_CHARACTERS;
    } else if (editing == Input::Campaign || editing == Input::Timing) {
        limit = MAXIMUM_CAMPAIGN_INPUT_CHARACTERS;
    } else if (editing == Input::Control) {
        limit = form == Form::Variation && variation == PacketMutationMode::FieldValues ? MAXIMUM_MUTATION_RECIPE_CHARACTERS : MAXIMUM_CAMPAIGN_INPUT_CHARACTERS;
    }

    if (editing != Input::None && editing != Input::Confirmation) {
        const bool expression = editing == Input::Recipe || editing == Input::Campaign || editing == Input::Timing;

        if (editing == Input::Control) {
            text_input.insert(input, input_cursor, value, limit);
        } else {
            text_input.append(input, value, limit, expression ? TuiTextLines::Whitespace : TuiTextLines::Single);
        }

        if (text_input.failed()) {
            message = text_input.error();
        }
    }
}

void TuiMutations::escape(string_view sequence) {
    if (editing == Input::Control) {
        tui_edit_text(input, input_cursor, sequence);
        return;
    }

    if (form != Form::None && editing == Input::None) {
        if (const auto step = terminal_vertical_step(sequence)) {
            control_key(*step < 0 ? 'k' : 'j');
        } else if (sequence == "\x1b[Z") {
            control_key('k');
        }

        return;
    }

    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }

    if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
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

void TuiMutations::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }

    detail_offset = offset;
}

bool TuiMutations::inspecting_bytes() const {
    return inspector.visible;
}

bool TuiMutations::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.visible && inspector.select_at(page, areas, x, y, extend);
}

bool TuiMutations::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiMutations::cancel_byte_drag() {
    inspector.cancel_drag();
}

void TuiMutations::apply_input() {
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }

    const auto purpose = editing;
    bool applied = false;

    if (purpose == Input::Recipe) {
        applied = generate_cases();
    } else if (purpose == Input::Campaign) {
        applied = run_campaign();
    } else if (purpose == Input::EvidencePath) {
        applied = save_evidence();
    } else if (purpose == Input::Timing || purpose == Input::SettingsSave || purpose == Input::SettingsLoad) {
        applied = apply_settings();
    } else if (batch) {
        applied = save_batch();
    }

    if (applied && editing == purpose) {
        editing = Input::None;
        saving_run = 0;
        input.clear();
        text_input.reset();
    }
}

bool TuiMutations::generate_cases() {
    const auto recipe = parse_packet_mutation_recipe(input);

    if (!recipe) {
        message = recipe.error();
        return false;
    }

    return generate_cases(*recipe);
}

bool TuiMutations::generate_cases(const PacketMutationRecipe& recipe) {
    refresh_campaign();

    if (experiment_running()) {
        message = community_messages().text("tui.mutations.stop_the_experiment_before_generating_another_set_of_variants");
        return false;
    }

    if (!session || !source || !access.generate) {
        message = community_messages().text("tui.mutations.mutation_workspace_is_unavailable_for_this_session");
        return false;
    }

    auto generated = access.generate(*session, source->id, recipe);

    if (!generated) {
        message = generated.error();
        return false;
    }

    if (campaign) {
        preview_previous_run_id = campaign->run_id;
    } else if (access.campaign) {
        const auto previous = access.campaign();

        if (
            previous.session == *session &&
            previous.batch_id == generated->id &&
            previous.status != PacketCampaignStatus::Running &&
            previous.status != PacketCampaignStatus::Stopping
        ) {
            preview_previous_run_id = previous.run_id;
        }
    }

    batch = std::move(*generated);
    form = Form::None;
    technical = false;
    campaign.reset();
    recipe_text = packet_mutation_recipe_text(batch->recipe);
    selected = 0;
    selected_response = 0;
    viewing_responses = false;
    describe_selection();
    message = community_messages().text("tui.mutations.generated_preview_cases", {}, batch->cases.size());

    return true;
}

bool TuiMutations::run_campaign() {
    auto options = parse_packet_campaign_options(input);

    if (!options) {
        message = options.error();
        return false;
    }

    if (!session || !batch || !access.run) {
        message = community_messages().text("tui.mutations.campaign_workspace_is_unavailable_for_this_session");
        return false;
    }

    options->write_timeout_ms = run_options.write_timeout_ms;

    if (options->last_case > batch->cases.size()) {
        message = community_messages().text("tui.mutations.choose_a_range_within_the_generated_cases");
        return false;
    }

    if (sendable_cases(*options) == 0) {
        message = community_messages().text("tui.mutations.no_sendable_variants_in_this_selection_invalid_cases_stay");
        return false;
    }

    run_options = *options;
    selection = Selection::Range;
    execution = {
        to_string(options->first_case),
        to_string(options->last_case),
        to_string(options->delay_ms),
        to_string(options->response_ms),
        to_string(options->write_timeout_ms)
    };
    form = Form::Execution;
    reviewed_options = *options;
    editing = Input::Confirmation;
    input.clear();

    return true;
}

void TuiMutations::submit_campaign(const PacketCampaignOptions& options) {
    if (!session || !batch || !access.run) {
        message = community_messages().text("tui.mutations.experiment_execution_is_unavailable_for_this_session");
        return;
    }

    const auto started = access.run(*session, batch->id, options);

    if (!started) {
        message = started.error();
        return;
    }

    run_options = options;
    preview_previous_run_id = 0;
    configured_options = true;
    selection = Selection::Range;
    form = Form::None;
    reviewed_options.reset();
    refresh_campaign();
    message = community_messages().text("tui.mutations.experiment_started");
}

void TuiMutations::refresh_campaign() {
    if (!session || !batch || !access.campaign) {
        campaign.reset();
        return;
    }

    auto current = access.campaign();

    if (!current.run_id || current.run_id == preview_previous_run_id || current.session != *session || current.batch_id != batch->id) {
        campaign.reset();
        return;
    }

    if (!campaign || campaign->run_id != current.run_id || campaign->status != current.status || campaign->message != current.message) {
        switch (current.status) {
            case PacketCampaignStatus::Running:
                message = community_messages().text("tui.mutations.experiment_running");
                break;
            case PacketCampaignStatus::Stopping:
                message = community_messages().text("tui.mutations.stopping_future_cases_queued_writes_may_finish");
                break;
            case PacketCampaignStatus::Completed:
                message = community_messages().text("tui.mutations.experiment_finished_review_the_results_below");
                break;
            case PacketCampaignStatus::Stopped:
                message = community_messages().text("tui.mutations.experiment_stopped");
                break;
            default:
                message = current.message;
                break;
        }
    }

    campaign = std::move(current);
}

bool TuiMutations::experiment_running() const {
    return campaign && (campaign->status == PacketCampaignStatus::Running || campaign->status == PacketCampaignStatus::Stopping);
}

size_t TuiMutations::sendable_cases(const PacketCampaignOptions& options) const {
    return std::ranges::count_if(batch->cases, [&](const auto& item) {
        return
            item.index >= options.first_case &&
            item.index <= options.last_case &&
            packet_mutation_can_stage(item);
    });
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

void TuiMutations::describe_selection() {
    detail_offset = 0;

    if (batch && selected < batch->cases.size()) {
        const auto& item = batch->cases[selected];

        if (technical) {
            detail = describe_packet_mutation_case(*batch, item.index);
            return;
        }

        detail = describe_packet_mutation_changes(*batch, item.index);
    }
}

bool TuiMutations::save_batch() {
    if (input.empty()) {
        message = community_messages().text("tui.mutations.a_file_path_is_required");
        return false;
    }

    const std::filesystem::path file(input);
    const bool script = editing == Input::ScriptPath;

    if (!prepare_save_directory(file)) {
        return false;
    }

    std::error_code error;

    if (script && !script_directory.empty() && file.parent_path() == script_directory) {
        std::filesystem::create_directories(script_directory, error);
    }

    if (error) {
        message = community_messages().text("tui.mutations.could_not_create_the_script_directory", {{"error_message", error.message()}});
        return false;
    }

    const auto saved = script ? save_packet_mutation_script(file, *batch) : save_packet_mutations(file, *batch);

    if (!saved) {
        message = saved.error();
        return false;
    } else if (script) {
        message = community_messages().text("tui.mutations.saved_script_rejected_cases_omitted_nothing_run_or_sent");
    } else {
        message = community_messages().text("tui.mutations.mutation_batch_saved");
    }

    return true;
}

bool TuiMutations::save_evidence() {
    refresh_campaign();

    if (!campaign || campaign->run_id != saving_run) {
        message = community_messages().text("tui.mutations.the_campaign_changed_reopen_the_evidence_save_dialog");
        return false;
    }

    if (!prepare_save_directory(input)) {
        return false;
    }

    const auto saved = save_packet_campaign_evidence(input, *campaign);
    message = saved ? community_messages().text("tui.mutations.results_saved") : saved.error();

    return saved.has_value();
}

bool TuiMutations::apply_settings() {
    if (editing == Input::SettingsSave) {
        const auto recipe = parse_packet_mutation_recipe(recipe_text);

        if (!recipe) {
            message = recipe.error();
            return false;
        }

        if (!prepare_save_directory(input)) {
            return false;
        }

        const auto saved = save_packet_campaign_settings(input, {*recipe, selected_options()});
        message = saved ? community_messages().text("tui.mutations.saved_recipe_and_timing_settings_f7_opens_saved_files") : saved.error();
        return saved.has_value();
    }

    refresh_campaign();

    if (experiment_running()) {
        message = community_messages().text("tui.mutations.stop_the_current_campaign_before_changing_settings");
        return false;
    }

    if (editing == Input::Timing) {
        auto options = parse_packet_campaign_options(input);

        if (!options) {
            message = options.error();
            return false;
        }

        options->write_timeout_ms = run_options.write_timeout_ms;
        run_options = *options;
        configured_options = true;
        selection = Selection::Range;
        message = community_messages().text("tui.mutations.timing_settings_updated");
        return true;
    }

    const auto loaded = load_packet_campaign_settings(input);

    if (!loaded) {
        message = loaded.error();
        return false;
    }

    if (loaded->recipe.mode != PacketMutationMode::ByteXor && std::ranges::find(fields, loaded->recipe.field, &PacketFieldRange::path) == fields.end()) {
        message = community_messages().text("tui.mutations.saved_field_is_unavailable_in_this_source_packet_choose");
        return false;
    }

    recipe_text = packet_mutation_recipe_text(loaded->recipe);
    run_options = loaded->options;
    configured_options = true;
    selection = Selection::Range;
    form = Form::None;
    control_row = 0;
    variation = loaded->recipe.mode;

    if (variation == PacketMutationMode::ByteXor) {
        byte_count = to_string(loaded->recipe.count);
        byte_seed = to_string(loaded->recipe.seed);
        byte_offset = loaded->recipe.offset ? to_string(*loaded->recipe.offset) : "";
    } else {
        const auto field = std::ranges::find(fields, loaded->recipe.field, &PacketFieldRange::path);

        if (field != fields.end()) {
            selected_field = static_cast<size_t>(field - fields.begin());
        }

        values.clear();

        for (const auto& value : loaded->recipe.values) {
            if (!values.empty()) {
                values += ',';
            }

            values += value;
        }
    }

    batch.reset();
    campaign.reset();
    viewing_responses = false;
    selected = 0;
    selected_response = 0;
    detail_offset = 0;
    detail.clear();
    message = community_messages().text("tui.mutations.settings_loaded_configure_variants_to_generate_a_fresh_preview");

    return true;
}

bool TuiMutations::prepare_save_directory(const std::filesystem::path& file) {
    if (file.parent_path() == campaign_directory) {
        std::error_code error;
        std::filesystem::create_directories(campaign_directory, error);

        if (error) {
            message = community_messages().text("tui.mutations.could_not_create_the_campaign_directory", {{"error_message", error.message()}});
            return false;
        }
    }

    return true;
}

}
