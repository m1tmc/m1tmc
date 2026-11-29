// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiMutations.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketMutationInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::to_string;

TuiPage TuiMutations::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    refresh_campaign();

    if (inspector.visible) {
        return inspector.render(rows, columns, byte_pane, toolbar);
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
        page.status.push_back("Preview cases: " + to_string(batch->cases.size()) + " | not selected: " + to_string(batch->cases.size() - campaign->cases.size()));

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

        page.status.push_back("Preview cases: " + to_string(batch->cases.size()) + " | invalid: " + to_string(invalid));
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
            string check;
            TuiTone tone = TuiTone::Value;

            switch (item.status) {
                case PacketMutationStatus::Rejected:
                    check = "Invalid edit";
                    tone = TuiTone::Error;
                    break;
                case PacketMutationStatus::Opaque:
                    check = "Raw layout";
                    tone = TuiTone::Modified;
                    break;
                case PacketMutationStatus::Unchanged:
                    check = "Unchanged";
                    break;
                default:
                    check = "Schema valid";
                    break;
            }

            string state = campaign ? "Not selected" : "Not run";

            if (executed) {
                state = tui_campaign_case_label(sent->status);
            }
            page.primary.lines.push_back(string(included ? "[x]  " : "[ ]  ") + index + string(5 - index.size(), ' ') + check + string(14 - check.size(), ' ') +
                state + string(19 - state.size(), ' ') + item.change);
            page.primary.styles.push_back({
                {0, 3, included ? TuiTone::Accent : TuiTone::Muted},
                {10, check.size(), tone},
                {24, state.size(), executed ? tui_campaign_case_tone(sent->status) : TuiTone::Muted}
            });
        }
    }

    const bool running = experiment_running();
    const auto candidate = batch && selected < batch->cases.size() ? &batch->cases[selected] : nullptr;
    const auto response = selected_campaign_response();
    page.actions = {
        {"N Configure variants", 'N', !running},
        {"s Test selection", 's', candidate && !running && !viewing_responses},
        {"r Run experiment", 'r', candidate && !running && !viewing_responses && static_cast<bool>(access.run)},
        {"x Stop", 'x', running && static_cast<bool>(access.stop)},
        {viewing_responses ? "v Test cases" : "v Traffic", 'v', active_case != nullptr},
        {"o Original bytes", 'o', candidate && !viewing_responses},
        {"u Bytes", 'u', viewing_responses ? response && !response->payload_truncated : candidate && candidate->packet.has_value()},
        {technical ? "i Overview" : "i Technical details", 'i', batch.has_value()},
        {"E Save results", 'E', campaign.has_value()}
    };

    if (technical) {
        page.actions.insert(page.actions.end(), {
            {"d Copy to draft", 'd', candidate && !viewing_responses && packet_mutation_can_stage(*candidate) && static_cast<bool>(access.stage)},
            {"g Advanced recipe", 'g', !running},
            {"t Advanced timing", 't', !running},
            {"R Advanced run", 'R', candidate && !running},
            {"p Save settings", 'p'},
            {"l Load settings", 'l', !running},
            {"w JSON", 'w', batch.has_value()},
            {"S Script", 'S', batch.has_value()}
        });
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

void TuiMutations::render_controls(TuiPage& page, size_t columns) {
    page.primary.compact = true;
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = control_row;
    page.shortcuts = {"Arrows/Tab select | Enter edits | Esc back"};

    if (form == Form::Variation) {
        page.primary.title = "Create variants | local";
        page.sections = {
            {"1 Field values", '1', !fields.empty(), variation == PacketMutationMode::FieldValues},
            {"2 Boundary values", '2', !fields.empty(), variation == PacketMutationMode::FieldBoundaries},
            {"3 Raw bytes", '3', true, variation == PacketMutationMode::ByteXor}
        };

        if (variation == PacketMutationMode::ByteXor) {
            page.primary.lines = {
                "Variants       " + byte_count,
                "Random seed    " + byte_seed,
                "Byte offset    " + (byte_offset.empty() ? string("Any payload byte") : byte_offset)
            };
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

        page.actions = {
            {"Enter Edit", '\r'},
            {"G Generate variants", 'G', source_available && static_cast<bool>(access.generate)},
            {"g Advanced recipe", 'g'},
            {"l Load settings", 'l'},
            {"Esc Back", TERMINAL_KEY_ESCAPE}
        };
    } else if (form == Form::Fields) {
        page.primary.title = "Choose a field";
        page.primary.selected = selected_field;

        for (const auto& field : fields) {
            page.primary.lines.push_back(field.path + " = " + field.value);
        }

        if (selected_field < fields.size()) {
            const auto& field = fields[selected_field];
            page.secondary.title = "Selected field";
            page.secondary.lines = {
                "Path: " + field.path,
                "Type: " + field.type,
                "Original: " + field.value,
                "Payload range: " + to_string(field.offset) + " + " + to_string(field.length) + " bytes"
            };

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
        page.sections = {
            {"1 Current case", '1', true, selection == Selection::Current},
            {"2 All cases", '2', true, selection == Selection::All},
            {"3 Case range", '3', true, selection == Selection::Range}
        };
        string scope = "Case range";

        if (selection == Selection::Current) {
            scope = "Current case #" + to_string(options.first_case);
        } else if (selection == Selection::All) {
            scope = "All generated cases";
        }
        const auto first = selection == Selection::Range ? execution[0] : to_string(options.first_case);
        const auto last = selection == Selection::Range ? execution[1] : to_string(options.last_case);
        page.primary.lines = {
            "Test cases     " + scope,
            "First case     " + first,
            "Last case      " + last,
            "Delay          " + execution[2] + " ms",
            "Observe after  " + execution[3] + " ms",
            "Write timeout  " + execution[4] + " ms"
        };
        page.primary.styles.resize(6);

        if (selection != Selection::Range) {
            page.primary.styles[1] = {{0, page.primary.lines[1].size(), TuiTone::Muted}};
            page.primary.styles[2] = {{0, page.primary.lines[2].size(), TuiTone::Muted}};
        }

        page.status.push_back("Invalid cases are skipped. Stop cancels future cases; queued traffic may still be written.");
        const auto configured = configured_execution();
        const size_t sendable = configured ? sendable_cases(*configured) : 0;
        page.secondary.title = configured ? "Selection summary" : "Check settings";

        if (!configured) {
            page.secondary.lines = {configured.error()};
            page.secondary.styles = {{{0, configured.error().size(), TuiTone::Error}}};
        } else {
            page.secondary.lines = {
                to_string(sendable) + " sendable variants | " + to_string(configured->last_case - configured->first_case + 1 - sendable) + " skipped",
                "Review run opens the final transmission confirmation.",
                "Socket writes and subsequent traffic do not prove server acceptance."
            };
        }

        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.actions = {
            {"Enter Change", '\r'},
            {"s Apply selection", 's'},
            {"c Review run", 'c', sendable && static_cast<bool>(access.run)},
            {"Esc Back", TERMINAL_KEY_ESCAPE}
        };
    }

    if (editing == Input::Control) {
        const auto separator = page.primary.lines[control_row].find("    ");
        const string label = page.primary.lines[control_row].substr(0, separator) + ": ";
        const size_t available = columns > label.size() + 1 ? columns - label.size() - 1 : 0;
        page.prompt = label + tui_text_tail(input.substr(0, input_cursor) + '_' + input.substr(input_cursor), available);
        page.primary.lines[control_row] = page.prompt;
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
        page.primary.lines = {
            "Selected cases " + to_string(options.first_case) + ".." + to_string(options.last_case),
            "Invalid cases  " + to_string(invalid) + " skipped",
            "Delay          " + to_string(options.delay_ms) + " ms",
            "Observation    " + to_string(options.response_ms) + " ms",
            "Write timeout  " + to_string(options.write_timeout_ms) + " ms"
        };
        page.primary.styles.clear();
        page.actions = {{"Enter Start experiment", '\r', static_cast<bool>(access.run), false, true}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {"Enter runs the selected cases | Esc cancels"};
    }
}

}
