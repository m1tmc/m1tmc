// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiMutations.hpp"

#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <charconv>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;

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
    execution = {
        to_string(options.first_case),
        to_string(options.last_case),
        to_string(options.delay_ms),
        to_string(options.response_ms),
        to_string(options.write_timeout_ms)
    };
    form = Form::Execution;
    control_row = 0;
    message.clear();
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

        if (value == '1') {
            variation = PacketMutationMode::FieldValues;
        } else if (value == '2') {
            variation = PacketMutationMode::FieldBoundaries;
        } else {
            variation = PacketMutationMode::ByteXor;
        }
        control_row = 0;
        message.clear();
    } else if (form == Form::Execution && value >= '1' && value <= '3') {
        if (value == '1') {
            selection = Selection::Current;
        } else if (value == '2') {
            selection = Selection::All;
        } else {
            selection = Selection::Range;
        }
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
            message = "Test selection and timing updated.";
        } else if (!access.run) {
            message = "Experiment execution is unavailable for this session.";
        } else if (sendable_cases(*options) == 0) {
            message = "No sendable variants in this selection. Invalid cases stay inspectable.";
        } else {
            reviewed_options = *options;
            editing = Input::Confirmation;
        }
    } else if (value == '\r' || value == '\n') {
        edit_control();
    } else if (value == '\t' || value == 'j' || value == 'k') {
        const size_t count = control_count();
        const auto row = form == Form::Fields ? selected_field : control_row;
        if (value == '\t') {
            select_control_row((row + 1) % std::max(size_t{1}, count));
        } else {
            const auto last_row = static_cast<long long>(count ? count - 1 : 0);
            const auto next_row = std::clamp(static_cast<long long>(row) + (value == 'k' ? -1 : 1), 0LL, last_row);
            select_control_row(static_cast<size_t>(next_row));
        }
    }
}

size_t TuiMutations::control_count() const {
    if (form == Form::Fields) {
        return fields.size();
    }

    if (form == Form::Execution) {
        return 6;
    }

    if (variation == PacketMutationMode::ByteXor) {
        return 3;
    }

    return variation == PacketMutationMode::FieldValues ? 2 : 1;
}

bool TuiMutations::select_control_row(size_t row) {
    if (form == Form::None || editing != Input::None) {
        return false;
    }

    const size_t count = control_count();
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
        if (selection == Selection::Current) {
            selection = Selection::All;
        } else if (selection == Selection::All) {
            selection = Selection::Range;
        } else {
            selection = Selection::Current;
        }
        return;
    }

    if (form == Form::Execution && control_row <= 2 && selection != Selection::Range) {
        message = "Choose Case range to edit its first and last case.";
        return;
    }

    if (form == Form::Execution) {
        input = execution[control_row - 1];
    } else if (variation == PacketMutationMode::ByteXor) {
        if (control_row == 0) {
            input = byte_count;
        } else if (control_row == 1) {
            input = byte_seed;
        } else {
            input = byte_offset;
        }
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

}
