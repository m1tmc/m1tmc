// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include "ui/TuiModel.hpp"
#include "control/PacketHex.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace m1tmc {

using ftxui::Button;
using ftxui::Element;
using ftxui::Event;
using ftxui::flex;
using ftxui::dim;
using ftxui::Mouse;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::vbox;
using ftxui::Container::Horizontal;
using ftxui::Container::Vertical;
using ftxui::Dimension::Fixed;
using std::array;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

constexpr unsigned char CONTEXT_COPY_PACKET = 128;
constexpr size_t MAXIMUM_CLIPBOARD_BYTES = 64 * 1024;

string clipboard_sequence(string_view contents) {
    constexpr string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    string encoded;
    for (size_t start = 0; start < contents.size(); start += 3) {
        const auto remaining = contents.size() - start;
        const auto first = static_cast<unsigned char>(contents[start]);
        const auto second = remaining > 1 ? static_cast<unsigned char>(contents[start + 1]) : 0;
        const auto third = remaining > 2 ? static_cast<unsigned char>(contents[start + 2]) : 0;
        encoded.push_back(alphabet[first >> 2]);
        encoded.push_back(alphabet[((first & 3) << 4) | (second >> 4)]);
        encoded.push_back(remaining > 1 ? alphabet[((second & 15) << 2) | (third >> 6)] : '=');
        encoded.push_back(remaining > 2 ? alphabet[third & 63] : '=');
    }
    return "\x1b]52;c;" + encoded + "\x07";
}

constexpr size_t MAXIMUM_HEX_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_NAME_FILTER_CHARACTERS = 64;
constexpr auto FILE_DOUBLE_CLICK_INTERVAL = milliseconds(500);

}

TuiWorkspace::TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status,
    InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs)
    : context_menu([this](unsigned char value) { activate_context_action(value); }), sessions(move(sessions)), history(move(history)), drafts(drafts), status(move(status)), logs(logs), repeater(move(drafts)), intercept(move(interception)),
      scripts(move(scripts)), action_bar([this](unsigned char value) { key(value); }), section_bar([this](unsigned char value) { key(value); }) {
    build_controls();
}

vector<TuiAction> TuiWorkspace::context_actions(const TuiPage& view) const {
    if (help || layout_controls || mutations.visible || byte_inspector_visible() || !view.prompt.empty() ||
        !tui_selectable_list(view.primary) || !view.primary.selected || *view.primary.selected >= view.primary.lines.size()) {
        return {};
    }
    vector<TuiAction> actions;
    if (page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog && !model.history.entries.empty()) {
        const auto& packet = model.history.entries[model.selected];
        bool compatible = false;
        for (const auto& connection : model.sessions) {
            if (connection.number == model.session) {
                compatible = connection.ready && connection.inspecting && connection.protocol == packet.context.protocol_version &&
                    connection.state == ProtocolState::Play && packet.context.state == ProtocolState::Play;
            }
        }
        actions = {{"Inspect packet", 'u'}, {"Send to Repeater", 'n', model.session.has_value()}, {"Intercept this type", 't', compatible}};
        for (const auto& action : view.actions) {
            if (action.key == 'b') {
                auto pin = action;
                pin.label = action.label.substr(2);
                actions.push_back(pin);
            }
        }
        actions.push_back({"Copy packet details", CONTEXT_COPY_PACKET, packet.packet.payload.size() < MAXIMUM_CLIPBOARD_BYTES / 2});
        return actions;
    }
    string_view keys;
    switch (page) {
        case Page::Packets:
            keys = model.packet_view == TuiPacketView::Catalog ? "nt" : "\rr";
            break;
        case Page::Repeater:
            keys = "\rEeJucsrx";
            break;
        case Page::Intercept:
            keys = intercept.inspection_packet() ? "\ruecfrdx" : "\rR";
            break;
        case Page::Entities:
            keys = "\runmr";
            break;
        case Page::Server:
            keys = "\ruy";
            break;
        case Page::Scripts:
            keys = "\rDy";
            break;
        case Page::Logs:
            keys = "y";
            break;
        case Page::Campaigns:
            keys = "\ruvbcy";
            break;
        default:
            return {};
    }
    for (const auto& action : view.actions) {
        if (keys.find(static_cast<char>(action.key)) != string_view::npos) {
            auto item = action;
            const auto separator = item.label.find(' ');
            if (separator != string::npos) {
                item.label.erase(0, separator + 1);
            }
            if (page == Page::Intercept && !intercept.inspection_packet() && item.key == '\r') {
                item.label = "Review interception target";
            }
            actions.push_back(move(item));
        }
    }
    return actions;
}

TuiWorkspace::ContextBinding TuiWorkspace::context_binding(const TuiPage& view) const {
    ContextBinding binding{page, model.session, {}, view.primary.title, {}, view.primary.selected, {}};
    if (binding.selected && *binding.selected < view.primary.lines.size()) {
        binding.row = view.primary.lines[*binding.selected];
    }
    for (const auto& connection : model.sessions) {
        if (connection.number == model.session) {
            binding.connection = connection;
        }
    }
    if (page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog && !model.history.entries.empty()) {
        binding.packet = model.history.entries[model.selected];
    } else if (page == Page::Repeater) {
        binding.packet = repeater.inspection_packet();
    } else if (page == Page::Intercept) {
        binding.packet = intercept.inspection_packet();
    }
    return binding;
}

bool TuiWorkspace::context_matches(const TuiPage& view) const {
    if (!menu_binding) {
        return false;
    }
    const auto current = context_binding(view);
    const auto& previous = *menu_binding;
    if (current.page != previous.page || current.session != previous.session || current.title != previous.title ||
        current.row != previous.row || current.selected != previous.selected || current.connection.has_value() != previous.connection.has_value() ||
        current.packet.has_value() != previous.packet.has_value()) {
        return false;
    }
    if (current.connection) {
        const auto& first = *current.connection;
        const auto& second = *previous.connection;
        if (first.identity != second.identity || first.protocol != second.protocol || first.protocol_generation != second.protocol_generation ||
            first.state != second.state || first.compression_threshold != second.compression_threshold || first.ready != second.ready || first.inspecting != second.inspecting || first.encrypted != second.encrypted) {
            return false;
        }
    }
    if (current.packet) {
        const auto& first = *current.packet;
        const auto& second = *previous.packet;
        return first.sequence == second.sequence && first.packet.identifier == second.packet.identifier && first.packet.payload == second.packet.payload &&
            first.context.protocol_version == second.context.protocol_version && first.context.state == second.context.state && first.context.direction == second.context.direction;
    }
    return true;
}

void TuiWorkspace::open_context_menu(int x, int y) {
    pause_following();
    const auto view = active_view(render_rows, render_columns);
    const auto actions = context_actions(view);
    if (actions.empty()) {
        return;
    }
    cancel_drag();
    file_click.reset();
    toolbar_focused = false;
    menu_binding = context_binding(view);
    context_menu.open(actions, x, y);
    view_dirty = true;
}

void TuiWorkspace::activate_context_action(unsigned char value) {
    const auto view = active_view(render_rows, render_columns);
    const bool valid = context_matches(view);
    context_menu.close();
    menu_binding.reset();
    if (!valid) {
        notice = "Item changed; Actions closed. Select the current item again.";
        view_dirty = true;
        return;
    }
    if (value == CONTEXT_COPY_PACKET) {
        copy_packet_details();
    } else {
        key(value);
    }
}

void TuiWorkspace::copy_packet_details() {
    if (page != Page::Packets || model.history.entries.empty()) {
        return;
    }
    const auto& packet = model.history.entries[model.selected];
    if (packet.packet.payload.size() >= MAXIMUM_CLIPBOARD_BYTES / 2) {
        notice = "Packet details exceed the 64 KiB clipboard limit.";
        return;
    }
    const auto row = model.render(render_columns, render_rows).primary.lines[model.selected];
    const string text = row + "\nProtocol: " + to_string(packet.context.protocol_version) + "\nPayload hex: " + encode_packet_hex(packet.packet.payload);
    if (text.size() > MAXIMUM_CLIPBOARD_BYTES) {
        notice = "Packet details exceed the 64 KiB clipboard limit.";
        return;
    }
    clipboard_request = clipboard_sequence(text);
    notice = "Clipboard request sent (OSC 52); terminal support required.";
    view_dirty = true;
}

void TuiWorkspace::set_preferences_file(std::filesystem::path file) {
    cancel_drag();
    preferences_file = move(file);
    const auto loaded = load_tui_preferences(preferences_file);
    preferences = loaded ? *loaded : TuiPreferences{};
    saved_preferences.reset();
    std::error_code error;
    if (loaded && std::filesystem::is_regular_file(preferences_file, error)) {
        saved_preferences = preferences;
    }
    preferences_error = loaded ? "" : loaded.error();
    if (!loaded) {
        notice = preferences_error + " Using defaults.";
    }
    view_dirty = true;
}

