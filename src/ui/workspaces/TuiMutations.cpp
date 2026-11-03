// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiMutations.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "ui/components/TuiLayout.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <utility>

namespace m1tmc {

using std::min;
using std::move;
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

TuiMutations::TuiMutations(MutationWorkspaceAccess access, std::filesystem::path script_directory)
    : access(move(access)), script_directory(move(script_directory)) {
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
                fields.push_back(move(field));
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

void TuiMutations::cancel_input() {
    editing = Input::None;
    form = Form::None;
    reviewed_options.reset();
    saving_run = 0;
    input.clear();
    text_input.reset();
    inspector.cancel_input();
}

bool TuiMutations::inspecting_bytes() const {
    return inspector.visible;
}

bool TuiMutations::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.visible && inspector.select_at(page, areas, x, y, extend);
}

bool TuiMutations::input_active() const {
    return form != Form::None || editing != Input::None || inspector.input_active();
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
        message = "Stop the experiment before generating another set of variants.";
        return false;
    }
    if (!session || !source || !access.generate) {
        message = "Mutation workspace is unavailable for this session.";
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
        if (previous.session == *session && previous.batch_id == generated->id && previous.status != PacketCampaignStatus::Running &&
            previous.status != PacketCampaignStatus::Stopping) {
            preview_previous_run_id = previous.run_id;
        }
    }
    batch = move(*generated);
    form = Form::None;
    technical = false;
    campaign.reset();
    recipe_text = packet_mutation_recipe_text(batch->recipe);
    selected = 0;
    selected_response = 0;
    viewing_responses = false;
    describe_selection();
    message = "Generated " + to_string(batch->cases.size()) + " cases. Source draft unchanged; nothing sent.";
    return true;
}

bool TuiMutations::run_campaign() {
    auto options = parse_packet_campaign_options(input);
    if (!options) {
        message = options.error();
        return false;
    }
    if (!session || !batch || !access.run) {
        message = "Campaign workspace is unavailable for this session.";
        return false;
    }
    options->write_timeout_ms = run_options.write_timeout_ms;
    if (options->last_case > batch->cases.size()) {
        message = "Choose a range within the generated cases.";
        return false;
    }
    if (std::ranges::none_of(batch->cases, [&](const auto& item) {
            return item.index >= options->first_case && item.index <= options->last_case && packet_mutation_can_stage(item);
        })) {
        message = "No sendable variants in this selection. Invalid cases stay inspectable.";
        return false;
    }
    run_options = *options;
    selection = Selection::Range;
    execution = {to_string(options->first_case), to_string(options->last_case), to_string(options->delay_ms), to_string(options->response_ms),
        to_string(options->write_timeout_ms)};
    form = Form::Execution;
    reviewed_options = *options;
    editing = Input::Confirmation;
    input.clear();
    return true;
}

