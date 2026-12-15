// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiPacketTesting.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketVariantArchive.hpp"
#include "control/PacketVariantInspection.hpp"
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

constexpr size_t MAXIMUM_VARIATION_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_VARIATION_DETAIL_LINES = 16384;
constexpr size_t VARIANT_DISPLAY_ID_CHARACTERS = 12;

}

TuiPacketTesting::TuiPacketTesting(PacketVariationWorkspaceAccess access, std::filesystem::path script_directory) : access(std::move(access)), script_directory(std::move(script_directory)) {
    results_directory = this->script_directory.empty() ? std::filesystem::path("m1tmc-campaigns") : this->script_directory.parent_path() / "campaigns";
}

void TuiPacketTesting::open(uint64_t number, const PacketDraft& draft) {
    close();
    session = number;
    source = draft;
    visible = true;

    recipe_text = DEFAULT_RECIPE;
    run_options = PacketTestRunOptions{};
    run_options.response_ms = DEFAULT_TEST_RUN_RESPONSE_MS;
    configured_options = false;

    fields.clear();
    auto map = draft.packet.payload.size() <= MAXIMUM_VARIATION_PAYLOAD ? make_packet_field_map(draft.packet, draft.context) : PacketFieldMap{};

    if (map.status == StructuredDecodeStatus::Complete) {
        for (auto& field : map.fields) {
            if (field.encoding && !packet_field_value_type(*field.encoding).empty()) {
                fields.push_back(std::move(field));
            }
        }
    }

    selected_field = 0;
    selection = Selection::Current;
    variation = fields.empty() ? PacketVariationMode::ByteXor : PacketVariationMode::FieldValues;
    byte_count = "16";
    byte_seed = "0";
    byte_offset.clear();
    values.clear();

    technical = false;

    configure_variation();
}

void TuiPacketTesting::close() {
    if (visible) {
        refresh_test_run();

        if (program_running() && session && access.stop) {
            access.stop(*session);
        }
    }

    visible = false;
    cancel_input();
    inspector.close();
    session.reset();
    source.reset();
    batch.reset();
    test_run.reset();

    preview_previous_run_id = 0;
    selected = 0;
    detail_offset = 0;
    selected_response = 0;
    viewing_responses = false;

    message.clear();
    detail.clear();
}

bool TuiPacketTesting::input_active() const {
    return form != Form::None || editing != Input::None || inspector.input_active();
}

void TuiPacketTesting::cancel_input() {
    message.clear();
    editing = Input::None;
    form = Form::None;
    reviewed_options.reset();
    saving_run = 0;
    input.clear();
    text_input.reset();
    inspector.cancel_input();
}

void TuiPacketTesting::key(unsigned char value) {
    if (inspector.visible) {
        if (value == 'u' || (value == TERMINAL_KEY_ESCAPE && !inspector.input_active())) {
            inspector.close();
        } else {
            inspector.key(value);
        }

        return;
    }

    if (value == TERMINAL_KEY_ESCAPE) {
        message.clear();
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
            submit_test_run(options);
        }

        return;
    }

    if (editing == Input::Control) {
        if (value == '\r' || value == '\n') {
            apply_control();
        } else if (value == TERMINAL_KEY_CLEAR) {
            message.clear();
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
            message.clear();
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
        message.clear();
        input = recipe_text;
        editing = Input::Recipe;
        return;
    }

    if (value == 't' || value == 'p' || value == 'l') {
        message.clear();
        if (value == 't') {
            input = to_string(run_options.first_case) + " " + to_string(run_options.last_case) + " " + to_string(run_options.delay_ms) + " " +
                to_string(run_options.response_ms);
            editing = Input::Timing;
        } else {
            input = value == 'p' ? (results_directory / "campaign-settings.json").string() : "";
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
        detail_offset = min(detail_offset + 5, MAXIMUM_VARIATION_DETAIL_LINES);
        return;
    }

    if (value == 'x') {
        message = session && access.stop ? access.stop(*session) : community_messages().text("tui.mutations.no_active_campaign_workspace");
        return;
    }

    if (value == 'E') {
        refresh_test_run();

        if (!test_run) {
            message = community_messages().text("tui.mutations.run_a_campaign_before_saving_evidence");
            return;
        }

        message.clear();
        saving_run = test_run->run_id;
        const auto saved_at = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        input = (results_directory / ("campaign-" + to_string(saving_run) + "-" + to_string(saved_at) + "-evidence.json")).string();
        editing = Input::EvidencePath;
        return;
    }

    if (value == 'v') {
        refresh_test_run();

        if (!selected_test_run_case()) {
            message = community_messages().text("tui.mutations.select_a_case_included_in_the_current_campaign");
            return;
        }

        viewing_responses = !viewing_responses;
        selected_response = 0;
        detail_offset = 0;
        return;
    }

    if (viewing_responses && value == 'u') {
        const auto response = selected_test_run_response();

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
        message.clear();
        const auto first = configured_options ? run_options.first_case : item.index;
        const auto last = configured_options ? run_options.last_case : item.index;
        input = to_string(first) + " " + to_string(last) + " " + to_string(run_options.delay_ms) + " " + to_string(run_options.response_ms);
        editing = Input::TestRun;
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
            const auto title = community_messages().text("tui.mutations.read_only_candidate", {{"batch", batch->id.substr(0, VARIANT_DISPLAY_ID_CHARACTERS)}, {"index", to_string(item.index)}});
            inspector.open(session.value_or(0), candidate, title);
        }
    } else if (value == 'w' || value == 'S') {
        message.clear();
        editing = value == 'S' ? Input::ScriptPath : Input::JsonPath;
        const auto name = "mutations-" + batch->id.substr(0, VARIANT_DISPLAY_ID_CHARACTERS);
        input = value == 'S' ? (script_directory / (name + ".m1t")).string() : (results_directory / (name + ".json")).string();
    }
}