TuiPreferencesAccess TuiWorkspace::preferences_access() {
    return {
        [this] { return TuiPreferencesSnapshot{preferences, saved_preferences, preferences_error}; },
        [this](const TuiPreferences& updated) -> std::expected<void, string> {
            const auto saved = persist_preferences(updated);
            if (!saved) {
                return saved;
            }
            cancel_drag();
            preferences = updated;
            view_dirty = true;
            return {};
        },
        preferences_file};
}

string TuiWorkspace::layout_key(bool byte_view) const {
    if (byte_view) {
        return string(tui_layout_key(TuiLayoutView::Bytes));
    }
    if (page == Page::Packets) {
        if (model.packet_view == TuiPacketView::Catalog) {
            return string(tui_layout_key(TuiLayoutView::Catalog));
        }
        if (model.packet_view == TuiPacketView::Hidden) {
            return string(tui_layout_key(TuiLayoutView::Hidden));
        }
        if (model.packet_view == TuiPacketView::Watchlist) {
            return model.packet_list_visible() ? string(tui_layout_key(TuiLayoutView::Watched)) : string(tui_layout_key(TuiLayoutView::Watchlist));
        }
        if (model.bookmarks_only) {
            return string(tui_layout_key(TuiLayoutView::Pins));
        }
        return model.filters_visible ? string(tui_layout_key(TuiLayoutView::Filters)) : string(tui_layout_key(TuiLayoutView::Packets));
    }
    constexpr array<TuiLayoutView, 9> views{TuiLayoutView::Packets, TuiLayoutView::Repeater, TuiLayoutView::Interception,
        TuiLayoutView::Entities, TuiLayoutView::Server, TuiLayoutView::Scripts, TuiLayoutView::Runs, TuiLayoutView::Status, TuiLayoutView::Logs};
    return string(tui_layout_key(views[static_cast<size_t>(page)]));
}

void TuiWorkspace::pause_following() {
    if (page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog) {
        model.paused = true;
    } else if (page == Page::Logs) {
        log_view.navigate(0, logs);
    } else if (page == Page::Server) {
        fingerprint.navigate(0);
    }
}

string TuiWorkspace::list_context(bool secondary) const {
    return std::to_string(static_cast<size_t>(page)) + (help ? "/help/" + to_string(help_section) : "") + (secondary ? "/secondary" : "/primary");
}

bool TuiWorkspace::packet_colors_enabled() const {
    const char* no_color = std::getenv("NO_COLOR");
    return preferences.packet_colors && (!no_color || !*no_color);
}

std::expected<void, string> TuiWorkspace::persist_preferences(const TuiPreferences& updated) {
    const auto saved = save_tui_preferences(preferences_file, updated);
    if (!saved) {
        preferences_error = saved.error();
        return saved;
    }
    saved_preferences = updated;
    preferences_error.clear();
    return {};
}

void TuiWorkspace::save_preferences() {
    const auto saved = persist_preferences(preferences);
    if (!saved) {
        notice = "Using preferences for this workbench; save failed: " + preferences_error;
    }
}

void TuiWorkspace::apply_preferences(TuiPage& result, size_t columns, size_t rows) const {
    result.primary.packet_colors = packet_colors_enabled();
    result.resizable = result.resizable && !help && (!input_active() || result.byte_inspector) &&
        (!mutations.visible || result.byte_inspector) && !result.primary.text_area && !result.secondary.title.empty();
    if (result.byte_inspector) {
        return;
    }
    if (!result.resizable) {
        return;
    }
    const auto found = preferences.panes.find(layout_key(result.byte_inspector));
    if (found == preferences.panes.end()) {
        return;
    }
    const auto& size = found->second;
    if (result.stacked && size.height_percent) {
        const auto body_rows = rows + (result.action_toolbar ? result.shortcuts.size() : 0);
        result.primary_rows = std::max(size_t{1}, tui_panel_rows(result, body_rows) * *size.height_percent / 100);
    } else if (!result.stacked && size.width_percent) {
        result.primary_columns = columns * *size.width_percent / 100;
    }
}

void TuiWorkspace::cancel_drag() {
    list_viewports.cancel_drag();
    inspector.cancel_drag();
    entities.cancel_byte_drag();
    fingerprint.cancel_byte_drag();
    mutations.cancel_byte_drag();
    campaigns.cancel_byte_drag();
    if (!pane_drag) {
        return;
    }
    if (pane_drag->original) {
        preferences.panes[pane_drag->view] = *pane_drag->original;
    } else {
        preferences.panes.erase(pane_drag->view);
    }
    pane_drag.reset();
    view_dirty = true;
}

void TuiWorkspace::update_drag(const Mouse& mouse) {
    auto& drag = *pane_drag;
    const int coordinate = drag.stacked ? mouse.y : mouse.x;
    if (!drag.changed && coordinate == drag.start) {
        return;
    }
    const int total = drag.stacked ? drag.secondary.y_max - drag.primary.y_min + 1 - 4 : drag.secondary.x_max - drag.primary.x_min + 1;
    if (total < (drag.stacked ? 2 : 48)) {
        return;
    }
    const int first = drag.stacked ? coordinate - drag.grab_offset - drag.primary.y_min - 1 : coordinate - drag.grab_offset - drag.primary.x_min + 1;
    const int minimum = drag.stacked ? 1 : 24;
    const int clamped = std::clamp(first, minimum, total - minimum);
    const auto percent = static_cast<size_t>(std::clamp((clamped * 100 + total - 1) / total, static_cast<int>(MINIMUM_PANE_PERCENT), static_cast<int>(MAXIMUM_PANE_PERCENT)));
    auto& size = preferences.panes[drag.view];
    (drag.stacked ? size.height_percent : size.width_percent) = percent;
    drag.changed = true;
    view_dirty = true;
}

bool TuiWorkspace::drag_mouse(const Mouse& mouse) {
    const bool modified = mouse.shift || mouse.meta || mouse.control;
    if (pane_drag) {
        if (modified || mouse.x < 0 || mouse.y < 0 || mouse.button != Mouse::Left || (mouse.motion != Mouse::Moved && mouse.motion != Mouse::Released)) {
            cancel_drag();
            return true;
        }
        update_drag(mouse);
        if (mouse.motion == Mouse::Released) {
            const bool changed = pane_drag->changed;
            pane_drag.reset();
            if (changed) {
                save_preferences();
            }
        }
        return true;
    }
    if (!modified && mouse.button == Mouse::Left && mouse.motion == Mouse::Pressed && !view_dirty && (!input_active() || displayed.byte_inspector) && areas.divider_at(mouse.x, mouse.y)) {
        const auto name = layout_key(displayed.byte_inspector);
        const auto found = preferences.panes.find(name);
        const auto original = found == preferences.panes.end() ? std::optional<TuiPaneSize>{} : std::optional<TuiPaneSize>{found->second};
        const int coordinate = areas.stacked ? mouse.y : mouse.x;
        const int edge = areas.stacked ? areas.primary_frame.y_max : areas.primary_frame.x_max;
        pane_drag = PaneDrag{name, original, areas.primary_frame, areas.secondary_frame, areas.stacked, coordinate, coordinate - edge};
        file_click.reset();
        return true;
    }
    return false;
}

void TuiWorkspace::set_entities(EntityWorkspaceAccess access) {
    view_dirty = true;
    entities = TuiEntities(move(access));
}

void TuiWorkspace::set_fingerprint(FingerprintWorkspaceAccess access) {
    view_dirty = true;
    fingerprint = TuiFingerprint(move(access));
}

void TuiWorkspace::set_mutations(MutationWorkspaceAccess access, std::filesystem::path directory) {
    file_click.reset();
    view_dirty = true;
    campaigns = TuiCampaigns(directory.empty() ? std::filesystem::path("m1tmc-campaigns") : directory.parent_path() / "campaigns");
    mutations = TuiMutations(move(access), move(directory));
}

std::optional<std::uint64_t> TuiWorkspace::selected_session() const {
    return model.session;
}

void TuiWorkspace::refresh_repeater() {
    const auto current = std::ranges::find(model.sessions, model.session.value_or(0), &SessionSnapshot::number);
    const bool ready = current != model.sessions.end() && current->ready;
    repeater.refresh(model.session, ready);
}