void TuiMutations::submit_campaign(const PacketCampaignOptions& options) {
    if (!session || !batch || !access.run) {
        message = "Experiment execution is unavailable for this session.";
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
    message = "Experiment started. Socket writes do not prove Minecraft acceptance.";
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
                message = "Experiment running.";
                break;
            case PacketCampaignStatus::Stopping:
                message = "Stopping future cases; queued writes may finish.";
                break;
            case PacketCampaignStatus::Completed:
                message = "Experiment finished. Minecraft acceptance unverified.";
                break;
            case PacketCampaignStatus::Stopped:
                message = "Experiment stopped.";
                break;
            default:
                message = current.message;
                break;
        }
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

bool TuiMutations::save_evidence() {
    refresh_campaign();
    if (!campaign || campaign->run_id != saving_run) {
        message = "The campaign changed. Reopen the evidence save dialog.";
        return false;
    }
    if (!prepare_save_directory(input)) {
        return false;
    }
    const auto saved = save_packet_campaign_evidence(input, *campaign);
    message = saved ? "Saved results. Minecraft acceptance remains unverified." : saved.error();
    return saved.has_value();
}

bool TuiMutations::prepare_save_directory(const std::filesystem::path& file) {
    if (file.parent_path() == campaign_directory) {
        std::error_code error;
        std::filesystem::create_directories(campaign_directory, error);
        if (error) {
            message = "Could not create the campaign directory: " + error.message();
            return false;
        }
    }
    return true;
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
        message = saved ? "Saved recipe and timing settings. F7 opens saved files." : saved.error();
        return saved.has_value();
    }
    refresh_campaign();
    if (campaign && (campaign->status == PacketCampaignStatus::Running || campaign->status == PacketCampaignStatus::Stopping)) {
        message = "Stop the current campaign before changing settings.";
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
        message = "Timing settings updated. Nothing sent; r opens the explicit run dialog.";
        return true;
    }
    const auto loaded = load_packet_campaign_settings(input);
    if (!loaded) {
        message = loaded.error();
        return false;
    }
    if (loaded->recipe.mode != PacketMutationMode::ByteXor && std::ranges::find(fields, loaded->recipe.field, &PacketFieldRange::path) == fields.end()) {
        message = "Saved field is unavailable in this source packet. Choose a matching source or adapt an advanced recipe.";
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
    message = "Settings loaded. Configure variants to generate a fresh preview. Nothing sent.";
    return true;
}

bool TuiMutations::save_batch() {
    if (input.empty()) {
        message = "A file path is required.";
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
        message = "Could not create the script directory: " + error.message();
        return false;
    }

    const auto saved = script ? save_packet_mutation_script(file, *batch) : save_packet_mutations(file, *batch);
    if (!saved) {
        message = saved.error();
        return false;
    } else if (script) {
        message = "Saved script; rejected cases omitted. Nothing run or sent.";
    } else {
        message = "Saved reproducible mutation batch. Nothing sent.";
    }
    return true;
}

bool TuiMutations::experiment_running() const {
    return campaign && (campaign->status == PacketCampaignStatus::Running || campaign->status == PacketCampaignStatus::Stopping);
}

void TuiMutations::configure_variation() {
    refresh_campaign();
    if (experiment_running()) {
        message = "Stop the experiment before changing variants.";
        return;
    }
    form = Form::Variation;
    control_row = 0;
    viewing_responses = false;
    message.clear();
    if (!fields.empty() && values.empty()) {
        const auto& field = fields[selected_field];
        values = field.value;
        if (packet_field_value_type(*field.encoding) == "boolean") {
            values = "false,true";
        }
        for (const auto& [number, label] : field.encoding->choices) {
            if (field.value == label + " (" + number + ")") {
                values = number;
                break;
            }
        }
    }
}

PacketCampaignOptions TuiMutations::selected_options() const {
    auto options = run_options;
    if (batch && !batch->cases.empty()) {
        if (selection == Selection::Current) {
            options.first_case = batch->cases[selected].index;
            options.last_case = options.first_case;
        } else if (selection == Selection::All) {
            options.first_case = batch->cases.front().index;
            options.last_case = batch->cases.back().index;
        }
    }
    return options;
}

void TuiMutations::configure_execution() {
    refresh_campaign();
    if (viewing_responses) {
        message = "Press v to return to cases before configuring a run.";
        return;
    }
    if (!batch || experiment_running()) {
        message = "Generate variants and stop any active experiment before configuring a run.";
        return;
    }
    const auto options = selected_options();
    execution = {to_string(options.first_case), to_string(options.last_case), to_string(options.delay_ms), to_string(options.response_ms),
        to_string(options.write_timeout_ms)};
    form = Form::Execution;
    control_row = 0;
    message.clear();
}

std::expected<PacketCampaignOptions, string> TuiMutations::configured_execution() const {
    auto current = selected_options();
    const auto first = selection == Selection::Range ? execution[0] : to_string(current.first_case);
    const auto last = selection == Selection::Range ? execution[1] : to_string(current.last_case);
    auto parsed = parse_packet_campaign_options(first + " " + last + " " + execution[2] + " " + execution[3]);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    const auto& timeout = execution[4];
    const auto number = std::from_chars(timeout.data(), timeout.data() + timeout.size(), parsed->write_timeout_ms);
    if (timeout.empty() || number.ec != std::errc{} || number.ptr != timeout.data() + timeout.size()) {
        return std::unexpected("Write timeout must be a whole number of milliseconds.");
    }
    const auto valid = validate_packet_campaign_options(*parsed);
    if (!valid) {
        return std::unexpected(valid.error());
    }
    if (!batch || parsed->last_case > batch->cases.size()) {
        return std::unexpected("Choose a range within the generated cases.");
    }
    return parsed;
}

bool TuiMutations::select_control_row(size_t row) {
    if (form == Form::None || editing != Input::None) {
        return false;
    }
    const size_t count = form == Form::Fields ? fields.size() : form == Form::Execution ? 6 :
        variation == PacketMutationMode::ByteXor ? 3 : variation == PacketMutationMode::FieldValues ? 2 : 1;
    if (row >= count) {
        return false;
    }
    if (form == Form::Fields) {
        selected_field = row;
    } else {
        control_row = row;
    }
    return true;
}

void TuiMutations::edit_control() {
    if (form == Form::Fields) {
        values.clear();
        configure_variation();
        return;
    }
    if (form == Form::Variation && variation != PacketMutationMode::ByteXor && control_row == 0) {
        if (!fields.empty()) {
            form = Form::Fields;
        }
        return;
    }
    if (form == Form::Execution && control_row == 0) {
        selection = selection == Selection::Current ? Selection::All : selection == Selection::All ? Selection::Range : Selection::Current;
        return;
    }
    if (form == Form::Execution && control_row <= 2 && selection != Selection::Range) {
        message = "Choose Case range to edit its first and last case.";
        return;
    }
    if (form == Form::Execution) {
        input = execution[control_row - 1];
    } else if (variation == PacketMutationMode::ByteXor) {
        input = control_row == 0 ? byte_count : control_row == 1 ? byte_seed : byte_offset;
    } else {
        input = values;
    }
    text_input.reset();
    input_cursor = input.size();
    editing = Input::Control;
}

void TuiMutations::apply_control() {
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }
    if (form == Form::Execution || (variation == PacketMutationMode::ByteXor && (control_row != 2 || !input.empty()))) {
        uint64_t number = 0;
        const auto parsed = std::from_chars(input.data(), input.data() + input.size(), number);
        if (input.empty() || parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size()) {
            message = "Enter a whole number; times use milliseconds.";
            return;
        }
    }
    if (form == Form::Execution) {
        execution[control_row - 1] = input;
    } else if (variation == PacketMutationMode::ByteXor) {
        if (control_row == 0) {
            byte_count = input;
        } else if (control_row == 1) {
            byte_seed = input;
        } else {
            byte_offset = input;
        }
    } else {
        values = input;
    }
    input.clear();
    editing = Input::None;
    text_input.reset();
    message.clear();
}

