#include "ui/TuiCampaigns.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <system_error>

namespace m1tmc {

using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SAVED_CAMPAIGN_FILES = 128;
constexpr size_t MAXIMUM_CAMPAIGN_DIRECTORY_ENTRIES = 4096;
constexpr size_t MAXIMUM_CAMPAIGN_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_CAMPAIGN_DETAIL_LINES = 16384;

}

TuiCampaigns::TuiCampaigns(path directory) : directory(directory.empty() ? path("m1tmc-campaigns") : move(directory)) {}

void TuiCampaigns::open() {
    cancel_input();
    inspector.close();
    view = View::Files;
    refresh_files();
}

void TuiCampaigns::close() {
    cancel_input();
    inspector.close();
}

void TuiCampaigns::cancel_input() {
    editing = Input::None;
    input.clear();
    inspector.cancel_input();
}

bool TuiCampaigns::input_active() const {
    return editing != Input::None || inspector.input_active();
}

void TuiCampaigns::refresh_files() {
    files.clear();
    std::error_code error;
    std::filesystem::directory_iterator entries(directory, error);
    message = error ? "No saved campaign directory yet, or directory unreadable. o opens a file elsewhere." : "Saved files are read-only. Enter opens the selected file.";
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
        message = "Opened a saved snapshot. No campaign is running from this file.";
    } else {
        auto preset = load_packet_campaign_settings(file);
        if (!preset) {
            message = result.error();
            return;
        }
        settings = move(*preset);
        current.reset();
        view = View::Settings;
        message = "Saved settings are read-only here. In a mutation preview, l loads them onto the selected draft.";
    }
    current_file = file;
    selected_case = 0;
    selected_response = 0;
    detail_offset = 0;
    responses = false;
    inspector.close();
}

void TuiCampaigns::paste(unsigned char value) {
    if (editing != Input::None && value >= ' ' && value < 127 && input.size() < MAXIMUM_CAMPAIGN_PATH_CHARACTERS) {
        input.push_back(static_cast<char>(value));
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
        detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, static_cast<long long>(MAXIMUM_CAMPAIGN_DETAIL_LINES)));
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
    } else if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    } else if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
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
        inspector.open(current->session, {response.sequence, response.context, response.packet, false}, "saved server response #" + to_string(response.sequence) + " read-only");
    } else if (item.packet) {
        inspector.open(current->session, {current->source_sequence, current->context, *item.packet, false}, "saved candidate case " + to_string(item.index) + " read-only");
    } else {
        message = "This case has no candidate payload.";
    }
}

void TuiCampaigns::key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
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
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            if (!input.empty()) {
                input.pop_back();
            }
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
    } else if (value == 'u') {
        inspect_packet();
    }
}

vector<string> TuiCampaigns::render(vector<string> screen, size_t columns) {
    if (inspector.visible) {
        return inspector.render(move(screen), columns);
    }
    if (columns < MINIMUM_TERMINAL_COLUMNS || screen.size() < MINIMUM_TERMINAL_ROWS) {
        return screen;
    }
    const size_t width = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    for (auto& line : screen) {
        line.clear();
    }
    screen[0] = "SAVED CAMPAIGNS | read-only";
    screen[1] = view == View::Files ? "Directory: " + directory.string() : "File: " + current_file.string();
    vector<string> list;
    string detail = "Saved results preserve the status observed at save time. Pending, queued and unconfirmed cases remain unconfirmed. Opening a file cannot send packets.\n";
    size_t cursor = selected;
    if (view == View::Files) {
        for (const auto& file : files) {
            list.push_back(file.filename().string());
        }
    } else if (view == View::Run && current) {
        const auto& item = current->cases[selected_case];
        cursor = responses ? selected_response : selected_case;
        if (responses) {
            screen[0] = "SAVED SERVER OBSERVATIONS | case " + to_string(item.index) + " | read-only";
            for (const auto& response : item.responses.packets) {
                list.push_back("#" + to_string(response.sequence) + " " + packet_name(response.packet, response.context));
            }
            detail = selected_response < item.responses.packets.size() ? describe_campaign_response(item.responses.packets[selected_response]) : describe_campaign_responses(item.responses);
        } else {
            for (const auto& candidate : current->cases) {
                list.push_back(to_string(candidate.index) + " " + string(packet_campaign_case_status_name(candidate.status)));
            }
            detail = describe_packet_campaign(*current, item.index);
        }
    } else if (view == View::Comparison && current && baseline) {
        screen[0] = "SAVED CAMPAIGN COMPARISON | read-only";
        screen[1] = "Before: " + baseline_file.string() + " | after: " + current_file.string();
        detail = describe_packet_campaign_comparison(*baseline, *current);
    } else if (view == View::Settings && settings) {
        screen[0] = "SAVED CAMPAIGN SETTINGS | read-only";
        const auto& options = settings->options;
        detail = "Recipe: " + packet_mutation_recipe_text(settings->recipe) + "\nRange: " + to_string(options.first_case) + ".." + to_string(options.last_case)
            + "\nDelay: " + to_string(options.delay_ms) + " ms\nResponse: " + to_string(options.response_ms) + " ms\nWrite timeout: " + to_string(options.write_timeout_ms)
            + " ms\n\nTo apply these settings, open a draft's mutation preview and press l. Generate a new preview with g before starting a campaign.\n";
    }
    const size_t rows = screen.size() - 7;
    const size_t left_width = list.empty() ? 0 : width / 3;
    const size_t right_width = left_width ? width - left_width - 3 : width;
    const auto lines = wrap_terminal_lines(detail, right_width);
    const size_t start = lines.size() > rows ? min(detail_offset, lines.size() - rows) : 0;
    const size_t first = cursor >= rows ? cursor - rows + 1 : 0;
    for (size_t row = 0; row < rows; ++row) {
        string left;
        if (left_width) {
            if (first + row < list.size()) {
                left = string(first + row == cursor ? "> " : "  ") + list[first + row];
            }
            left = terminal_text(left, left_width);
            left.resize(left_width, ' ');
            left += " | ";
        }
        screen[3 + row] = left + (start + row < lines.size() ? lines[start + row] : "");
    }
    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = "Enter open | o path | D directory | l/r files | b baseline | c compare";
    screen.back() = "j/k select | [ ] details | v responses | u bytes | Esc packets";
    if (editing != Input::None) {
        const string prefix = editing == Input::File ? "Open path: " : "Directory: ";
        const size_t available = width - prefix.size();
        screen[screen.size() - 2] = prefix + input.substr(input.size() > available ? input.size() - available : 0);
        screen.back() = "Enter opens locally | Ctrl+U clears | Esc cancels";
    }
    for (auto& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

}