void TuiWorkspace::refresh() {
    view_dirty = true;
    const auto previous_session = model.session;
    model.refresh(sessions ? sessions() : vector<SessionSnapshot>{}, history, page == Page::Scripts ? scripts.execution_protocol() : std::nullopt);
    if (previous_session != model.session) {
        list_viewports.clear();
    }
    catalog.refresh(model.sessions, model.session);
    const auto script_connection = std::ranges::find(model.sessions, model.session.value_or(0), &SessionSnapshot::number);
    scripts.refresh(model.session, script_connection == model.sessions.end() ? std::nullopt : std::optional<SessionSnapshot>{*script_connection});
    refresh_repeater();
    intercept.refresh_browser(model.sessions, model.session);
    entities.refresh(model.session);
    fingerprint.refresh();
    if (context_menu.visible() && !context_matches(active_view(render_rows, render_columns))) {
        context_menu.close();
        menu_binding.reset();
    }
    inspector.refresh();
    if (inspector.visible && (!model.session || *model.session != inspector.session)) {
        inspector.close();
    }
}

bool TuiWorkspace::byte_inspector_visible() const {
    return inspector.visible || (page == Page::Entities && entities.inspecting_bytes()) || (page == Page::Server && fingerprint.inspecting_bytes()) ||
        (mutations.visible && mutations.inspecting_bytes()) || (page == Page::Campaigns && campaigns.inspecting_bytes());
}

bool TuiWorkspace::input_active() const {
    if (inspector.visible) {
        return inspector.input_active();
    }
    if (filter_kind || inspector.input_active() || mutations.input_active()) {
        return true;
    }
    switch (page) {
        case Page::Repeater:
            return repeater.input_active();
        case Page::Intercept:
            return intercept.input_active();
        case Page::Scripts:
            return scripts.input_active();
        case Page::Entities:
            return entities.input_active();
        case Page::Server:
            return fingerprint.input_active();
        case Page::Campaigns:
            return campaigns.input_active();
        default:
            return false;
    }
}

void TuiWorkspace::suspend() {
    context_menu.close();
    menu_binding.reset();
    cancel_drag();
    file_click.reset();
    toolbar_focused = false;
    drawable = false;
    view_dirty = true;
}

void TuiWorkspace::reset_connection() {
    suspend();
    filter_kind = 0;
    filter_text.clear();
    text_input.reset();
    inspector.close();
    mutations.close();
    scripts.close();
    scripts.refresh({});
    entities.close();
    fingerprint.close();
    model.refresh({}, {});
    model.select_packet_view(TuiPacketView::Live);
    catalog.refresh({}, {});
    repeater.refresh({}, false);
    intercept.refresh_browser({}, {});
    list_viewports.clear();
    select_page(Page::Packets);
}

void TuiWorkspace::show_help(bool visible) {
    if (visible && !help) {
        previous_info_offset = info_offset;
        help_section = 0;
        info_offset = 0;
    } else if (!visible && help) {
        info_offset = previous_info_offset;
    }
    help = visible;
    context_menu.close();
    menu_binding.reset();
    toolbar_focused = false;
    view_dirty = true;
}

void TuiWorkspace::select_page(Page next) {
    context_menu.close();
    menu_binding.reset();
    cancel_drag();
    toolbar_focused = false;
    layout_controls = false;
    file_click.reset();
    view_dirty = true;
    if (input_active()) {
        notice = "Finish the edit or press Esc before switching workspaces.";
        return;
    }
    const auto draft = page == Page::Repeater ? repeater.inspection_packet() : std::optional<PacketHistoryEntry>{};
    const PacketHistoryEntry* selected = nullptr;
    if (draft) {
        selected = &*draft;
    } else if (!model.history.entries.empty()) {
        selected = &model.history.entries[model.selected];
    }
    if (next == Page::Intercept && page != next) {
        intercept.open(selected);
    }
    if (next == Page::Scripts && page != next) {
        scripts.open(model.session);
        const auto current = std::ranges::find(model.sessions, model.session.value_or(0), &SessionSnapshot::number);
        scripts.refresh(model.session, current == model.sessions.end() ? std::nullopt : std::optional<SessionSnapshot>{*current});
    }
    if (next == Page::Entities && page != next) {
        entities.open(model.session);
    }
    if (next == Page::Server && page != next) {
        fingerprint.open();
    }
    if (next == Page::Campaigns && page != next) {
        campaigns.open();
    }
    inspector.close();
    mutations.close();
    repeater.visible = next == Page::Repeater;
    if (next != Page::Intercept) {
        intercept.close();
    }
    if (next != Page::Scripts) {
        scripts.close();
    }
    if (next != Page::Entities) {
        entities.close();
    }
    if (next != Page::Server) {
        fingerprint.close();
    }
    if (next != Page::Campaigns) {
        campaigns.close();
    }
    if (next == Page::Logs && page != next) {
        log_view.reset();
    }
    if (next != Page::Packets) {
        model.paused = true;
    }
    if (next == Page::Packets && (model.bookmarks_only || model.packet_view != TuiPacketView::Live)) {
        model.select_packet_view(TuiPacketView::Live);
    }
    page = next;
    model.filters_visible = false;
    navigation_buttons[static_cast<size_t>(page)]->TakeFocus();
    help = false;
    info_offset = 0;
    notice.clear();
}

void TuiWorkspace::back() {
    if (pane_drag) {
        cancel_drag();
        return;
    }
    if (layout_controls && !help) {
        layout_controls = false;
        notice.clear();
        view_dirty = true;
        return;
    }
    file_click.reset();
    view_dirty = true;
    notice.clear();
    if (filter_kind) {
        if (filter_kind == 'C' || filter_kind == 'p') {
            catalog.message = "Catalog edit cancelled.";
        }
        filter_kind = 0;
        filter_text.clear();
        text_input.reset();
        model.message = "Filter edit cancelled.";
        return;
    }
    if (inspector.input_active()) {
        inspector.cancel_input();
        return;
    }
    if (mutations.visible && mutations.input_active()) {
        mutations.key(TERMINAL_KEY_ESCAPE);
        return;
    }
    if (page == Page::Repeater && !inspector.visible && repeater.input_active()) {
        repeater.cancel_input();
        repeater.message = "Edit cancelled. Draft unchanged.";
        return;
    }
    if (page == Page::Intercept && intercept.input_active()) {
        intercept.key(TERMINAL_KEY_ESCAPE);
        return;
    }
    if (page == Page::Scripts && scripts.input_active()) {
        scripts.cancel_input();
        return;
    }
    if (page == Page::Entities && entities.input_active()) {
        entities.cancel_input();
        return;
    }
    if (page == Page::Server && fingerprint.input_active()) {
        fingerprint.cancel_input();
        return;
    }
    if (page == Page::Campaigns && campaigns.input_active()) {
        campaigns.cancel_input();
        return;
    }
    if (help) {
        show_help(false);
        return;
    }
    if (inspector.visible) {
        close_inspector();
        return;
    }
    if (mutations.visible) {
        mutations.key(TERMINAL_KEY_ESCAPE);
        return;
    }
    if (page == Page::Campaigns && campaigns.inspecting_bytes()) {
        campaigns.key(TERMINAL_KEY_ESCAPE);
        return;
    }
    if (page == Page::Packets && model.filters_visible) {
        model.filters_visible = false;
        model.detail_offset = 0;
        return;
    }
    if (page == Page::Packets && model.back_packet_view()) {
        return;
    }
    if ((page == Page::Entities && entities.go_back()) || (page == Page::Server && fingerprint.go_back()) || (page == Page::Campaigns && campaigns.go_back())) {
        return;
    }
    select_page(Page::Packets);
    model.message.clear();
}

void TuiWorkspace::navigate(int offset) {
    list_viewports.reveal(displayed.primary, list_context());
    toolbar_focused = false;
    cancel_drag();
    file_click.reset();
    view_dirty = true;
    if (input_active()) {
        return;
    }
    if (help || page == Page::Status) {
        info_offset = static_cast<size_t>(std::max(0LL, static_cast<long long>(info_offset) + offset));
        return;
    }
    if (mutations.visible) {
        mutations.navigate(offset);
        return;
    }
    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }
    switch (page) {
        case Page::Packets:
            if (model.packet_view == TuiPacketView::Catalog) {
                catalog.navigate(offset);
            } else {
                model.move_selection(offset);
            }
            break;
        case Page::Repeater:
            repeater.move_selection(offset);
            break;
        case Page::Intercept:
            intercept.navigate(offset);
            break;
        case Page::Scripts:
            scripts.navigate(offset);
            break;
        case Page::Entities:
            entities.navigate(offset);
            break;
        case Page::Server:
            fingerprint.navigate(offset);
            break;
        case Page::Campaigns:
            campaigns.navigate(offset);
            break;
        case Page::Logs:
            log_view.navigate(offset, logs);
            break;
        case Page::Status:
            break;
    }
}

