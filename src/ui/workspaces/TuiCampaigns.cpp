// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiCampaigns.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketMutationInspection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <chrono>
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

string folded(string value) {
    for (auto& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character += 'a' - 'A';
        }
    }
    return value;
}

string file_label(const path& file, std::optional<std::filesystem::file_time_type> saved_time = {}) {
    const auto name = file.filename().string();
    const bool results = name.starts_with("campaign-") && name.ends_with("-evidence.json");
    const auto stem = file.stem().string();
    const auto hash = string_view(stem).starts_with("mutations-") ? string_view(stem).substr(10) : string_view{};
    const bool variants = !hash.empty() && std::ranges::all_of(hash, [](char character) {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    });
    if (!results && !variants) {
        return name;
    }
    std::error_code error;
    const auto modified = saved_time ? *saved_time : std::filesystem::last_write_time(file, error);
    if (error) {
        return name;
    }
    const auto system_time = std::chrono::system_clock::now() + (modified - std::filesystem::file_time_type::clock::now());
    const auto time = std::chrono::duration_cast<std::chrono::microseconds>(system_time.time_since_epoch()).count();
    return string(results ? "Experiment results | " : "Saved variants | ") + tui_timestamp(time);
}

string investigation_summary(const SavedPacketInvestigation& investigation) {
    if (const auto* run = std::get_if<PacketCampaignSnapshot>(&investigation)) {
        string result = "Run #" + to_string(run->run_id) + " | " + string(packet_campaign_status_name(run->status)) + "\n";
        const auto candidate = std::ranges::find_if(run->cases, [](const auto& item) { return item.packet.has_value(); });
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

bool TuiCampaigns::go_back() {
    if (inspector.visible) {
        inspector.close();
    } else if (input_active()) {
        cancel_input();
    } else if (view == View::Comparison) {
        view = View::Run;
    } else if (view == View::Run && responses) {
        responses = false;
    } else if (view != View::Files) {
        view = View::Files;
        refresh_files();
    } else {
        return false;
    }
    detail_offset = 0;
    return true;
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
    const auto previous = selected < files.size() ? files[selected] : path{};
    files.clear();
    file_labels.clear();
    preview.reset();
    preview_path.clear();
    std::error_code error;
    std::filesystem::directory_iterator entries(directory, error);
    message = error ? "No saved investigation directory yet, or directory unreadable. Open path chooses another file." : "";
    const std::filesystem::directory_iterator end;
    size_t scanned = 0;
    std::vector<std::pair<std::filesystem::file_time_type, path>> found;
    while (!error && entries != end) {
        if (++scanned > MAXIMUM_CAMPAIGN_DIRECTORY_ENTRIES) {
            message = "Directory scan stopped after 4096 entries. Open path chooses another file.";
            break;
        }
        if (entries->is_regular_file(error) && entries->path().extension() == ".json" && folded(entries->path().filename().string()).contains(folded(filter))) {
            const auto modified = entries->last_write_time(error);
            if (!error) {
                found.emplace_back(modified, entries->path());
            }
        }
        entries.increment(error);
    }
    std::sort(found.begin(), found.end(), [](const auto& left, const auto& right) {
        return left.first != right.first ? left.first > right.first : left.second < right.second;
    });
    if (found.size() > MAXIMUM_SAVED_CAMPAIGN_FILES) {
        message = "Showing the newest 128 matching files. Filter by name or open another path.";
    }
    for (size_t index = 0; index < std::min(found.size(), MAXIMUM_SAVED_CAMPAIGN_FILES); ++index) {
        file_labels.push_back(file_label(found[index].second, found[index].first));
        files.push_back(move(found[index].second));
    }
    const auto selected_file = std::ranges::find(files, previous);
    selected = selected_file == files.end() ? 0 : static_cast<size_t>(selected_file - files.begin());
    detail_offset = 0;
    preview_file();
}

void TuiCampaigns::preview_file() {
    if (selected >= files.size() || preview_path == files[selected]) {
        return;
    }
    preview_path = files[selected];
    auto loaded = load_packet_investigation(preview_path);
    preview = loaded ? std::optional<SavedPacketInvestigation>{move(*loaded)} : std::nullopt;
    preview_error = loaded ? "" : loaded.error();
}

bool TuiCampaigns::load_file(const path& file) {
    auto result = load_packet_investigation(file);
    if (!result) {
        message = result.error();
        return false;
    }
    current.reset();
    settings.reset();
    variants.reset();
    if (auto* run = std::get_if<PacketCampaignSnapshot>(&*result)) {
        current = move(*run);
        view = View::Run;
        message = "Historical results; read-only.";
    } else if (auto* preset = std::get_if<PacketCampaignSettings>(&*result)) {
        settings = move(*preset);
        view = View::Settings;
        message = "Read-only settings. Load them in Packet experiments to prepare variants.";
    } else {
        variants = move(std::get<PacketMutationBatch>(*result));
        view = View::Variants;
        message = "Saved local candidates. No transmission is implied.";
    }
    current_file = file;
    current_label = file_label(file);
    selected_case = 0;
    selected_response = 0;
    detail_offset = 0;
    responses = false;
    technical = false;
    inspector.close();
    return true;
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
    } else if (view == View::Variants && variants) {
        cursor = &selected_case;
        count = variants->cases.size();
    } else if (view == View::Comparison || view == View::Settings) {
        detail_offset =
            static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, static_cast<long long>(MAXIMUM_CAMPAIGN_DETAIL_LINES)));
        return;
    }
    if (count) {
        *cursor = static_cast<size_t>(std::clamp(static_cast<long long>(*cursor) + offset, 0LL, static_cast<long long>(count - 1)));
        detail_offset = 0;
        if (view == View::Files) {
            preview_file();
        }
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
    if (view == View::Variants && variants) {
        const auto& item = variants->cases[selected_case];
        if (!item.packet) {
            message = "This rejected value has no encoded candidate bytes.";
            return;
        }
        inspector.open(0, {variants->source.source_sequence, variants->source.context, *item.packet, false}, "Saved candidate | read-only");
        return;
    }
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
            bool applied = true;
            if (editing == Input::Filter) {
                filter = input;
                view = View::Files;
                refresh_files();
            } else if (editing == Input::Directory) {
                if (!input.empty()) {
                    directory = input;
                    view = View::Files;
                    refresh_files();
                }
            } else {
                applied = load_file(input);
            }
            if (applied) {
                cancel_input();
            }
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
    if (value >= '1' && value <= '3' && current && view != View::Files) {
        if (value == '3' && baseline) {
            view = View::Comparison;
        } else if (value != '3') {
            view = View::Run;
            responses = value == '2';
        }
        selected_response = 0;
        detail_offset = 0;
    } else if (value == '/' && view == View::Files) {
        editing = Input::Filter;
        input = filter;
        text_input.reset();
    } else if (value == 'x' && view == View::Files) {
        filter.clear();
        refresh_files();
    } else if (value == 'a' && variants && view == View::Variants) {
        inspector.open(0, {variants->source.source_sequence, variants->source.context, variants->source.packet, false}, "Saved original | read-only");
    } else if ((value == '\r' || value == '\n') && view != View::Files) {
        inspect_packet();
    } else if (value == 'j' || value == 'k') {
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
    } else if (value == 'B') {
        baseline.reset();
        baseline_file.clear();
        if (view == View::Comparison) {
            view = View::Run;
        }
        message = "Comparison baseline cleared.";
    } else if (value == 'b' && current && view != View::Files) {
        baseline = current;
        baseline_file = current_file;
        baseline_label = current_label;
        message = "Pinned this snapshot as the comparison baseline. l lists files; open another run, then c compares.";
    } else if (value == 'c' && current && baseline && view != View::Files) {
        view = view == View::Comparison ? View::Run : View::Comparison;
        detail_offset = 0;
        message = "Before: " + baseline_label + " | after: " + current_label;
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

string TuiCampaigns::copy_selection() const {
    if (view == View::Files) {
        return selected < files.size() ? files[selected].string() + "\n" + (preview ? investigation_summary(*preview) : preview_error) : "";
    }
    if (variants && view == View::Variants) {
        return "File: " + current_file.string() + "\n" + describe_packet_mutation_case(*variants, selected_case + 1);
    }
    if (current) {
        return "File: " + current_file.string() + "\n" + describe_packet_campaign(*current, current->cases[selected_case].index);
    }
    return "File: " + current_file.string();
}

bool TuiCampaigns::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiCampaigns::cancel_byte_drag() {
    inspector.cancel_drag();
}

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
            page.primary.lines = {"No saved campaign files."};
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
        page.secondary.title = technical ? "Technical evidence" : view == View::Files ? "Selected investigation" : "Selected case | overview";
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
        page.sections = {{"1 Cases", '1', true, view == View::Run && !responses}, {"2 Subsequent traffic", '2', true, view == View::Run && responses},
            {"3 Compare", '3', baseline.has_value(), view == View::Comparison}};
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
            page.actions.push_back({"u Inspect bytes", 'u', responses ? selected_response < current->cases[selected_case].responses.packets.size() &&
                !current->cases[selected_case].responses.packets[selected_response].payload_truncated : current->cases[selected_case].packet.has_value()});
        }
    }
    if (view == View::Variants && variants) {
        page.actions.push_back({"u Candidate bytes", 'u', variants->cases[selected_case].packet.has_value()});
        page.actions.push_back({"a Original bytes", 'a'});
    }
    page.actions.push_back({"y Copy details", 'y', view != View::Files || !files.empty()});
    page.actions.push_back({technical ? "i Overview" : "i Technical details", 'i'});
    if (editing != Input::None) {
        const string label = editing == Input::Filter ? "File filter: " : editing == Input::File ? "Open path: " : "Directory: ";
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{"Enter Open", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    return page;
}

}
