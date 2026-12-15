// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiPacketTesting.hpp"

#include "ui/localization/Localization.hpp"

#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <charconv>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;

void TuiPacketTesting::configure_variation() {
    refresh_test_run();

    if (program_running()) {
        message = community_messages().text("tui.mutationscontrols.stop_the_experiment_before_changing_variants");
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

void TuiPacketTesting::configure_execution() {
    refresh_test_run();

    if (viewing_responses) {
        message = community_messages().text("tui.mutationscontrols.press_v_to_return_to_cases_before_configuring_a");
        return;
    }

    if (!batch || program_running()) {
        message = community_messages().text("tui.mutationscontrols.generate_variants_and_stop_any_active_experiment_before_configuring");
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

void TuiPacketTesting::control_key(unsigned char value) {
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
            message = community_messages().text("tui.mutationscontrols.field_variations_require_a_fully_decoded_editable_field_raw");
            return;
        }

        if (value == '1') {
            variation = PacketVariationMode::FieldValues;
        } else if (value == '2') {
            variation = PacketVariationMode::FieldBoundaries;
        } else {
            variation = PacketVariationMode::ByteXor;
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
            message = community_messages().text("tui.mutationscontrols.test_selection_and_timing_updated");
        } else if (!access.run) {
            message = community_messages().text("tui.mutations.experiment_execution_is_unavailable_for_this_session");
        } else if (sendable_cases(*options) == 0) {
            message = community_messages().text("tui.mutations.no_sendable_variants_in_this_selection_invalid_cases_stay");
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

size_t TuiPacketTesting::control_count() const {
    if (form == Form::Fields) {
        return fields.size();
    }

    if (form == Form::Execution) {
        return 6;
    }

    if (variation == PacketVariationMode::ByteXor) {
        return 3;
    }

    return variation == PacketVariationMode::FieldValues ? 2 : 1;
}

bool TuiPacketTesting::select_control_row(size_t row) {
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

void TuiPacketTesting::edit_control() {
    if (form == Form::Fields) {
        values.clear();
        configure_variation();
        return;
    }

    if (form == Form::Variation && variation != PacketVariationMode::ByteXor && control_row == 0) {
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
        message = community_messages().text("tui.mutationscontrols.choose_case_range_to_edit_its_first_and_last");
        return;
    }

    if (form == Form::Execution) {
        input = execution[control_row - 1];
    } else if (variation == PacketVariationMode::ByteXor) {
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

void TuiPacketTesting::apply_control() {
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }

    if (form == Form::Execution || (variation == PacketVariationMode::ByteXor && (control_row != 2 || !input.empty()))) {
        uint64_t number = 0;
        const auto parsed = std::from_chars(input.data(), input.data() + input.size(), number);

        if (input.empty() || parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size()) {
            message = community_messages().text("tui.mutationscontrols.enter_a_whole_number_times_use_milliseconds");
            return;
        }
    }

    if (form == Form::Execution) {
        execution[control_row - 1] = input;
    } else if (variation == PacketVariationMode::ByteXor) {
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

void TuiPacketTesting::generate_configured_cases() {
    if (!source || source->packet.payload.empty() || source->packet.payload.size() > MAXIMUM_VARIATION_PAYLOAD) {
        message = community_messages().text("tui.mutationscontrols.source_must_contain_1_payload_bytes", {{"maximum_mutation_payload", to_string(MAXIMUM_VARIATION_PAYLOAD)}});
        return;
    }

    if (variation == PacketVariationMode::ByteXor) {
        input = "bytes " + byte_count + " " + byte_seed + (byte_offset.empty() ? "" : " " + byte_offset);
    } else if (!fields.empty()) {
        input = "field " + fields[selected_field].path + " " + (variation == PacketVariationMode::FieldBoundaries ? "boundaries" : values);
    } else {
        message = community_messages().text("tui.mutationscontrols.no_compatible_decoded_fields_use_raw_bytes");
        return;
    }

    auto recipe = parse_packet_variation_settings(input);
    input.clear();

    if (!recipe) {
        message = recipe.error();
        return;
    }

    if (variation == PacketVariationMode::FieldValues && recipe->mode == PacketVariationMode::FieldBoundaries) {
        recipe->mode = PacketVariationMode::FieldValues;
        recipe->values = {"boundaries"};
    }

    generate_cases(*recipe);
}

PacketTestRunOptions TuiPacketTesting::selected_options() const {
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

std::expected<PacketTestRunOptions, string> TuiPacketTesting::configured_execution() const {
    auto current = selected_options();
    const auto first = selection == Selection::Range ? execution[0] : to_string(current.first_case);
    const auto last = selection == Selection::Range ? execution[1] : to_string(current.last_case);
    auto parsed = parse_packet_test_run_options(first + " " + last + " " + execution[2] + " " + execution[3]);

    if (!parsed) {
        return std::unexpected(parsed.error());
    }

    const auto& timeout = execution[4];
    const auto number = std::from_chars(timeout.data(), timeout.data() + timeout.size(), parsed->write_timeout_ms);

    if (timeout.empty() || number.ec != std::errc{} || number.ptr != timeout.data() + timeout.size()) {
        return std::unexpected(community_messages().text("tui.mutationscontrols.write_timeout_must_be_a_whole_number_of_milliseconds"));
    }

    const auto valid = validate_packet_test_run_options(*parsed);

    if (!valid) {
        return std::unexpected(valid.error());
    }

    if (!batch || parsed->last_case > batch->cases.size()) {
        return std::unexpected(community_messages().text("tui.mutations.choose_a_range_within_the_generated_cases"));
    }

    return parsed;
}

}