void TuiWorkspace::escape(string_view sequence) {
    if (sequence == "\x1b[21;2~") {
        if (context_menu.visible() || !context_actions(displayed).empty()) {
            key(TERMINAL_KEY_ACTIONS);
        }
        return;
    }
    if (context_menu.visible()) {
        if (terminal_vertical_step(sequence) || sequence == "\x1b[Z") {
            context_menu.escape(sequence);
            view_dirty = true;
            return;
        }
        context_menu.close();
        menu_binding.reset();
    }
    cancel_drag();
    file_click.reset();
    view_dirty = true;
    if (displayed.action_toolbar && (help || (!input_active() && !mutations.visible))) {
        if (sequence == "\x1b[Z" || (toolbar_focused && (sequence == "\x1b[C" || sequence == "\x1b[D"))) {
            action_bar.focus_next(toolbar_focused && sequence != "\x1b[C", !toolbar_focused);
            toolbar_focused = true;
            return;
        }
        toolbar_focused = false;
    }
    if (terminal_vertical_step(sequence)) {
        list_viewports.reveal(displayed.primary, list_context());
    }
    constexpr array<string_view, 9> function_keys{"\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~", "\x1b[20~"};
    constexpr array<string_view, 4> alternate_keys{"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~"};
    for (size_t index = 0; index < function_keys.size(); ++index) {
        if (sequence == function_keys[index] || (index < alternate_keys.size() && sequence == alternate_keys[index])) {
            select_page(static_cast<Page>(index));
            return;
        }
    }
    if (help) {
        if (const auto step = terminal_vertical_step(sequence)) {
            navigate(*step);
        }
        return;
    }
    if (mutations.visible) {
        mutations.escape(sequence);
        return;
    }
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    switch (page) {
        case Page::Scripts:
            scripts.escape(sequence);
            return;
        case Page::Entities:
            entities.escape(sequence);
            return;
        case Page::Server:
            fingerprint.escape(sequence);
            return;
        case Page::Campaigns:
            campaigns.escape(sequence);
            return;
        case Page::Intercept:
            if (intercept.input_active()) {
                intercept.escape(sequence);
                return;
            }
            break;
        case Page::Repeater:
            if (repeater.input_active()) {
                repeater.escape(sequence);
                return;
            }
            break;
        default:
            break;
    }
    if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
    }
}

void TuiWorkspace::paste(unsigned char value) {
    cancel_drag();
    file_click.reset();
    view_dirty = true;
    if (mutations.visible) {
        mutations.paste(value);
        return;
    }
    if (inspector.visible) {
        inspector.paste_character(value);
        return;
    }
    if (filter_kind) {
        text_input.append(filter_text, value, (filter_kind == 'x' || filter_kind == 'W') ? MAXIMUM_HEX_FILTER_CHARACTERS : MAXIMUM_NAME_FILTER_CHARACTERS);
        if (text_input.failed()) {
            if (filter_kind == 'C' || filter_kind == 'p') {
                catalog.message = text_input.error();
            } else {
                model.message = text_input.error();
            }
        }
        return;
    }
    switch (page) {
        case Page::Repeater:
            repeater.paste_character(value);
            break;
        case Page::Intercept:
            intercept.paste_character(value);
            break;
        case Page::Scripts:
            scripts.paste(value);
            break;
        case Page::Entities:
            entities.paste_character(value);
            break;
        case Page::Server:
            fingerprint.paste_character(value);
            break;
        case Page::Campaigns:
            campaigns.paste(value);
            break;
        default:
            break;
    }
}

void TuiWorkspace::finish_paste() {
    if (inspector.visible) {
        inspector.finish_paste();
        view_dirty = true;
    }
}

void TuiWorkspace::begin_filter(unsigned char kind) {
    filter_kind = kind;
    text_input.reset();
    model.paused = true;
    if (kind == 'L') {
        filter_text = log_view.filter_text();
    } else if (kind == 'C') {
        filter_text = catalog.search_text();
    } else if (kind == 'p') {
        filter_text = catalog.protocol_text();
    } else if (kind == 'W') {
        filter_text = model.watches_text();
    } else if (kind == 'x') {
        filter_text = model.exclusions_text();
    } else if (kind == '/') {
        filter_text = model.filter.name;
    } else {
        filter_text.clear();
        text_input.reset();
    }
}

void TuiWorkspace::edit_filter(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (!text_input.ready()) {
            if (filter_kind == 'C' || filter_kind == 'p') {
                catalog.message = text_input.error();
            } else {
                model.message = text_input.error();
            }
            return;
        }
        bool applied = false;
        if (filter_kind == 'L') {
            log_view.set_filter(filter_text);
            applied = true;
        } else if (filter_kind == 'C') {
            applied = catalog.set_search(filter_text);
        } else if (filter_kind == 'p') {
            applied = catalog.set_protocol(filter_text);
        } else if (filter_kind == '/') {
            applied = model.set_name_filter(filter_text);
        } else if (filter_kind == 'z') {
            applied = model.set_size_filter(filter_text);
        } else if (filter_kind == 'x') {
            applied = model.set_exclusions(filter_text);
        } else if (filter_kind == 'W') {
            applied = model.set_watches(filter_text);
        } else {
            applied = model.set_packet_filter(filter_text);
        }
        if (applied) {
            filter_kind = 0;
        }
    } else if (value == TERMINAL_KEY_CLEAR) {
        filter_text.clear();
        text_input.reset();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(filter_text);
    } else {
        paste(value);
    }
}

void TuiWorkspace::create_draft() {
    if (!model.session) {
        model.message = "Select a packet in an active connection.";
        return;
    }
    if (page == Page::Entities) {
        const auto packet = entities.packet_for_draft();
        if (!packet) {
            return;
        }
        repeater.create(*packet);
        if (!repeater.visible) {
            entities.report(repeater.message);
            return;
        }
    } else if (model.packet_list_visible() && !model.history.entries.empty()) {
        repeater.create(model.history.entries[model.selected]);
    } else {
        model.message = "No packet selected. Clear the filters or wait for Play traffic.";
        return;
    }
    if (repeater.visible) {
        select_page(Page::Repeater);
    } else {
        model.message = repeater.message;
    }
}

void TuiWorkspace::create_catalog_draft(bool from_template) {
    const auto entry = catalog.selected_packet();
    if (!entry || !model.session || !catalog.can_create_draft()) {
        catalog.message = "Select a Play type matching the active connection protocol.";
        return;
    }
    std::optional<PacketHistoryEntry> source;
    if (from_template) {
        const auto packet = make_packet_template(*entry);
        if (!packet) {
            catalog.message = packet.error();
            return;
        }
        source = PacketHistoryEntry{0, entry->context, *packet, false};
    } else if (history) {
        PacketHistoryFilter filter;
        filter.direction = entry->context.direction;
        filter.identifier = entry->identifier;
        const auto retained = history(*model.session, filter);
        for (const auto& packet : retained.entries) {
            if (packet.context.protocol_version == entry->context.protocol_version && packet.context.state == entry->context.state) {
                source = packet;
                break;
            }
        }
    }
    if (!source) {
        catalog.message = "No retained example of this type. Wait for matching traffic or use a supported template.";
        return;
    }
    repeater.create(*source);
    if (!repeater.visible) {
        catalog.message = repeater.message;
        return;
    }
    select_page(Page::Repeater);
    if (from_template) {
        repeater.message = "Created local template. Review its defaults before sending.";
    }
}

void TuiWorkspace::open_inspector() {
    if (!model.session) {
        return;
    }
    if (page == Page::Repeater) {
        const auto draft = repeater.inspection_draft();
        if (draft) {
            inspector.open_draft(*model.session, *draft, drafts);
            if (repeater.comparison_visible()) {
                inspector.key('c');
            }
            if (const auto field = repeater.inspection_field()) {
                inspector.focus_field(*field);
            }
        }
    } else if (page == Page::Intercept) {
        intercept.open_bytes(inspector);
    } else if (page == Page::Packets && model.packet_list_visible() && !model.history.entries.empty()) {
        const auto& packet = model.history.entries[model.selected];
        inspector.open(*model.session, packet, "sequence " + to_string(packet.sequence));
        model.paused = true;
    }
}

void TuiWorkspace::close_inspector() {
    inspector.close();
    if (page == Page::Repeater) {
        refresh_repeater();
    } else if (page == Page::Intercept) {
        intercept.refresh_browser(model.sessions, model.session);
    }
}

void TuiWorkspace::edit_active_input(unsigned char value) {
    if (filter_kind) {
        edit_filter(value);
    } else if (mutations.visible) {
        mutations.key(value);
    } else if (inspector.visible) {
        inspector.key(value);
    } else {
        switch (page) {
            case Page::Repeater:
                repeater.key(value);
                break;
            case Page::Intercept:
                intercept.key(value);
                break;
            case Page::Scripts:
                scripts.key(value);
                break;
            case Page::Entities:
                entities.key(value);
                break;
            case Page::Server:
                fingerprint.key(value);
                break;
            case Page::Campaigns:
                campaigns.key(value);
                break;
            default:
                break;
        }
    }
}