void TuiMutations::generate_configured_cases() {
    if (!source || source->packet.payload.empty() || source->packet.payload.size() > MAXIMUM_MUTATION_PAYLOAD) {
        message = "Source must contain 1.." + to_string(MAXIMUM_MUTATION_PAYLOAD) + " payload bytes.";
        return;
    }
    if (variation == PacketMutationMode::ByteXor) {
        input = "bytes " + byte_count + " " + byte_seed + (byte_offset.empty() ? "" : " " + byte_offset);
    } else if (!fields.empty()) {
        input = "field " + fields[selected_field].path + " " + (variation == PacketMutationMode::FieldBoundaries ? "boundaries" : values);
    } else {
        message = "No compatible decoded fields. Use Raw bytes.";
        return;
    }
    auto recipe = parse_packet_mutation_recipe(input);
    input.clear();
    if (!recipe) {
        message = recipe.error();
        return;
    }
    if (variation == PacketMutationMode::FieldValues && recipe->mode == PacketMutationMode::FieldBoundaries) {
        recipe->mode = PacketMutationMode::FieldValues;
        recipe->values = {"boundaries"};
    }
    generate_cases(*recipe);
}

void TuiMutations::control_key(unsigned char value) {
    if (value == 'g') {
        form = Form::None;
        input = recipe_text;
        editing = Input::Recipe;
        return;
    }
    if (value == 'l') {
        form = Form::None;
        input.clear();
        editing = Input::SettingsLoad;
        return;
    }
    if (form == Form::Variation && value >= '1' && value <= '3') {
        if (value != '3' && fields.empty()) {
            message = "Field variations require a fully decoded, editable field. Raw bytes remain available.";
            return;
        }
        variation = value == '1' ? PacketMutationMode::FieldValues : value == '2' ? PacketMutationMode::FieldBoundaries : PacketMutationMode::ByteXor;
        control_row = 0;
        message.clear();
    } else if (form == Form::Execution && value >= '1' && value <= '3') {
        selection = value == '1' ? Selection::Current : value == '2' ? Selection::All : Selection::Range;
        control_row = 0;
    } else if (form == Form::Variation && value == 'G') {
        generate_configured_cases();
    } else if (form == Form::Execution && (value == 'c' || value == 's')) {
        const auto options = configured_execution();
        if (!options) {
            message = options.error();
            return;
        }
        if (value == 's') {
            run_options = *options;
            configured_options = true;
            form = Form::None;
            message = "Test selection and timing updated. Nothing sent.";
        } else if (!access.run) {
            message = "Experiment execution is unavailable for this session.";
        } else if (std::ranges::none_of(batch->cases, [&](const auto& item) {
                       return item.index >= options->first_case && item.index <= options->last_case && packet_mutation_can_stage(item);
                   })) {
            message = "No sendable variants in this selection. Invalid cases stay inspectable.";
        } else {
            reviewed_options = *options;
            editing = Input::Confirmation;
        }
    } else if (value == '\r' || value == '\n') {
        edit_control();
    } else if (value == '\t' || value == 'j' || value == 'k') {
        const size_t count = form == Form::Fields ? fields.size() : form == Form::Execution ? 6 :
            variation == PacketMutationMode::ByteXor ? 3 : variation == PacketMutationMode::FieldValues ? 2 : 1;
        const auto row = form == Form::Fields ? selected_field : control_row;
        select_control_row(value == '\t' ? (row + 1) % std::max(size_t{1}, count) :
            static_cast<size_t>(std::clamp(static_cast<long long>(row) + (value == 'k' ? -1 : 1), 0LL, static_cast<long long>(count ? count - 1 : 0))));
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
            selected_response = static_cast<size_t>(
                std::clamp(static_cast<long long>(selected_response) + offset, 0LL, static_cast<long long>(item->responses.packets.size() - 1)));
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
    if (editing == Input::Control) {
        tui_edit_line(input, input_cursor, sequence);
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
        const auto saved_at = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        input = (campaign_directory / ("campaign-" + to_string(saving_run) + "-" + to_string(saved_at) + "-evidence.json")).string();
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
    if (viewing_responses && (value == 'R' || value == 'd')) {
        message = "Press v to return to cases before running or staging a candidate.";
        return;
    }
    if (value == 'R') {
        const auto first = configured_options ? run_options.first_case : item.index;
        const auto last = configured_options ? run_options.last_case : item.index;
        input = to_string(first) + " " + to_string(last) + " " + to_string(run_options.delay_ms) + " " + to_string(run_options.response_ms);
        editing = Input::Campaign;
    } else if (value == 'd') {
        if (!session || !access.stage) {
            message = "No active draft workspace.";
        } else {
            const auto created = access.stage(*session, batch->id, item.index);
            message =
                created ? "Created draft " + to_string(*created) + " from case " + to_string(item.index) + ". Nothing sent; F2 opens drafts." : created.error();
        }
    } else if (value == 'o') {
        const PacketHistoryEntry original{batch->source.source_sequence, batch->source.context, batch->source.packet, false};
        inspector.open(session.value_or(0), original, "Experiment original | read-only source snapshot");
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
        input = value == 'S' ? (script_directory / (name + ".m1t")).string() : (campaign_directory / (name + ".json")).string();
    }
}

void TuiMutations::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }
    detail_offset = offset;
}

