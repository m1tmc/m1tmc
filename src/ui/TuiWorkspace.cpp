// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;
using std::vector;

TuiWorkspace::TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs)
    : context_menu([this](unsigned char value) { activate_context_action(value); }),
      sessions(std::move(sessions)),
      history(std::move(history)),
      drafts(drafts),
      status(std::move(status)),
      logs(logs),
      repeater(std::move(drafts)),
      intercept(std::move(interception)),
      scripts(std::move(scripts)),
      action_bar([this](unsigned char value) { key(value); }),
      section_bar([this](unsigned char value) { key(value); }) {
    build_controls();
}

void TuiWorkspace::set_preferences_file(std::filesystem::path file) {
    cancel_drag();
    preferences_file = std::move(file);

    const auto loaded = load_tui_preferences(preferences_file);
    preferences = loaded ? *loaded : TuiPreferences{};
    saved_preferences.reset();
    std::error_code error;

    if (loaded && std::filesystem::is_regular_file(preferences_file, error)) {
        saved_preferences = preferences;
    }

    preferences_error = loaded ? "" : loaded.error();

    if (!loaded) {
        notice = community_messages().text("tui.workspace.using_defaults", {{"preferences_error", preferences_error}});
    }

    view_dirty = true;
}

TuiPreferencesAccess TuiWorkspace::preferences_access() {
    return {
        [this] {
            return TuiPreferencesSnapshot{preferences, saved_preferences, preferences_error};
        },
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
        preferences_file
    };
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
        notice = community_messages().text("tui.workspace.using_preferences_for_this_workbench_save_failed", {{"preferences_error", preferences_error}});
    }
}

void TuiWorkspace::set_entities(EntityWorkspaceAccess access) {
    view_dirty = true;
    entities = TuiEntities(std::move(access));
}

void TuiWorkspace::set_fingerprint(FingerprintWorkspaceAccess access) {
    view_dirty = true;
    fingerprint = TuiFingerprint(std::move(access));
}

void TuiWorkspace::set_packet_testing(PacketVariationWorkspaceAccess access, std::filesystem::path directory) {
    file_click.reset();
    view_dirty = true;
    test_results = TuiTestResults(directory.empty() ? std::filesystem::path("m1tmc-campaigns") : directory.parent_path() / "campaigns");
    packet_testing = TuiPacketTesting(std::move(access), std::move(directory));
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
    model.refresh(sessions ? sessions() : vector<SessionSnapshot>{}, history, page == Page::Scripts ? scripts.session_filter() : nullptr);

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
    return inspector.visible ||
        (page == Page::Entities && entities.inspecting_bytes()) ||
        (page == Page::Server && fingerprint.inspecting_bytes()) ||
        (packet_testing.visible && packet_testing.inspecting_bytes()) ||
        (page == Page::TestResults && test_results.inspecting_bytes());
}

bool TuiWorkspace::input_active() const {
    if (inspector.visible) {
        return inspector.input_active();
    }

    if (filter_kind || packet_testing.input_active()) {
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
        case Page::TestResults:
            return test_results.input_active();
        default:
            return false;
    }
}

void TuiWorkspace::open_scripts() {
    select_page(Page::Scripts);
}

bool TuiWorkspace::can_quit() {
    if (!scripts.modified()) {
        return true;
    }

    if (!input_active()) {
        open_scripts();
    }

    notice = community_messages().text("tui.scripts.save_or_discard_unsaved_edits_first");
    view_dirty = true;
    return false;
}

void TuiWorkspace::suspend() {
    context_menu.close();
    menu_binding.reset();
    cancel_drag();
    file_click.reset();
    toolbar_focused = false;
    drawable = false;
    rendered_frame.clear();
    view_dirty = true;
}

void TuiWorkspace::reset_connection() {
    suspend();
    filter_kind = 0;
    filter_text.clear();
    text_input.reset();

    inspector.close();
    packet_testing.close();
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
        notice = community_messages().text("tui.workspace.finish_the_edit_or_press_esc_before_switching_workspaces");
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

    if (next == Page::TestResults && page != next) {
        test_results.open();
    }

    inspector.close();
    packet_testing.close();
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

    if (next != Page::TestResults) {
        test_results.close();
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

void TuiWorkspace::create_draft() {
    if (!model.session) {
        model.message = community_messages().text("tui.workspace.select_a_packet_in_an_active_connection");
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
        model.message = community_messages().text("tui.workspace.no_packet_selected_clear_the_filters_or_wait_for");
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
        catalog.message = community_messages().text("tui.workspace.select_a_play_type_matching_the_active_connection_protocol");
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
        catalog.message = community_messages().text("tui.workspace.no_retained_example_of_this_type_wait_for_matching");
        return;
    }

    repeater.create(*source);

    if (!repeater.visible) {
        catalog.message = repeater.message;
        return;
    }

    select_page(Page::Repeater);

    if (from_template) {
        repeater.message = community_messages().text("tui.workspace.created_local_template_review_its_defaults_before_sending");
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
        inspector.open(*model.session, packet, community_messages().text("tui.workspace.sequence", {{"packet_sequence", to_string(packet.sequence)}}));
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

bool TuiWorkspace::editing_script() const {
    return page == Page::Scripts && scripts.input_active();
}

void TuiWorkspace::scroll_details_to(size_t offset) {
    if (packet_testing.visible) {
        packet_testing.scroll_to(offset);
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
            case Page::TestResults:
                test_results.scroll_to(offset);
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

}