bool TuiWorkspace::handle_navigation_key(unsigned char value) {
    if (value == 'j') {
        navigate(1);
        return true;
    }
    if (value == 'k') {
        navigate(-1);
        return true;
    }
    if (value != '[' && value != ']') {
        return false;
    }
    const int amount = value == '[' ? -5 : 5;
    switch (page) {
        case Page::Logs:
            scroll_details(amount);
            break;
        case Page::Repeater:
            repeater.scroll(amount);
            break;
        case Page::Intercept:
            intercept.scroll(amount);
            break;
        case Page::Packets:
            if (model.packet_view == TuiPacketView::Catalog) {
                catalog.scroll(amount);
            } else {
                model.scroll_detail(amount);
            }
            break;
        default:
            navigate(amount);
            break;
    }
    return true;
}

void TuiWorkspace::handle_page_key(unsigned char value) {
    if (page == Page::Logs) {
        if (value == ' ') {
            log_view.toggle_pause(logs);
        } else if (value == '/') {
            begin_filter('L');
        } else if (value == 'x') {
            log_view.set_filter({});
        } else if (value >= '1' && value <= '3') {
            log_view.set_severity(value);
        } else if (value == 'y') {
            const auto contents = log_view.copy_selection();
            if (!contents.empty()) {
                clipboard_request = clipboard_sequence(contents);
                notice = "Message copied to terminal clipboard.";
            }
        } else if (value == 'g') {
            select_page(Page::Packets);
        }
        return;
    }
    if (page == Page::Packets && model.packet_view == TuiPacketView::Catalog && value != '1' && value != '2' && value != '3' && value != '4') {
        switch (value) {
            case '/':
                begin_filter('C');
                break;
            case 'p':
                begin_filter('p');
                break;
            case 'P':
                catalog.follow_session();
                break;
            case 's':
                catalog.cycle_phase();
                break;
            case 'd':
                catalog.cycle_direction();
                break;
            case 'a':
                catalog.clear_filters();
                break;
            case 'n':
                create_catalog_draft(false);
                break;
            case 't':
                create_catalog_draft(true);
                break;
            default:
                break;
        }
        return;
    }
    switch (value) {
        case 'v':
            select_page(page == Page::Repeater ? Page::Packets : Page::Repeater);
            return;
        case 't':
            select_page(page == Page::Intercept ? Page::Packets : Page::Intercept);
            return;
        case 'g':
            select_page(Page::Logs);
            return;
        case 'i':
            select_page(Page::Status);
            return;
        default:
            break;
    }
    if (page == Page::Intercept) {
        intercept.key(value);
        return;
    }
    if (page == Page::Repeater) {
        if (value == 'n' && !repeater.inspection_packet()) {
            create_draft();
        } else if (value == 'M') {
            const auto draft = repeater.inspection_draft();
            if (model.session && draft) {
                mutations.open(*model.session, *draft);
            } else {
                repeater.message = "Select a draft first.";
            }
        } else if (value == 'S') {
            select_page(Page::Scripts);
        } else {
            repeater.key(value);
        }
        return;
    }
    if (value >= '1' && value <= '4') {
        model.select_packet_view(static_cast<TuiPacketView>(value - '1'));
        return;
    }
    if (value == 'W' || value == 'x') {
        begin_filter(value);
        return;
    }
    if (!model.packet_list_visible()) {
        if (value == 'r') {
            model.remove_selected_type();
        } else if (value == 'c') {
            model.clear_packet_types();
        } else if (value == '\r' || value == '\n') {
            model.open_watched_type();
        }
        return;
    }
    if (model.packet_view == TuiPacketView::Watchlist) {
        if (value == TERMINAL_KEY_FILTERS || value == '/' || value == 'f' || value == 'd' || value == 'o' || value == 'z' || value == 'a') {
            return;
        }
    }
    switch (value) {
        case 'w':
            model.watch_selected_type();
            break;
        case TERMINAL_KEY_FILTERS:
            model.filters_visible = !model.filters_visible;
            model.detail_offset = 0;
            break;
        case ' ':
            model.toggle_pause();
            break;
        case 'd':
            model.cycle_direction();
            break;
        case 'o':
            model.cycle_origin();
            break;
        case 'a':
            model.clear_filters();
            break;
        case 'h':
            model.hide_selected_type();
            break;
        case 'b':
            model.toggle_bookmark();
            break;
        case 'B':
            model.toggle_bookmarks();
            break;
        case 'n':
            create_draft();
            break;
        case 'S':
            select_page(Page::Scripts);
            break;
        case 'E':
            select_page(Page::Entities);
            break;
        case 'F':
            select_page(Page::Server);
            break;
        case 'f':
        case '/':
        case 'z':
            begin_filter(value);
            break;
        default:
            break;
    }
}

bool TuiWorkspace::editing_script() const {
    return page == Page::Scripts && scripts.input_active();
}

bool TuiWorkspace::key(unsigned char value) {
    list_viewports.cancel_drag();
    inspector.cancel_drag();
    entities.cancel_byte_drag();
    fingerprint.cancel_byte_drag();
    mutations.cancel_byte_drag();
    campaigns.cancel_byte_drag();
    if (pane_drag) {
        cancel_drag();
        if (value == TERMINAL_KEY_ESCAPE) {
            return false;
        }
    }
    file_click.reset();
    view_dirty = true;
    if (value == TERMINAL_KEY_QUIT) {
        return true;
    }
    if (context_menu.visible()) {
        if (!context_matches(active_view(render_rows, render_columns))) {
            context_menu.close();
            menu_binding.reset();
        } else {
            context_menu.key(value);
            if (!context_menu.visible()) {
                menu_binding.reset();
            }
        }
        return false;
    }
    if (value == TERMINAL_KEY_ACTIONS && !context_actions(displayed).empty()) {
        const auto selected = displayed.primary.selected.value_or(areas.primary.first_row);
        const auto row = selected >= areas.primary.first_row && selected - areas.primary.first_row < areas.primary.visible_rows
            ? selected - areas.primary.first_row : 0;
        open_context_menu(areas.primary.box.x_min + 2, areas.primary.box.y_min + static_cast<int>(row));
        return false;
    }
    if (toolbar_focused && displayed.action_toolbar) {
        if (value == '\t') {
            action_bar.focus_next();
            return false;
        }
        toolbar_focused = false;
        if (value == TERMINAL_KEY_ESCAPE) {
            navigation_controls->TakeFocus();
            return false;
        }
        if (value == '\r' || value == '\n') {
            action_bar.activate_focused();
            return false;
        }
    }
    if (value == TERMINAL_KEY_ESCAPE) {
        back();
        return false;
    }
    notice.clear();
    if (value == 'u' && page == Page::Repeater && !inspector.visible && repeater.inspection_field()) {
        open_inspector();
        return false;
    }
    if (input_active()) {
        edit_active_input(value);
        return false;
    }
    if (value == TERMINAL_KEY_LAYOUT && (!mutations.visible || byte_inspector_visible())) {
        help = false;
        layout_controls = !layout_controls;
        return false;
    }
    if (layout_controls && !help) {
        if (value == 'q') {
            return true;
        }
        if (value == 'r') {
            preferences.panes.erase(layout_key(displayed.byte_inspector));
            notice = "Default proportions restored for this view.";
            save_preferences();
        } else if (value == 'c') {
            preferences.packet_colors = !preferences.packet_colors;
            notice = packet_colors_enabled() ? "Packet-family colors enabled." : "Packet-family colors disabled (preference or NO_COLOR).";
            save_preferences();
        } else if (value == '?') {
            show_help(true);
        }
        return false;
    }
    if (help) {
        if (value == '?' || value == 'q') {
            show_help(false);
        } else if ((value >= '1' && value <= '3') || value == '\t') {
            help_section = value == '\t' ? (help_section + 1) % 3 : value - '1';
            info_offset = 0;
        } else if (value == 'j' || value == ']') {
            navigate(5);
        } else if (value == 'k' || value == '[') {
            navigate(-5);
        }
        return false;
    }
    if (value == '{' || value == '}') {
        scroll_details(value == '{' ? -5 : 5);
        return false;
    }
    if (value == 'q') {
        return true;
    }
    if (value == '?') {
        show_help(!help);
        return false;
    }
    if (value == '\t' && page != Page::Server && page != Page::Campaigns && page != Page::Logs) {
        list_viewports.clear();
        model.next_session();
        inspector.close();
        mutations.close();
        refresh();
        return false;
    }
    if (help || page == Page::Status) {
        if (value == 'j' || value == ']') {
            navigate(5);
        } else if (value == 'k' || value == '[') {
            navigate(-5);
        } else if (page == Page::Status && (value == 'd' || value == '1' || value == '2')) {
            status_diagnostics = value == 'd' ? !status_diagnostics : value == '2';
            info_offset = 0;
        } else if (value == 'i' && page == Page::Status) {
            select_page(Page::Packets);
        }
        return false;
    }
    if (mutations.visible) {
        mutations.key(value);
        return false;
    }
    if (inspector.visible) {
        if (value == 'u') {
            close_inspector();
        } else {
            inspector.key(value);
        }
        return false;
    }
    if ((value == '\r' || value == '\n') && page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog) {
        open_inspector();
        return false;
    }
    if (value == 'e' && (page == Page::Repeater || page == Page::Intercept) && !inspector.visible) {
        open_inspector();
        if (inspector.visible) {
            inspector.key('e');
        }
        return false;
    }
    if (value == 'u' && (page == Page::Packets || page == Page::Repeater || page == Page::Intercept)) {
        open_inspector();
        return false;
    }
    if (page == Page::Scripts) {
        if (value == 'y') {
            const auto contents = scripts.copy_selection();
            if (!contents.empty() && contents.size() <= MAXIMUM_CLIPBOARD_BYTES) {
                clipboard_request = clipboard_sequence(contents);
                notice = "Script copied to terminal clipboard.";
            }
        } else {
            scripts.key(value);
        }
        return false;
    }
    if (page == Page::Server) {
        if (value == 'y') {
            const auto contents = fingerprint.copy_selection();
            if (!contents.empty() && contents.size() <= MAXIMUM_CLIPBOARD_BYTES) {
                clipboard_request = clipboard_sequence(contents);
                notice = "Evidence details copied to terminal clipboard.";
            } else if (!contents.empty()) {
                notice = "Selection exceeds clipboard limit. Expand the group and copy individual values.";
            }
        } else {
            fingerprint.key(value);
        }
        return false;
    }
    if (page == Page::Campaigns) {
        if (value == 'y' && !campaigns.inspecting_bytes()) {
            const auto contents = campaigns.copy_selection();
            if (!contents.empty() && contents.size() <= MAXIMUM_CLIPBOARD_BYTES) {
                clipboard_request = clipboard_sequence(contents);
                notice = "Investigation details copied to terminal clipboard.";
            } else if (!contents.empty()) {
                notice = "Details exceed the clipboard limit. Copy an individual case or packet.";
            }
        } else {
            campaigns.key(value);
        }
        return false;
    }
    if (page == Page::Entities) {
        if (value == 'n') {
            create_draft();
        } else {
            entities.key(value);
        }
        return false;
    }
    if (!handle_navigation_key(value)) {
        handle_page_key(value);
    }
    return false;
}