void TuiPacketTesting::paste(unsigned char value) {
    size_t limit = MAXIMUM_VARIATION_PATH_CHARACTERS;

    if (editing == Input::Recipe) {
        limit = MAXIMUM_VARIATION_RECIPE_CHARACTERS;
    } else if (editing == Input::TestRun || editing == Input::Timing) {
        limit = MAXIMUM_TEST_RUN_INPUT_CHARACTERS;
    } else if (editing == Input::Control) {
        limit = form == Form::Variation && variation == PacketVariationMode::FieldValues ? MAXIMUM_VARIATION_RECIPE_CHARACTERS : MAXIMUM_TEST_RUN_INPUT_CHARACTERS;
    }

    if (editing != Input::None && editing != Input::Confirmation) {
        const bool expression = editing == Input::Recipe || editing == Input::TestRun || editing == Input::Timing;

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

void TuiPacketTesting::escape(string_view sequence) {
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

void TuiPacketTesting::navigate(int offset) {
    if (input_active()) {
        return;
    }

    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }

    if (viewing_responses) {
        refresh_test_run();
        const auto item = selected_test_run_case();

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

void TuiPacketTesting::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }

    detail_offset = offset;
}

bool TuiPacketTesting::inspecting_bytes() const {
    return inspector.visible;
}

bool TuiPacketTesting::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.visible && inspector.select_at(page, areas, x, y, extend);
}

bool TuiPacketTesting::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiPacketTesting::cancel_byte_drag() {
    inspector.cancel_drag();
}

void TuiPacketTesting::apply_input() {
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }

    const auto purpose = editing;
    bool applied = false;

    if (purpose == Input::Recipe) {
        applied = generate_cases();
    } else if (purpose == Input::TestRun) {
        applied = review_test_run();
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

bool TuiPacketTesting::generate_cases() {
    const auto recipe = parse_packet_variation_settings(input);

    if (!recipe) {
        message = recipe.error();
        return false;
    }

    return generate_cases(*recipe);
}

bool TuiPacketTesting::generate_cases(const PacketVariationSettings& recipe) {
    refresh_test_run();

    if (program_running()) {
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

    if (test_run) {
        preview_previous_run_id = test_run->run_id;
    } else if (access.test_run) {
        const auto previous = access.test_run();

        if (
            previous.session == *session &&
            previous.batch_id == generated->id &&
            previous.status != PacketTestRunStatus::Running &&
            previous.status != PacketTestRunStatus::Stopping
        ) {
            preview_previous_run_id = previous.run_id;
        }
    }

    batch = std::move(*generated);
    form = Form::None;
    technical = false;
    test_run.reset();
    recipe_text = packet_variation_settings_text(batch->recipe);
    selected = 0;
    selected_response = 0;
    viewing_responses = false;
    describe_selection();
    message.clear();

    return true;
}

bool TuiPacketTesting::review_test_run() {
    auto options = parse_packet_test_run_options(input);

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

void TuiPacketTesting::submit_test_run(const PacketTestRunOptions& options) {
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
    refresh_test_run();
    message = community_messages().text("tui.mutations.experiment_started");
}

void TuiPacketTesting::refresh_test_run() {
    if (!session || !batch || !access.test_run) {
        test_run.reset();
        return;
    }

    auto current = access.test_run();

    if (!current.run_id || current.run_id == preview_previous_run_id || current.session != *session || current.batch_id != batch->id) {
        test_run.reset();
        return;
    }

    if (!test_run || test_run->run_id != current.run_id || test_run->status != current.status || test_run->message != current.message) {
        switch (current.status) {
            case PacketTestRunStatus::Running:
                message = community_messages().text("tui.mutations.experiment_running");
                break;
            case PacketTestRunStatus::Stopping:
                message = community_messages().text("tui.mutations.stopping_future_cases_queued_writes_may_finish");
                break;
            case PacketTestRunStatus::Completed:
                message = community_messages().text("tui.mutations.experiment_finished_review_the_results_below");
                break;
            case PacketTestRunStatus::Stopped:
                message = community_messages().text("tui.mutations.experiment_stopped");
                break;
            default:
                message = current.message;
                break;
        }
    }

    test_run = std::move(current);
}

bool TuiPacketTesting::program_running() const {
    return test_run && (test_run->status == PacketTestRunStatus::Running || test_run->status == PacketTestRunStatus::Stopping);
}

size_t TuiPacketTesting::sendable_cases(const PacketTestRunOptions& options) const {
    return std::ranges::count_if(batch->cases, [&](const auto& item) {
        return
            item.index >= options.first_case &&
            item.index <= options.last_case &&
            packet_variant_can_stage(item);
    });
}

const PacketTestRunCase* TuiPacketTesting::selected_test_run_case() const {
    if (!test_run || !batch || selected >= batch->cases.size()) {
        return nullptr;
    }

    for (const auto& item : test_run->cases) {
        if (item.index == batch->cases[selected].index) {
            return &item;
        }
    }

    return nullptr;
}

const PacketTestRunResponse* TuiPacketTesting::selected_test_run_response() const {
    const auto item = selected_test_run_case();

    if (!item || selected_response >= item->responses.packets.size()) {
        return nullptr;
    }

    return &item->responses.packets[selected_response];
}

void TuiPacketTesting::describe_selection() {
    detail_offset = 0;

    if (batch && selected < batch->cases.size()) {
        const auto& item = batch->cases[selected];

        if (technical) {
            detail = describe_packet_variant_case(*batch, item.index);
            return;
        }

        detail = describe_packet_variant_changes(*batch, item.index);
    }
}

bool TuiPacketTesting::save_batch() {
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

    const auto saved = script ? save_packet_variant_script(file, *batch) : save_packet_variants(file, *batch);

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

bool TuiPacketTesting::save_evidence() {
    refresh_test_run();

    if (!test_run || test_run->run_id != saving_run) {
        message = community_messages().text("tui.mutations.the_campaign_changed_reopen_the_evidence_save_dialog");
        return false;
    }

    if (!prepare_save_directory(input)) {
        return false;
    }

    const auto saved = save_packet_test_run_evidence(input, *test_run);
    message = saved ? community_messages().text("tui.mutations.results_saved") : saved.error();

    return saved.has_value();
}

bool TuiPacketTesting::apply_settings() {
    if (editing == Input::SettingsSave) {
        const auto recipe = parse_packet_variation_settings(recipe_text);

        if (!recipe) {
            message = recipe.error();
            return false;
        }

        if (!prepare_save_directory(input)) {
            return false;
        }

        const auto saved = save_packet_test_run_settings(input, {*recipe, selected_options()});
        message = saved ? community_messages().text("tui.mutations.saved_recipe_and_timing_settings_f7_opens_saved_files") : saved.error();
        return saved.has_value();
    }

    refresh_test_run();

    if (program_running()) {
        message = community_messages().text("tui.mutations.stop_the_current_campaign_before_changing_settings");
        return false;
    }

    if (editing == Input::Timing) {
        auto options = parse_packet_test_run_options(input);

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

    const auto loaded = load_packet_test_run_settings(input);

    if (!loaded) {
        message = loaded.error();
        return false;
    }

    if (loaded->recipe.mode != PacketVariationMode::ByteXor && std::ranges::find(fields, loaded->recipe.field, &PacketFieldRange::path) == fields.end()) {
        message = community_messages().text("tui.mutations.saved_field_is_unavailable_in_this_source_packet_choose");
        return false;
    }

    recipe_text = packet_variation_settings_text(loaded->recipe);
    run_options = loaded->options;
    configured_options = true;
    selection = Selection::Range;
    form = Form::None;
    control_row = 0;
    variation = loaded->recipe.mode;

    if (variation == PacketVariationMode::ByteXor) {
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
    test_run.reset();
    viewing_responses = false;
    selected = 0;
    selected_response = 0;
    detail_offset = 0;
    detail.clear();
    message = community_messages().text("tui.mutations.settings_loaded_configure_variants_to_generate_a_fresh_preview");

    return true;
}

bool TuiPacketTesting::prepare_save_directory(const std::filesystem::path& file) {
    if (file.parent_path() == results_directory) {
        std::error_code error;
        std::filesystem::create_directories(results_directory, error);

        if (error) {
            message = community_messages().text("tui.mutations.could_not_create_the_campaign_directory", {{"error_message", error.message()}});
            return false;
        }
    }

    return true;
}

}
