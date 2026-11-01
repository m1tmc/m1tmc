// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiCampaigns.hpp"

#include "control/PacketInspection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <system_error>

namespace m1tmc {

using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SAVED_CAMPAIGN_FILES = 128;
constexpr size_t MAXIMUM_CAMPAIGN_DIRECTORY_ENTRIES = 4096;
constexpr size_t MAXIMUM_CAMPAIGN_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_CAMPAIGN_DETAIL_LINES = 16384;

}

TuiCampaigns::TuiCampaigns(path directory) : directory(directory.empty() ? path("m1tmc-campaigns") : move(directory)) {
}

void TuiCampaigns::open() {
    cancel_input();
    inspector.close();
    view = View::Files;
    technical = false;
    refresh_files();
}

void TuiCampaigns::close() {
    cancel_input();
    inspector.close();
}

void TuiCampaigns::cancel_input() {
    editing = Input::None;
    input.clear();
    text_input.reset();
    inspector.cancel_input();
}

bool TuiCampaigns::inspecting_bytes() const {
    return inspector.visible;
}

bool TuiCampaigns::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.visible && inspector.select_at(page, areas, x, y, extend);
}

bool TuiCampaigns::input_active() const {
    return editing != Input::None || inspector.input_active();
}

void TuiCampaigns::refresh_files() {
    files.clear();
    std::error_code error;
    std::filesystem::directory_iterator entries(directory, error);
    message = error ? "No saved campaign directory yet, or directory unreadable. o opens a file elsewhere."
                    : "Saved files are read-only. Enter opens the selected file.";
    const std::filesystem::directory_iterator end;
    size_t scanned = 0;
    while (!error && entries != end) {
        if (++scanned > MAXIMUM_CAMPAIGN_DIRECTORY_ENTRIES) {
            message = "Directory scan stopped after 4096 entries. o opens a file by path.";
            break;
        }
        if (entries->is_regular_file(error) && entries->path().extension() == ".json") {
            files.push_back(entries->path());
            if (files.size() == MAXIMUM_SAVED_CAMPAIGN_FILES) {
                message = "Showing at most 128 saved files. o opens another path.";
                break;
            }
        }
        entries.increment(error);
    }
    std::sort(files.begin(), files.end());
    selected = files.empty() ? 0 : min(selected, files.size() - 1);
    detail_offset = 0;
}

void TuiCampaigns::load_file(const path& file) {
    auto result = load_packet_campaign_evidence(file);
    if (result) {
        current = move(*result);
        settings.reset();
        view = View::Run;
        message = "Historical results; read-only.";
    } else {
        auto preset = load_packet_campaign_settings(file);
        if (!preset) {
            message = result.error();
            return;
        }
        settings = move(*preset);
        current.reset();
        view = View::Settings;
        message = "Read-only settings. Load them in Packet experiments to prepare variants.";
    }
    current_file = file;
    selected_case = 0;
    selected_response = 0;
    detail_offset = 0;
    responses = false;
    technical = false;
    inspector.close();
}

void TuiCampaigns::paste(unsigned char value) {
    if (editing != Input::None) {
        text_input.append(input, value, MAXIMUM_CAMPAIGN_PATH_CHARACTERS);
        if (text_input.failed()) {
            message = text_input.error();
        }
    }
}

void TuiCampaigns::navigate(int offset) {
    if (input_active()) {
        return;
    }
    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }
    size_t* cursor = &selected;
    size_t count = files.size();
    if (view == View::Run && current) {
        cursor = responses ? &selected_response : &selected_case;
        count = responses ? current->cases[selected_case].responses.packets.size() : current->cases.size();
    } else if (view == View::Comparison || view == View::Settings) {
        detail_offset =
            static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, static_cast<long long>(MAXIMUM_CAMPAIGN_DETAIL_LINES)));
        return;
    }
    if (count) {
        *cursor = static_cast<size_t>(std::clamp(static_cast<long long>(*cursor) + offset, 0LL, static_cast<long long>(count - 1)));
        detail_offset = 0;
    }
}

void TuiCampaigns::escape(string_view sequence) {
    if (inspector.visible) {
        inspector.escape(sequence);
    } else if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
    }
}

void TuiCampaigns::inspect_packet() {
    if (view != View::Run || !current) {
        return;
    }
    const auto& item = current->cases[selected_case];
    if (responses) {
        if (selected_response >= item.responses.packets.size()) {
            message = "No retained response selected.";
            return;
        }
        const auto& response = item.responses.packets[selected_response];
        if (response.payload_truncated) {
            message = "This payload is incomplete; inspect its metadata and hex prefix in the details.";
            return;
        }
        inspector.open(current->session, {response.sequence, response.context, response.packet, false},
            "saved subsequent packet #" + to_string(response.sequence) + " read-only");
    } else if (item.packet) {
        inspector.open(current->session, {current->source_sequence, current->context, *item.packet, false},
            "saved candidate case " + to_string(item.index) + " read-only");
    } else {
        message = "This case has no candidate payload.";
    }
}