TuiPage TuiWorkspace::render_info(size_t, size_t) {
    TuiPage page_view;
    page_view.title = help ? "Help | current workspace" : "Status | application and selected connection";
    page_view.primary.title = help ? (help_section == 0 ? "Essentials" : help_section == 1 ? "Workflow" : "Reference") : status_diagnostics ? "Technical details" : "Operational summary";
    page_view.investigation = !help;
    page_view.primary.lines = help ? help_lines() : vector<string>{"Application and listener"};
    if (!help) {
        const auto extra = status ? status() : vector<string>{"Listener state unavailable", "Capture: off"};
        for (const auto& line : extra) {
            const bool diagnostic = line.starts_with("JavaScript sources:") || line.starts_with("Records:") || line.starts_with("Payload:") ||
                line.starts_with("Packet IDs:") || line.starts_with("Byte/record counters") || line.starts_with("File:") ||
                line.starts_with("Output queue:") || line == "Output events dropped: 0 | sink failures: 0";
            if (!diagnostic || status_diagnostics) {
                page_view.primary.lines.push_back(line);
            }
        }
        page_view.primary.lines.push_back("Minecraft sessions: " + to_string(model.sessions.size()) + " active");
        page_view.primary.lines.push_back("");
        const auto selected = status_diagnostics ? model.status_lines() : model.operational_status();
        page_view.primary.lines.insert(page_view.primary.lines.end(), selected.begin(), selected.end());
        for (const auto& line : page_view.primary.lines) {
            const auto separator = line.find(": ");
            vector<TuiStyledRange> styles;
            if (separator != string::npos) {
                styles.push_back({0, separator, TuiTone::Muted});
            }
            if (line.starts_with("Capture: FAILED") || line.starts_with("Proxy error:")) {
                styles = {{0, line.size(), TuiTone::Error}};
            }
            page_view.primary.styles.push_back(std::move(styles));
        }
    }
    page_view.primary.offset = info_offset;
    page_view.shortcuts = {"Up/Down scroll | PgUp/PgDn page | Tab connection | Esc packets"};
    page_view.actions = {{"? Help", '?'}};
    if (!help) {
        page_view.sections = {{"1 Summary", '1', true, !status_diagnostics}, {"2 Details", '2', true, status_diagnostics}};
        page_view.actions.push_back({status_diagnostics ? "d Summary" : "d Diagnostics", 'd'});
        page_view.actions.push_back({"i Packets", 'i'});
    }
    if (help) {
        page_view.shortcuts = {"Arrows / wheel scroll | Tab help section | Esc returns to workspace"};
        page_view.sections = {{"1 Essentials", '1', true, help_section == 0}, {"2 Workflow", '2', true, help_section == 1},
            {"3 Reference", '3', true, help_section == 2}};
        page_view.actions.front().label = "? Close help";
        if (!mutations.visible || byte_inspector_visible()) {
            page_view.actions.push_back({"Ctrl+L Layout", TERMINAL_KEY_LAYOUT});
        }

    }
    return page_view;
}

