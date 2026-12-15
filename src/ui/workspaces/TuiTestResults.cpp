// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiTestResults.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketVariantInspection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <chrono>
#include <system_error>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SAVED_TEST_RESULTS = 128;
constexpr size_t MAXIMUM_TEST_RUN_DIRECTORY_ENTRIES = 4096;
constexpr size_t MAXIMUM_TEST_RUN_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_TEST_RUN_DETAIL_LINES = 16384;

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

    return string(results ? community_messages().text("tui.campaigns.experiment_results") : community_messages().text("tui.campaigns.saved_variants")) + tui_timestamp(time);
}

}

TuiTestResults::TuiTestResults(path directory) : directory(directory.empty() ? path("m1tmc-campaigns") : std::move(directory)) {
}

void TuiTestResults::open() {
    cancel_input();
    inspector.close();

    view = View::Files;
    technical = false;

    refresh_files();
}

void TuiTestResults::close() {
    cancel_input();
    inspector.close();
}

bool TuiTestResults::go_back() {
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

bool TuiTestResults::input_active() const {
    return editing != Input::None || inspector.input_active();
}

void TuiTestResults::cancel_input() {
    editing = Input::None;
    input.clear();
    text_input.reset();
    inspector.cancel_input();
}

void TuiTestResults::key(unsigned char value) {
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
        inspector.open(0, {variants->source.source_sequence, variants->source.context, variants->source.packet, false}, community_messages().text("tui.campaigns.saved_original_read_only"));
    } else if ((value == '\r' || value == '\n') && view != View::Files) {
        inspect_packet();
    } else if (value == 'j' || value == 'k') {
        navigate(value == 'j' ? 1 : -1);
    } else if (value == '[' || value == ']') {
        detail_offset = value == '[' ? (detail_offset > 5 ? detail_offset - 5 : 0) : min(detail_offset + 5, MAXIMUM_TEST_RUN_DETAIL_LINES);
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

        message = community_messages().text("tui.campaigns.comparison_baseline_cleared");
    } else if (value == 'b' && current && view != View::Files) {
        baseline = current;
        baseline_file = current_file;
        baseline_label = current_label;
        message = community_messages().text("tui.campaigns.pinned_this_snapshot_as_the_comparison_baseline_l_lists");
    } else if (value == 'c' && current && baseline && view != View::Files) {
        view = view == View::Comparison ? View::Run : View::Comparison;
        detail_offset = 0;
        message = community_messages().text("tui.campaigns.before_after", {{"baseline_label", baseline_label}, {"current_label", current_label}});
    } else if (value == 'c') {
        message = community_messages().text("tui.campaigns.open_a_run_and_press_b_to_pin_it");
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

void TuiTestResults::paste(unsigned char value) {
    if (editing != Input::None) {
        text_input.append(input, value, MAXIMUM_TEST_RUN_PATH_CHARACTERS);

        if (text_input.failed()) {
            message = text_input.error();
        }
    }
}

void TuiTestResults::escape(string_view sequence) {
    if (inspector.visible) {
        inspector.escape(sequence);
    } else if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
    }
}

void TuiTestResults::navigate(int offset) {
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
        detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, static_cast<long long>(MAXIMUM_TEST_RUN_DETAIL_LINES)));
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

void TuiTestResults::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }

    detail_offset = offset;
}

string TuiTestResults::copy_selection() const {
    if (view == View::Files) {
        return selected < files.size() ? community_messages().text("tui.campaigns.summary_2", {{"selected_string", files[selected].string()}, {"preview_preview_error", preview ? investigation_summary(*preview) : preview_error}}) : "";
    }

    if (variants && view == View::Variants) {
        return community_messages().text("tui.campaigns.file_2", {{"current_file_string", current_file.string()}, {"variants_selected_case", describe_packet_variant_case(*variants, selected_case + 1)}});
    }

    if (current) {
        return community_messages().text("tui.campaigns.file_3", {{"current_file_string", current_file.string()}, {"selected_case_index", describe_packet_test_run(*current, current->cases[selected_case].index)}});
    }

    return community_messages().text("tui.campaigns.file", {{"current_file_string", current_file.string()}});
}

bool TuiTestResults::inspecting_bytes() const {
    return inspector.visible;
}

bool TuiTestResults::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.visible && inspector.select_at(page, areas, x, y, extend);
}

bool TuiTestResults::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiTestResults::cancel_byte_drag() {
    inspector.cancel_drag();
}