void TuiMutations::render_controls(TuiPage& page, size_t columns) {
    page.primary.compact = true;
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = control_row;
    page.shortcuts = {"Arrows/Tab select | Enter edits | Esc back"};
    if (form == Form::Variation) {
        page.primary.title = "Create variants | local";
        page.sections = {{"1 Field values", '1', !fields.empty(), variation == PacketMutationMode::FieldValues},
            {"2 Boundary values", '2', !fields.empty(), variation == PacketMutationMode::FieldBoundaries},
            {"3 Raw bytes", '3', true, variation == PacketMutationMode::ByteXor}};
        if (variation == PacketMutationMode::ByteXor) {
            page.primary.lines = {"Variants       " + byte_count, "Random seed    " + byte_seed,
                "Byte offset    " + (byte_offset.empty() ? string("Any payload byte") : byte_offset)};
            page.status.push_back("Advanced: change one payload byte per variant; deterministic seed.");
            if (fields.empty()) {
                page.status.push_back("No fully decoded, editable fields. Raw-byte variants are available.");
            }
        } else {
            page.primary.lines = {"Field          " + fields[selected_field].path};
            if (variation == PacketMutationMode::FieldValues) {
                page.primary.lines.push_back("Values         " + values);
                page.status.push_back("One variant per value; JSON quotes preserve commas inside text. Source stays unchanged.");
            } else {
                page.status.push_back("Generate supported numeric/boolean boundary values, including invalid cases.");
            }
        }
        const bool source_available = source && !source->packet.payload.empty() && source->packet.payload.size() <= MAXIMUM_MUTATION_PAYLOAD;
        if (!source_available) {
            page.status.push_back("Source must contain 1.." + to_string(MAXIMUM_MUTATION_PAYLOAD) + " payload bytes.");
        }
        page.actions = {{"Enter Edit", '\r'}, {"G Generate variants", 'G', source_available && static_cast<bool>(access.generate)}, {"g Advanced recipe", 'g'},
            {"l Load settings", 'l'}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
    } else if (form == Form::Fields) {
        page.primary.title = "Choose a field";
        page.primary.selected = selected_field;
        for (const auto& field : fields) {
            page.primary.lines.push_back(field.path + " = " + field.value);
        }
        if (selected_field < fields.size()) {
            const auto& field = fields[selected_field];
            page.secondary.title = "Selected field";
            page.secondary.lines = {"Path: " + field.path, "Type: " + field.type, "Original: " + field.value,
                "Payload range: " + to_string(field.offset) + " + " + to_string(field.length) + " bytes"};
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " = " + number);
            }
            page.stacked = columns < 110;
            page.primary_columns = columns / 2;
        }
        page.actions = {{"Enter Use field", '\r'}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
    } else {
        const auto options = selected_options();
        page.primary.title = "Run experiment | settings";
        page.sections = {{"1 Current case", '1', true, selection == Selection::Current}, {"2 All cases", '2', true, selection == Selection::All},
            {"3 Case range", '3', true, selection == Selection::Range}};
        const string scope = selection == Selection::Current ? "Current case #" + to_string(options.first_case) :
            selection == Selection::All ? "All generated cases" : "Case range";
        const auto first = selection == Selection::Range ? execution[0] : to_string(options.first_case);
        const auto last = selection == Selection::Range ? execution[1] : to_string(options.last_case);
        page.primary.lines = {"Test cases     " + scope, "First case     " + first, "Last case      " + last,
            "Delay          " + execution[2] + " ms", "Observe after  " + execution[3] + " ms", "Write timeout  " + execution[4] + " ms"};
        page.primary.styles.resize(6);
        if (selection != Selection::Range) {
            page.primary.styles[1] = {{0, page.primary.lines[1].size(), TuiTone::Muted}};
            page.primary.styles[2] = {{0, page.primary.lines[2].size(), TuiTone::Muted}};
        }
        page.status.push_back("Invalid cases are skipped. Stop cancels future cases; queued traffic may still be written.");
        const auto configured = configured_execution();
        const bool sendable = configured && std::ranges::any_of(batch->cases, [&](const auto& item) {
            return item.index >= configured->first_case && item.index <= configured->last_case && packet_mutation_can_stage(item);
        });
        page.secondary.title = configured ? "Selection summary" : "Check settings";
        if (!configured) {
            page.secondary.lines = {configured.error()};
            page.secondary.styles = {{{0, configured.error().size(), TuiTone::Error}}};
        } else {
            const auto valid = std::count_if(batch->cases.begin(), batch->cases.end(), [&](const auto& item) {
                return item.index >= configured->first_case && item.index <= configured->last_case && packet_mutation_can_stage(item);
            });
            page.secondary.lines = {to_string(valid) + " sendable variants | " + to_string(configured->last_case - configured->first_case + 1 - valid) + " skipped",
                "Review run opens the final transmission confirmation.", "Socket writes and subsequent traffic do not prove server acceptance."};
        }
        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.actions = {{"Enter Change", '\r'}, {"s Apply selection", 's'}, {"c Review run", 'c', sendable && static_cast<bool>(access.run)}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
    }
    if (editing == Input::Control) {
        const auto separator = page.primary.lines[control_row].find("    ");
        const string label = page.primary.lines[control_row].substr(0, separator) + ": ";
        const size_t available = columns > label.size() + 1 ? columns - label.size() - 1 : 0;
        page.prompt = label + tui_text_tail(input.substr(0, input_cursor) + '_' + input.substr(input_cursor), available);
        page.primary.lines[control_row] = label + tui_text_tail(input.substr(0, input_cursor) + '_' + input.substr(input_cursor), available);
        page.actions = {{"Enter Apply locally", '\r'}, {"Esc Cancel edit", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {"Enter applies locally | Ctrl+U clear | Esc cancels edit"};
    } else if (editing == Input::Confirmation && reviewed_options) {
        const auto& options = *reviewed_options;
        size_t invalid = 0;
        for (const auto& item : batch->cases) {
            if (item.index >= options.first_case && item.index <= options.last_case && !packet_mutation_can_stage(item)) {
                ++invalid;
            }
        }
        page.secondary = {};
        page.primary.title = "Confirm experiment | sends live traffic";
        page.sections.clear();
        page.primary.selectable = false;
        page.primary.selected.reset();
        page.primary.lines = {"Selected cases " + to_string(options.first_case) + ".." + to_string(options.last_case),
            "Invalid cases  " + to_string(invalid) + " skipped", "Delay          " + to_string(options.delay_ms) + " ms",
            "Observation    " + to_string(options.response_ms) + " ms", "Write timeout  " + to_string(options.write_timeout_ms) + " ms"};
        page.primary.styles.clear();
        page.actions = {{"Enter Start experiment", '\r', static_cast<bool>(access.run), false, true}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {"Explicit confirmation required | Minecraft acceptance remains unverified"};
    }
}

TuiPage TuiMutations::render(size_t rows, size_t columns) {
    refresh_campaign();
    if (inspector.visible) {
        return inspector.render(rows, columns);
    }
    TuiPage page;
    page.investigation = true;
    page.title = "Packet experiments | Variants";
    if (source) {
        page.status.push_back("Repeater draft " + to_string(source->id) + " | " + packet_name(source->packet, source->context));
    }
    if (form != Form::None) {
        render_controls(page, columns);
        page.message = message;
        page.message_tone = TuiTone::Error;
        return page;
    }
    page.primary.title = "Test cases";
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.selected = selected;
    page.primary.selectable = batch.has_value();
    page.stacked = columns < 110;
    page.primary_columns = columns * 55 / 100;
    string description = detail;
    const auto* active_case = selected_campaign_case();
    if (campaign) {
        page.title = "Packet experiments | Run " + to_string(campaign->run_id) + " | " + string(packet_campaign_status_name(campaign->status));
        page.status = tui_experiment_summary(*campaign);
        page.status.push_back("Generated: " + to_string(batch->cases.size()) + " | not selected: " + to_string(batch->cases.size() - campaign->cases.size()));
        if (active_case) {
            description = tui_experiment_case_summary(*active_case) + "\n\n" + description;
        } else {
            description = "Not selected for this run. No transmission attempted.\n\n" + description;
        }
    } else if (batch) {
        size_t invalid = 0;
        for (const auto& item : batch->cases) {
            if (!packet_mutation_can_stage(item)) {
                ++invalid;
            }
        }
        page.status.push_back("Generated: " + to_string(batch->cases.size()) + " | invalid: " + to_string(invalid) + " | nothing sent");
    }
    if (viewing_responses && active_case) {
        page.primary.title = "Subsequent traffic | retained sequence";
        page.primary.selected = selected_response;
        for (const auto& response : active_case->responses.packets) {
            page.primary.lines.push_back('#' + to_string(response.sequence) + ' ' + packet_name(response.packet, response.context));
        }
        description = tui_observation_summary(active_case->responses);
        if (const auto response = selected_campaign_response()) {
            description = describe_campaign_response(*response);
        }
    } else if (batch) {
        page.primary.heading = "TEST CASE CHECK         RESULT             CHANGE";
        const auto options = selected_options();
        for (const auto& item : batch->cases) {
            const PacketCampaignCase* sent = nullptr;
            if (campaign) {
                const auto found = std::ranges::find(campaign->cases, item.index, &PacketCampaignCase::index);
                if (found != campaign->cases.end()) {
                    sent = &*found;
                }
            }
            const bool executed = sent != nullptr;
            const bool included = campaign ? executed : item.index >= options.first_case && item.index <= options.last_case;
            const auto index = to_string(item.index);
            const string check = item.status == PacketMutationStatus::Rejected ? "Invalid edit" : item.status == PacketMutationStatus::Opaque ? "Raw layout" :
                item.status == PacketMutationStatus::Unchanged ? "Unchanged" : "Schema valid";
            const auto tone = item.status == PacketMutationStatus::Rejected ? TuiTone::Error : item.status == PacketMutationStatus::Opaque ? TuiTone::Modified : TuiTone::Value;
            const string state = executed ? string(tui_campaign_case_label(sent->status)) : campaign ? "Not selected" : "Not run";
            page.primary.lines.push_back(string(included ? "[x]  " : "[ ]  ") + index + string(5 - index.size(), ' ') + check + string(14 - check.size(), ' ') +
                state + string(19 - state.size(), ' ') + item.change);
            page.primary.styles.push_back({{0, 3, included ? TuiTone::Accent : TuiTone::Muted}, {10, check.size(), tone},
                {24, state.size(), executed ? tui_campaign_case_tone(sent->status) : TuiTone::Muted}});
        }
    }
    const bool running = experiment_running();
    const auto candidate = batch && selected < batch->cases.size() ? &batch->cases[selected] : nullptr;
    const auto response = selected_campaign_response();
    page.actions = {{"N Configure variants", 'N', !running}, {"s Test selection", 's', candidate && !running && !viewing_responses},
        {"r Run experiment", 'r', candidate && !running && !viewing_responses && static_cast<bool>(access.run)},
        {"x Stop", 'x', running && static_cast<bool>(access.stop)}, {viewing_responses ? "v Test cases" : "v Traffic", 'v', active_case != nullptr},
        {"o Original bytes", 'o', candidate && !viewing_responses},
        {"u Bytes", 'u', viewing_responses ? response && !response->payload_truncated : candidate && candidate->packet.has_value()},
        {technical ? "i Overview" : "i Technical details", 'i', batch.has_value()}, {"E Save results", 'E', campaign.has_value()}};
    if (technical) {
        page.actions.insert(page.actions.end(), {{"d Copy to draft", 'd', candidate && !viewing_responses && packet_mutation_can_stage(*candidate) && static_cast<bool>(access.stage)},
            {"g Advanced recipe", 'g', !running}, {"t Advanced timing", 't', !running}, {"R Advanced run", 'R', candidate && !running},
            {"p Save settings", 'p'}, {"l Load settings", 'l', !running}, {"w JSON", 'w', batch.has_value()}, {"S Script", 'S', batch.has_value()}});
    }
    if (page.primary.lines.empty()) {
        page.primary.selectable = false;
        page.primary.selected.reset();
        page.primary.compact = true;
        page.primary.lines = {viewing_responses ? "No retained packets in this observation window." : "No variants yet. Configure what to change."};
    }
    if (batch) {
        page.secondary.title = technical ? "Technical evidence" : "Selected case | overview";
        page.secondary.offset = detail_offset;
        page.secondary.lines = wrap_terminal_lines(description, 4096);
        page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{6}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    }
    page.message = message;
    page.shortcuts = {"Arrows select | { } details | Esc repeater (stops experiment)"};
    if (editing != Input::None) {
        string label;
        switch (editing) {
            case Input::Recipe:
                label = "Advanced recipe: ";
                break;
            case Input::Campaign:
                label = "Advanced run: first last delay-ms observe-ms: ";
                break;
            case Input::Timing:
                label = "Advanced settings: first last delay-ms observe-ms: ";
                break;
            case Input::ScriptPath:
                label = "Script path: ";
                break;
            case Input::EvidencePath:
                label = "Save results to: ";
                break;
            case Input::SettingsSave:
                label = "Save settings to: ";
                break;
            case Input::SettingsLoad:
                label = "Load settings from: ";
                break;
            default:
                label = "JSON path: ";
                break;
        }
        const size_t available = columns > label.size() + 1 ? columns - label.size() - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.actions = {{editing == Input::Campaign ? "Enter Review run" : "Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {editing == Input::Campaign ? "Enter reviews selected cases | Final confirmation starts sending" : "Enter applies locally | Ctrl+U clear | Esc cancel"};
    }
    return page;
}

}