TuiPage TuiWorkspace::active_view(size_t rows, size_t columns) {
    TuiPage result;
    const auto found_byte_pane = preferences.panes.find(string(tui_layout_key(TuiLayoutView::Bytes)));
    const auto byte_pane = found_byte_pane == preferences.panes.end() ? TuiPaneSize{} : found_byte_pane->second;
    if (help || page == Page::Status) {
        result = render_info(rows, columns);
    } else if (mutations.visible) {
        result = mutations.render(rows, columns, byte_pane, true);
    } else if (inspector.visible) {
        result = inspector.render(rows, columns, byte_pane, true);
    } else {
        switch (page) {
            case Page::Packets:
                if (model.packet_view == TuiPacketView::Catalog) {
                    result = catalog.render(columns, rows, model.connection_status());
                    result.sections = model.packet_sections();
                } else {
                    result = model.render(columns, rows);
                }
                break;
            case Page::Repeater:
                result = repeater.render(rows, columns, model.connection_status());
                if (!repeater.inspection_packet() && model.session && model.packet_list_visible() && !model.history.entries.empty()) {
                    result.actions.insert(result.actions.begin(), {"n Draft selected packet", 'n'});
                }
                break;
            case Page::Intercept:
                result = intercept.render(rows, columns);
                break;
            case Page::Scripts:
                result = scripts.render(rows, columns);
                break;
            case Page::Entities: {
                const size_t connection_rows = entities.inspecting_bytes() ? model.connection_status().size() : 0;
                const size_t entity_rows = rows > connection_rows ? rows - connection_rows : 1;
                result = entities.render(entity_rows, columns, byte_pane, true);
                break;
            }
            case Page::Server:
                result = fingerprint.render(rows, columns, byte_pane, true);
                break;
            case Page::Campaigns:
                result = campaigns.render(rows, columns, byte_pane, true);
                break;
            case Page::Logs:
                result = log_view.render(rows, logs, columns);
                break;
            case Page::Status:
                break;
        }
        if ((page == Page::Scripts && model.session) || page == Page::Intercept || page == Page::Entities) {
            const auto connection = model.connection_status();
            result.status.insert(result.status.begin(), connection.begin(), connection.end());
            if (!result.status_tones.empty()) {
                result.status_tones.insert(result.status_tones.begin(), connection.size(), TuiTone::Muted);
            }
        }
    }
    if (filter_kind) {
        string label = "Packet ID";
        if (filter_kind == 'L') {
            label = "Log search";
        } else if (filter_kind == 'C') {
            label = "Catalog search";
        } else if (filter_kind == 'p') {
            label = "Catalog protocol";
        } else if (filter_kind == '/') {
            label = "Name contains";
        } else if (filter_kind == 'z') {
            label = "Bytes min:max";
        } else if (filter_kind == 'x') {
            label = "Hide Play IDs";
        } else if (filter_kind == 'W') {
            label = "Watch Play IDs";
        }
        const string prefix = label + ": ";
        const size_t available = columns > prefix.size() + 1 ? columns - prefix.size() - 1 : 0;
        result.prompt = prefix + tui_text_tail(filter_text, available) + '_';
        result.shortcuts = {"Enter apply | Ctrl+U clear | Esc cancel"};
        result.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        result.sections.clear();
    }
    const bool layout_available = !help && !input_active() && (!mutations.visible || result.byte_inspector);
    if (layout_controls && layout_available) {
        result.title += " | Layout controls";
        result.sections.clear();
        result.actions = {{"r Reset pane sizes", 'r', result.resizable && !result.secondary.title.empty()},
            {packet_colors_enabled() ? "c Packet colors: on" : "c Packet colors: off", 'c'}, {"Ctrl+L Done", TERMINAL_KEY_LAYOUT}};
        result.shortcuts = {"Drag the pane border | Release saves | Esc cancels an active drag",
            "Movement faded cyan | Entities vintage red | Inventory sage | Chat brass | World mauve",
            "Connection gray | NO_COLOR disables packet colors | Esc closes controls"};
    }
    if (!help && !notice.empty()) {
        result.message = notice;
    }
    const auto held = intercept.summary();
    if (!help && page != Page::Intercept && !held.empty()) {
        result.status.insert(result.status.begin(), held);
        if (!result.status_tones.empty()) {
            result.status_tones.insert(result.status_tones.begin(), TuiTone::Modified);
        }
    }
    if (!help && !input_active() && page != Page::Status) {
        result.actions.push_back({"? Help", '?'});
    }
    if (!context_actions(result).empty()) {
        result.actions.push_back({"Shift+F10 Actions", TERMINAL_KEY_ACTIONS});
    }
    for (auto& hint : result.shortcuts) {
        string remaining;
        size_t beginning = 0;
        while (beginning < hint.size()) {
            const auto end = hint.find(" | ", beginning);
            const auto part = hint.substr(beginning, end == string::npos ? string::npos : end - beginning);
            const bool redundant = std::ranges::any_of(result.actions, [&part](const TuiAction& action) { return action.label == part; });
            if (!redundant) {
                if (!remaining.empty()) {
                    remaining += " | ";
                }
                remaining += part;
            }
            if (end == string::npos) {
                break;
            }
            beginning = end + 3;
        }
        hint = move(remaining);
    }
    std::erase(result.shortcuts, string{});
    result.action_toolbar = true;
    if (!help && !input_active() && !result.actions.empty() &&
        (result.shortcuts.empty() || !result.shortcuts.front().starts_with("Shift+Tab"))) {
        if (result.shortcuts.empty()) {
            result.shortcuts.push_back("Shift+Tab actions");
        } else {
            result.shortcuts.front().insert(0, "Shift+Tab actions | ");
        }
    }
    if (!input_active() && tui_selectable_list(result.primary)) {
        result.primary.double_click_opens = result.primary.double_click_opens || std::ranges::any_of(result.actions, [](const TuiAction& action) {
            return action.key == '\r' && action.enabled;
        });
        if (page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog) {
            result.primary.double_click_opens = true;
        }
    }
    apply_preferences(result, columns, rows);
    return result;
}

void TuiWorkspace::build_controls() {
    constexpr array<string_view, 9> labels{
        "F1 Packets", "F2 Repeater", "F3 Intercept", "F4 Entities", "F5 Server", "F6 Scripts", "F7 Runs", "F8 Status", "F9 Logs"};
    for (size_t index = 0; index < labels.size(); ++index) {
        navigation_labels.push_back(string(labels[index]));
        auto style = tui_button_style();
        style.transform = [this, index](const ftxui::EntryState& state) {
            return tui_button_label(state, static_cast<size_t>(page) == index);
        };
        navigation_buttons.push_back(Button(string(labels[index]), [this, index] { select_page(static_cast<Page>(index)); }, style));
    }
    navigation_controls = Horizontal(navigation_buttons);
    auto controls = Vertical({navigation_controls, section_bar.component(), action_bar.component()});
    root = Renderer(controls, [this] { return screen_view(); });
}

void TuiWorkspace::scroll_details_to(size_t offset) {
    if (mutations.visible) {
        mutations.scroll_to(offset);
    } else if (inspector.visible) {
        inspector.scroll_to(offset);
    } else {
        switch (page) {
            case Page::Packets:
                if (model.packet_view == TuiPacketView::Catalog) {
                    catalog.scroll_to(offset);
                } else {
                    model.detail_offset = offset;
                }
                break;
            case Page::Repeater:
                repeater.scroll_to(offset);
                break;
            case Page::Intercept:
                intercept.scroll_to(offset);
                break;
            case Page::Entities:
                entities.scroll_to(offset);
                break;
            case Page::Server:
                fingerprint.scroll_to(offset);
                break;
            case Page::Logs:
                log_view.scroll_to(offset);
                break;
            case Page::Campaigns:
                campaigns.scroll_to(offset);
                break;
            default:
                break;
        }
    }
}

void TuiWorkspace::scroll_details(int amount) {
    file_click.reset();
    const auto& area = displayed.secondary.title.empty() ? areas.primary : areas.secondary;
    if (input_active() || area.visible_rows == 0) {
        return;
    }
    if (help || page == Page::Status) {
        info_offset = area.scroll_offset(amount);
    } else {
        scroll_details_to(area.scroll_offset(amount));
        if (page == Page::Packets) {
            model.paused = true;
        }
    }
    view_dirty = true;
}

Element TuiWorkspace::screen_view() {
    const size_t navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);
    const size_t action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
    const size_t reserved = navigation_rows + action_rows;
    const size_t content_rows = render_rows > reserved ? render_rows - reserved : 1;
    auto sections = section_bar.render(render_columns);
    auto context_actions = displayed.sections_after_status ? sections : nullptr;
    auto body = displayed.action_toolbar ? displayed : TuiPage{};
    if (displayed.action_toolbar) {
        body.shortcuts.clear();
    }
    ftxui::Elements contents{tui_button_rows(navigation_buttons, navigation_labels, render_columns), separator() | dim,
        displayed.sections_after_status ? ftxui::emptyElement() : sections,
        tui_page_body(displayed.action_toolbar ? body : displayed, render_columns, content_rows, &areas, context_actions) | flex, separator() | dim, action_bar.render(render_columns)};
    if (displayed.action_toolbar) {
        for (const auto& shortcut : displayed.shortcuts) {
            contents.push_back(ftxui::text(terminal_text(shortcut, render_columns)) | color(tui_tone_color(TuiTone::Muted)));
        }
    }
    return context_menu.render(tui_shell(vbox(contents)), render_columns, render_rows);
}

string TuiWorkspace::render(size_t columns, size_t rows, size_t top_rows) {
    drawable = false;
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        context_menu.close();
        menu_binding.reset();
        cancel_drag();
        file_click.reset();
        return "m1tmc: terminal must be at least 80 columns x 24 rows.\r\nResize the terminal, or press Ctrl+D to quit.";
    }
    columns = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);
    if (top_rows >= rows) {
        cancel_drag();
        file_click.reset();
        return "Resize the terminal to show the Workbench.";
    }
    rows -= top_rows;
    if (render_columns != columns || render_rows != rows) {
        context_menu.close();
        menu_binding.reset();
        cancel_drag();
        file_click.reset();
        view_dirty = true;
        render_columns = columns;
        render_rows = rows;
    }
    if (view_dirty) {
        const size_t navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);
        const size_t previous_action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
        const size_t reserved = navigation_rows + previous_action_rows;
        const size_t content_rows = rows > reserved ? rows - reserved : 1;
        displayed = active_view(content_rows, columns);
        action_bar.set(displayed.actions, displayed.action_toolbar);
        section_bar.set(displayed.sections);
        const size_t current_action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
        const size_t current_navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);
        if (current_action_rows != previous_action_rows || current_navigation_rows != navigation_rows) {
            const size_t current_reserved = current_navigation_rows + current_action_rows;
            displayed = active_view(rows > current_reserved ? rows - current_reserved : 1, columns);
            action_bar.set(displayed.actions, displayed.action_toolbar);
            section_bar.set(displayed.sections);
        }
        list_viewports.apply(displayed.primary, list_context());
        list_viewports.apply(displayed.secondary, list_context(true));
        view_dirty = false;
    }
    if (context_menu.visible() && !context_matches(displayed)) {
        context_menu.close();
        menu_binding.reset();
    }
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());
    list_viewports.remember(displayed.primary, areas.primary, list_context());
    list_viewports.remember(displayed.secondary, areas.secondary, list_context(true));
    if (tui_selectable_list(displayed.primary)) {
        displayed.primary.offset = areas.primary.first_row;
    }
    if (file_click &&
        (!displayed.primary.double_click_opens || file_click->row >= displayed.primary.lines.size() ||
            displayed.primary.lines[file_click->row] != file_click->filename)) {
        file_click.reset();
    }
    if (!displayed.secondary.title.empty()) {
        scroll_details_to(areas.secondary.first_row);
        displayed.secondary.offset = areas.secondary.first_row;
    } else if (help || page == Page::Status) {
        info_offset = areas.primary.first_row;
        displayed.primary.offset = info_offset;
    } else if (displayed.primary.wrap && !displayed.primary.selectable) {
        scroll_details_to(areas.primary.first_row);
        displayed.primary.offset = areas.primary.first_row;
    }
    drawable = true;
    auto frame = screen.ToString();
    if (!clipboard_request.empty()) {
        frame = std::exchange(clipboard_request, {}) + frame;
    }
    return frame;
}