void TuiCampaigns::key(unsigned char value) {
    if (inspector.visible) {
        if (value == 'u' || (value == TERMINAL_KEY_ESCAPE && !inspector.input_active())) {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return;
    }
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
        return;
    }
    if (editing != Input::None) {
        if (value == '\r' || value == '\n') {
            if (!text_input.ready()) {
                message = text_input.error();
                return;
            }
            if (editing == Input::Directory) {
                if (!input.empty()) {
                    directory = input;
                    view = View::Files;
                    refresh_files();
                }
            } else {
                load_file(input);
            }
            cancel_input();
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
    if (value == 'j' || value == 'k') {
        navigate(value == 'j' ? 1 : -1);
    } else if (value == '[' || value == ']') {
        detail_offset = value == '[' ? (detail_offset > 5 ? detail_offset - 5 : 0) : min(detail_offset + 5, MAXIMUM_CAMPAIGN_DETAIL_LINES);
    } else if (value == 'o' || value == 'D') {
        editing = value == 'o' ? Input::File : Input::Directory;
        input = value == 'o' ? "" : directory.string();
    } else if (value == 'l' || value == 'r') {
        view = View::Files;
        refresh_files();
    } else if ((value == '\r' || value == '\n') && view == View::Files && selected < files.size()) {
        load_file(files[selected]);
    } else if (value == 'b' && current && view != View::Files) {
        baseline = current;
        baseline_file = current_file;
        message = "Pinned this snapshot as the comparison baseline. l lists files; open another run, then c compares.";
    } else if (value == 'c' && current && baseline && view != View::Files) {
        view = view == View::Comparison ? View::Run : View::Comparison;
        detail_offset = 0;
        message = "Before: " + baseline_file.filename().string() + " | after: " + current_file.filename().string();
    } else if (value == 'c') {
        message = "Open a run and press b to pin it, then open another run to compare.";
    } else if (value == 'v' && view == View::Run && current) {
        responses = !responses;
        selected_response = 0;
        detail_offset = 0;
    } else if (value == 'i') {
        technical = !technical;
        detail_offset = 0;
    } else if (value == 'u') {
        inspect_packet();
    }
}

void TuiCampaigns::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }
    detail_offset = offset;
}

TuiPage TuiCampaigns::render(size_t rows, size_t columns) {
    if (inspector.visible) {
        return inspector.render(rows, columns);
    }
    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.stacked = columns < 110;
    page.title = "Runs | Saved results | read-only";
    page.status.push_back(view == View::Files ? "Folder: " + directory.filename().string() : "Saved file: " + current_file.filename().string());
    string detail;
    page.primary.title = "Saved files";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    page.primary.focused = true;
    if (view == View::Files) {
        page.primary.double_click_opens = true;
        for (const auto& file : files) {
            page.primary.lines.push_back(file.filename().string());
        }
        if (files.empty()) {
            page.primary.selectable = false;
            page.primary.double_click_opens = false;
            page.primary.lines = {"No saved campaign files."};
            page.primary.compact = true;
            page.primary.lines = {"No saved results. Use Save results in Packet experiments."};
        }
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
        page.status.front() = "Before: " + baseline_file.filename().string() + " | after: " + current_file.filename().string();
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
        detail = "Directory: " + directory.string();
        if (selected < files.size()) {
            detail += "\nFile: " + files[selected].string();
        }
    }
    if (!detail.empty()) {
        page.secondary.title = technical ? "Technical evidence" : "Selected case | overview";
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
    page.actions = {{"o Open path", 'o'}, {"D Choose directory", 'D'}, {view == View::Files ? "l Refresh files" : "l Saved files", 'l'}};
    if (view == View::Files) {
        page.actions.insert(page.actions.begin(), {"Enter Open file", '\r', !files.empty()});
    } else if (current) {
        page.actions.push_back({"b Set baseline", 'b'});
        page.actions.push_back({view == View::Comparison ? "c Test cases" : "c Compare results", 'c', baseline.has_value()});
        if (view == View::Run) {
            page.actions.push_back({responses ? "v Test cases" : "v Subsequent traffic", 'v'});
            page.actions.push_back({"u Inspect bytes", 'u', responses ? selected_response < current->cases[selected_case].responses.packets.size() &&
                !current->cases[selected_case].responses.packets[selected_response].payload_truncated : current->cases[selected_case].packet.has_value()});
        }
    }
    page.actions.push_back({technical ? "i Overview" : "i Technical details", 'i'});
    if (editing != Input::None) {
        const string label = editing == Input::File ? "Open path: " : "Directory: ";
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{"Enter Open", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    return page;
}

}