void TuiTestResults::refresh_files() {
    const auto previous = selected < files.size() ? files[selected] : path{};
    files.clear();
    file_labels.clear();
    preview.reset();
    preview_path.clear();

    std::error_code error;
    std::filesystem::directory_iterator entries(directory, error);
    directory_error.clear();
    message.clear();
    const std::filesystem::directory_iterator end;
    size_t scanned = 0;
    std::vector<std::pair<std::filesystem::file_time_type, path>> found;

    while (!error && entries != end) {
        if (++scanned > MAXIMUM_TEST_RUN_DIRECTORY_ENTRIES) {
            message = community_messages().text("tui.campaigns.directory_scan_stopped_after_4096_entries_open_path_chooses");
            break;
        }

        if (
            entries->is_regular_file(error) &&
            entries->path().extension() == ".json" &&
            folded(entries->path().filename().string()).contains(folded(filter))
        ) {
            const auto modified = entries->last_write_time(error);

            if (!error) {
                found.emplace_back(modified, entries->path());
            }
        }

        if (error) {
            break;
        }
        entries.increment(error);
    }

    if (error) {
        directory_error = error == std::errc::no_such_file_or_directory
            ? community_messages().text("tui.campaigns.folder_missing")
            : community_messages().text("tui.campaigns.no_saved_investigation_directory_yet_or_directory_unreadable_open", {{"reason", error.message()}});
    }

    std::sort(found.begin(), found.end(), [](const auto& left, const auto& right) {
        return left.first != right.first ? left.first > right.first : left.second < right.second;
    });

    if (found.size() > MAXIMUM_SAVED_TEST_RESULTS) {
        message = community_messages().text("tui.campaigns.showing_the_newest_128_matching_files_filter_by_name");
    }

    for (size_t index = 0; index < std::min(found.size(), MAXIMUM_SAVED_TEST_RESULTS); ++index) {
        file_labels.push_back(file_label(found[index].second, found[index].first));
        files.push_back(std::move(found[index].second));
    }

    const auto selected_file = std::ranges::find(files, previous);
    selected = selected_file == files.end() ? 0 : static_cast<size_t>(selected_file - files.begin());
    detail_offset = 0;
    preview_file();
}

void TuiTestResults::preview_file() {
    if (selected >= files.size() || preview_path == files[selected]) {
        return;
    }

    preview_path = files[selected];
    auto loaded = load_packet_investigation(preview_path);
    preview = loaded ? std::optional<SavedPacketInvestigation>{std::move(*loaded)} : std::nullopt;
    preview_error = loaded ? "" : loaded.error();
}

bool TuiTestResults::load_file(const path& file) {
    auto result = load_packet_investigation(file);

    if (!result) {
        message = result.error();
        return false;
    }

    current.reset();
    settings.reset();
    variants.reset();

    if (auto* run = std::get_if<PacketTestRunSnapshot>(&*result)) {
        current = std::move(*run);
        view = View::Run;
        message = community_messages().text("tui.campaigns.historical_results_read_only");
    } else if (auto* preset = std::get_if<PacketTestRunSettings>(&*result)) {
        settings = std::move(*preset);
        view = View::Settings;
        message = community_messages().text("tui.campaigns.read_only_settings_load_them_in_packet_experiments_to");
    } else {
        variants = std::move(std::get<PacketVariantBatch>(*result));
        view = View::Variants;
        message = community_messages().text("tui.campaigns.saved_local_candidates_no_transmission_is_implied");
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

void TuiTestResults::inspect_packet() {
    if (view == View::Variants && variants) {
        const auto& item = variants->cases[selected_case];

        if (!item.packet) {
            message = community_messages().text("tui.campaigns.this_rejected_value_has_no_encoded_candidate_bytes");
            return;
        }

        inspector.open(0, {variants->source.source_sequence, variants->source.context, *item.packet, false}, community_messages().text("tui.campaigns.saved_candidate_read_only"));
        return;
    }

    if (view != View::Run || !current) {
        return;
    }

    const auto& item = current->cases[selected_case];

    if (responses) {
        if (selected_response >= item.responses.packets.size()) {
            message = community_messages().text("tui.campaigns.no_retained_response_selected");
            return;
        }

        const auto& response = item.responses.packets[selected_response];

        if (response.payload_truncated) {
            message = community_messages().text("tui.campaigns.this_payload_is_incomplete_inspect_its_metadata_and_hex");
            return;
        }

        inspector.open(current->session, {response.sequence, response.context, response.packet, false}, community_messages().text("tui.campaigns.saved_subsequent_packet_read_only", {{"response_sequence", to_string(response.sequence)}}));
    } else if (item.packet) {
        inspector.open(current->session, {current->source_sequence, current->context, *item.packet, false}, community_messages().text("tui.campaigns.saved_candidate_case_read_only", {{"item_index", to_string(item.index)}}));
    } else {
        message = community_messages().text("tui.campaigns.this_case_has_no_candidate_payload");
    }
}

}