std::optional<TuiTextCursor> TuiWorkspace::caret() const {
    if (context_menu.visible() || !drawable || view_dirty || !displayed.primary.caret || areas.primary.visible_rows == 0) {
        return {};
    }
    const auto& position = *displayed.primary.caret;
    if (position.row < areas.primary.first_row || position.row - areas.primary.first_row >= areas.primary.visible_rows) {
        return {};
    }
    const auto row = static_cast<size_t>(areas.primary.box.y_min) + position.row - areas.primary.first_row;
    const auto column = static_cast<size_t>(areas.primary.box.x_min) + position.column;
    if (row >= render_rows || column >= render_columns) {
        return {};
    }
    return TuiTextCursor{row, column};
}

void TuiWorkspace::click_row(const Mouse& mouse, size_t row) {
    const auto now = steady_clock::now();
    const bool file = displayed.primary.double_click_opens;
    const auto current_row = file_click ? file_click->row : *displayed.primary.selected;
    const bool open = file && file_click && file_click->released && row == file_click->row && displayed.primary.lines[row] == file_click->filename &&
        mouse.y == file_click->y && std::abs(mouse.x - file_click->x) <= 1 && now - file_click->time <= FILE_DOUBLE_CLICK_INTERVAL;
    if (open) {
        key('\r');
        return;
    }
    navigate(static_cast<int>(row) - static_cast<int>(current_row));
    if (file) {
        file_click = FileClick{now, displayed.primary.lines[row], row, mouse.x, mouse.y};
    }
}

void TuiWorkspace::mouse(string_view sequence, size_t top_rows) {
    if (!drawable) {
        return;
    }
    auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows, top_rows);
    if (!mouse) {
        cancel_drag();
        file_click.reset();
        return;
    }
    if (context_menu.visible()) {
        if (!context_matches(active_view(render_rows, render_columns))) {
            context_menu.close();
            menu_binding.reset();
        } else {
            context_menu.mouse(*mouse, sequence);
            if (!context_menu.visible()) {
                menu_binding.reset();
            }
        }
        view_dirty = true;
        return;
    }
    if (!view_dirty && mouse->button == Mouse::Right && mouse->motion == Mouse::Pressed && !mouse->shift && !mouse->meta && !mouse->control &&
        !context_actions(displayed).empty()) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);
        if (row) {
            const auto current = *displayed.primary.selected;
            if (page == Page::Repeater && repeater.select_field_row(*row)) {
                list_viewports.reveal(displayed.primary, list_context());
            } else {
                navigate(static_cast<int>(*row) - static_cast<int>(current));
            }
            open_context_menu(mouse->x, mouse->y);
            return;
        }
    }
    if (!help && displayed.byte_inspector &&
        (inspector.mouse(areas, *mouse) || (page == Page::Entities && entities.byte_mouse(areas, *mouse)) ||
            (page == Page::Server && fingerprint.byte_mouse(areas, *mouse)) ||
            (mutations.visible && mutations.byte_mouse(areas, *mouse)) || (page == Page::Campaigns && campaigns.byte_mouse(areas, *mouse)))) {
        file_click.reset();
        view_dirty = true;
        return;
    }
    if (!help && (list_viewports.mouse(displayed.primary, areas.primary, *mouse, list_context()) ||
            list_viewports.mouse(displayed.secondary, areas.secondary, *mouse, list_context(true)))) {
        file_click.reset();
        pause_following();
        view_dirty = true;
        return;
    }
    if (drag_mouse(*mouse)) {
        return;
    }
    const bool plain_click = mouse->button == Mouse::Left && mouse->motion == Mouse::Pressed && !mouse->shift && !mouse->meta && !mouse->control;
    if (file_click && mouse->motion == Mouse::Released) {
        if (mouse->button == Mouse::Left && !mouse->shift && !mouse->meta && !mouse->control && mouse->y == file_click->y &&
            std::abs(mouse->x - file_click->x) <= 1) {
            file_click->released = true;
        } else {
            file_click.reset();
        }
        return;
    }
    if (mouse->motion == Mouse::Moved && mouse->button == Mouse::Left) {
        file_click.reset();
    }
    if (plain_click && !view_dirty && !inspector.visible && displayed.primary.caret && areas.primary.box.Contain(mouse->x, mouse->y)) {
        const auto row = areas.primary.first_row + static_cast<size_t>(mouse->y - areas.primary.box.y_min);
        const auto column = displayed.primary.first_column + static_cast<size_t>(mouse->x - areas.primary.box.x_min);
        if (page == Page::Repeater) {
            view_dirty = repeater.place_document_cursor(row, column);
        } else if (page == Page::Scripts) {
            view_dirty = scripts.place_cursor(row, column);
        }
        return;
    }
    if (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown) {
        file_click.reset();
        if (mouse->motion != Mouse::Pressed || (input_active() && !tui_selectable_list(displayed.primary)) || view_dirty) {
            return;
        }
        const int amount = mouse->button == Mouse::WheelUp ? -1 : 1;
        if (tui_selectable_list(displayed.secondary) && (areas.secondary.box.Contain(mouse->x, mouse->y) || (areas.secondary.track_rows && areas.secondary.scrollbar.Contain(mouse->x, mouse->y)))) {
            list_viewports.scroll_to(displayed.secondary, areas.secondary.scroll_offset(amount), list_context(true));
            view_dirty = true;
        } else if (areas.secondary.box.Contain(mouse->x, mouse->y) && areas.secondary.visible_rows > 0) {
            scroll_details(amount);
        } else if ((areas.primary.box.Contain(mouse->x, mouse->y) || (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse->x, mouse->y))) && areas.primary.visible_rows > 0) {
            if (displayed.primary.wrap && !displayed.primary.selectable) {
                scroll_details(amount);
            } else if (tui_selectable_list(displayed.primary)) {
                list_viewports.scroll_to(displayed.primary, areas.primary.scroll_offset(amount), list_context());
                pause_following();
                view_dirty = true;
            } else {
                navigate(amount);
            }
        }
        return;
    }
    if (!help && !view_dirty && mouse->button == Mouse::Left && mouse->motion == Mouse::Pressed && !mouse->meta && !mouse->control &&
        ((inspector.visible && inspector.select_at(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (mutations.visible && mutations.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::Entities && entities.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::Server && fingerprint.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::Campaigns && campaigns.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)))) {
        view_dirty = true;
        return;
    }
    if (plain_click && !view_dirty && !input_active() && !help && page == Page::Repeater && !byte_inspector_visible()) {
        const auto row = areas.secondary.row_at(mouse->x, mouse->y);
        const auto source = row && *row < areas.secondary.source_rows.size() ? areas.secondary.source_rows[*row] : row.value_or(0);
        if (row && source < displayed.secondary.field_paths.size() && !displayed.secondary.field_paths[source].empty()) {
            const auto path = displayed.secondary.field_paths[source];
            open_inspector();
            inspector.focus_field(path);
            view_dirty = true;
            return;
        }
    }
    if (plain_click && !view_dirty && !byte_inspector_visible() && !help) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);
        if (row && ((mutations.visible && mutations.select_control_row(*row)) ||
                (!mutations.visible && ((page == Page::Repeater && repeater.select_field_row(*row)) || (page == Page::Intercept && intercept.select_rule_row(*row)))))) {
            list_viewports.reveal(displayed.primary, list_context());
            view_dirty = true;
            return;
        }
    }
    const bool pending_file_selection = file_click && displayed.primary.double_click_opens;
    if (plain_click && !input_active() && (!view_dirty || pending_file_selection) && displayed.primary.selectable && displayed.primary.selected) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);
        if (row) {
            click_row(*mouse, *row);
            return;
        }
    }
    if (mouse->motion == Mouse::Pressed) {
        file_click.reset();
    }
    if (!view_dirty) {
        root->OnEvent(Event::Mouse(sequence, *mouse));
    }
}

}
