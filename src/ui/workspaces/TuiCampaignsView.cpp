// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiCampaigns.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketMutationInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::to_string;

TuiPage TuiCampaigns::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    if (inspector.visible) {
        return inspector.render(rows, columns, byte_pane, toolbar);
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.stacked = columns < 110;
    page.title = "Runs | Saved results | read-only";
    page.status.push_back(view == View::Files ? "Folder: " + directory.filename().string() : "Saved file: " + current_label);
    string detail;
    page.primary.title = "Saved files";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    page.primary.focused = true;

    if (view == View::Files) {
        page.primary.double_click_opens = true;

        for (size_t row = 0; row < files.size(); ++row) {
            page.primary.lines.push_back(technical ? files[row].filename().string() : file_labels[row]);
        }

        if (files.empty()) {
            page.primary.selectable = false;
            page.primary.double_click_opens = false;
            page.primary.compact = true;
            page.primary.lines = {filter.empty() ? "No saved results. Use Save results in Packet experiments." : "No filenames match. x clears the filter."};
        }

        if (selected < files.size()) {
            detail = preview ? investigation_summary(*preview) : "Selected file cannot be opened:\n" + preview_error;
        }
    } else if (view == View::Variants && variants) {
        page.title = "Runs | saved variants | read-only";
        page.status.front() = packet_name(variants->source.packet, variants->source.context) + " | " + to_string(variants->cases.size()) + " generated cases | no execution result";
        page.primary.title = "Saved candidates";
        page.primary.selected = selected_case;

        for (const auto& item : variants->cases) {
            page.primary.lines.push_back("Case " + to_string(item.index) + " | " + string(packet_mutation_status_name(item.status)) + " | " + item.change);
        }

        detail = technical ? describe_packet_mutation_case(*variants, selected_case + 1) : describe_packet_mutation_changes(*variants, selected_case + 1);
    } else if (view == View::Run && current) {
        const auto& item = current->cases[selected_case];
        page.status.front() = "Saved experiment " + to_string(current->run_id) + " | recorded state: " + string(packet_campaign_status_name(current->status)) +
            (current->session_closed ? " | connection closed" : "");
        const auto summary = tui_experiment_summary(*current);
        page.status.insert(page.status.end(), summary.begin(), summary.end());
        page.primary.selected = selected_case;

        if (responses) {
            page.title = "Runs | Subsequent traffic | case " + to_string(item.index) + " | read-only";
            page.primary.title = "Subsequent traffic | retained sequence";
            page.primary.selected = selected_response;

            for (const auto& response : item.responses.packets) {
                page.primary.lines.push_back('#' + to_string(response.sequence) + ' ' + packet_name(response.packet, response.context));
            }

            detail = tui_observation_summary(item.responses);

            if (selected_response < item.responses.packets.size()) {
                detail = describe_campaign_response(item.responses.packets[selected_response]);
            }
        } else {
            page.primary.title = "Cases | saved write results";
            page.primary.heading = "CASE  WRITE STATE        OBSERVED";

            for (const auto& candidate : current->cases) {
                const auto index = to_string(candidate.index);
                const string state(tui_campaign_case_label(candidate.status));
                page.primary.lines.push_back(index + string(6 - index.size(), ' ') + state + string(19 - state.size(), ' ') +
                    to_string(candidate.responses.observed_packets));
                page.primary.styles.push_back({{0, index.size(), TuiTone::Muted}, {6, state.size(), tui_campaign_case_tone(candidate.status)}});
            }

            if (technical) {
                detail = "File: " + current_file.string() + "\n" + describe_packet_campaign(*current, item.index);
            } else {
                detail = tui_experiment_case_summary(item);

                if (item.packet) {
                    detail += "\n\nVariant: " + packet_name(*item.packet, current->context) + " | " + to_string(item.packet->payload.size()) + " bytes";
                }
            }
        }
    } else if (view == View::Comparison && current && baseline) {
        page.title = "Runs | comparison | read-only";
        page.status.front() = "Before: " + baseline_label + " | after: " + current_label;
        detail = describe_packet_campaign_comparison(*baseline, *current);

        if (technical) {
            detail = "Before file: " + baseline_file.string() + "\nAfter file: " + current_file.string() + "\n" + detail;
        }
    } else if (view == View::Settings && settings) {
        page.title = "Runs | experiment settings | read-only";
        const auto& options = settings->options;
        detail = "Recipe: " + packet_mutation_recipe_text(settings->recipe) + "\nRange: " + to_string(options.first_case) + ".." +
            to_string(options.last_case) + "\nDelay: " + to_string(options.delay_ms) + " ms\nObserve after write: " + to_string(options.response_ms) +
            " ms\nWrite timeout: " + to_string(options.write_timeout_ms) +
            " ms\n\nLoad settings in Packet experiments to prepare new variants. Nothing executes here.\n";
    }

    if (view == View::Files && technical) {
        if (!detail.empty()) {
            detail += "\n";
        }

        detail += "Directory: " + directory.string();

        if (selected < files.size()) {
            detail += "\nFile: " + files[selected].string();
        }
    }

    if (!detail.empty()) {
        if (technical) {
            page.secondary.title = "Technical evidence";
        } else {
            page.secondary.title = view == View::Files ? "Selected investigation" : "Selected case | overview";
        }

        page.secondary.lines = wrap_terminal_lines(detail, 4096);
    }

    page.secondary.offset = detail_offset;
    page.resizable = !page.secondary.title.empty();
    page.primary_columns = std::max(size_t{36}, columns * 40 / 100);

    if (page.primary.lines.empty() && view != View::Files) {
        page.primary = page.secondary;
        page.secondary = {};
    }

    page.message = message;
    page.shortcuts = {"j/k select | [ ] details | Esc packets | Saved files cannot send packets"};

    if (view == View::Files) {
        page.shortcuts = {"Click selects | Double-click/Enter opens | Saved files are read-only"};
    }

    if (current && view != View::Files) {
        page.sections = {
            {"1 Cases", '1', true, view == View::Run && !responses},
            {"2 Subsequent traffic", '2', true, view == View::Run && responses},
            {"3 Compare", '3', baseline.has_value(), view == View::Comparison}
        };
    }

    page.actions = {{"o Open path", 'o'}, {"D Choose directory", 'D'}, {view == View::Files ? "l Refresh files" : "l Saved files", 'l'}};

    if (view == View::Files) {
        page.actions.insert(page.actions.begin(), {"Enter Open file", '\r', !files.empty()});
        page.actions.push_back({"/ Filter files", '/'});

        if (!filter.empty()) {
            page.actions.push_back({"x Clear filter", 'x'});
        }
    } else if (current) {
        page.actions.push_back({"b Set baseline", 'b'});
        page.actions.push_back({"B Clear baseline", 'B', baseline.has_value()});
        page.actions.push_back({view == View::Comparison ? "c Test cases" : "c Compare results", 'c', baseline.has_value()});

        if (view == View::Run) {
            page.actions.push_back({responses ? "v Test cases" : "v Subsequent traffic", 'v'});
            const auto& item = current->cases[selected_case];
            const bool inspectable = responses ?
                selected_response < item.responses.packets.size() && !item.responses.packets[selected_response].payload_truncated :
                item.packet.has_value();
            page.actions.push_back({"u Inspect bytes", 'u', inspectable});
        }
    }

    if (view == View::Variants && variants) {
        page.actions.push_back({"u Candidate bytes", 'u', variants->cases[selected_case].packet.has_value()});
        page.actions.push_back({"a Original bytes", 'a'});
    }

    page.actions.push_back({"y Copy details", 'y', view != View::Files || !files.empty()});
    page.actions.push_back({technical ? "i Overview" : "i Technical details", 'i'});

    if (editing != Input::None) {
        string label = "Directory: ";

        if (editing == Input::Filter) {
            label = "File filter: ";
        } else if (editing == Input::File) {
            label = "Open path: ";
        }

        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{"Enter Open", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }

    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

string TuiCampaigns::investigation_summary(const SavedPacketInvestigation& investigation) {
    if (const auto* run = std::get_if<PacketCampaignSnapshot>(&investigation)) {
        string result = "Run #" + to_string(run->run_id) + " | " + string(packet_campaign_status_name(run->status)) + "\n";
        const auto candidate = std::ranges::find_if(run->cases, [](const auto& item) {
            return item.packet.has_value();
        });
        result += (candidate == run->cases.end() ? "Candidate payload unavailable" : packet_name(*candidate->packet, run->context)) +
            " | protocol " + to_string(run->context.protocol_version);
        for (const auto& line : tui_experiment_summary(*run)) {
            result += "\n" + line;
        }

        return result + "\nHistorical observations; server acceptance is unverified.";
    }

    if (const auto* settings = std::get_if<PacketCampaignSettings>(&investigation)) {
        return "Experiment settings\n" + packet_mutation_recipe_text(settings->recipe) + "\nCases " + to_string(settings->options.first_case) + ".." +
            to_string(settings->options.last_case) + " | delay " + to_string(settings->options.delay_ms) + " ms\nSettings prepare a future preview; opening cannot execute.";
    }

    const auto& variants = std::get<PacketMutationBatch>(investigation);

    return "Generated variants | " + packet_name(variants.source.packet, variants.source.context) + "\n" + to_string(variants.cases.size()) +
        " cases | " + packet_mutation_recipe_text(variants.recipe) + "\nLocal preview archive; no execution result is implied.";
}

}
