// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketHex.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace m1tmc {

using std::array;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr unsigned char CONTEXT_COPY_PACKET = 128;
constexpr size_t MAXIMUM_CLIPBOARD_BYTES = 64 * 1024;
constexpr size_t MAXIMUM_HEX_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_NAME_FILTER_CHARACTERS = 64;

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

}

vector<TuiAction> TuiWorkspace::context_actions(const TuiPage& view) const {
    if (
        help ||
        layout_controls ||
        packet_testing.visible ||
        byte_inspector_visible() ||
        !view.prompt.empty() ||
        !tui_selectable_list(view.primary) ||
        !view.primary.selected ||
        *view.primary.selected >= view.primary.lines.size()
    ) {
        return {};
    }

    vector<TuiAction> actions;

    if (
        page == Page::Packets &&
        model.packet_list_visible() &&
        model.packet_view != TuiPacketView::Catalog &&
        !model.history.entries.empty()
    ) {
        const auto& packet = model.history.entries[model.selected];
        bool compatible = false;

        for (const auto& connection : model.sessions) {
            if (connection.number == model.session) {
                compatible = connection.ready && connection.inspecting && connection.protocol == packet.context.protocol_version &&
                             connection.state == ProtocolState::Play && packet.context.state == ProtocolState::Play;
            }
        }

        actions = {
            {community_messages().text("tui.workspace.inspect_packet"), 'u'},
            {community_messages().text("tui.workspace.send_to_repeater"), 'n', model.session.has_value()},
            {community_messages().text("tui.workspace.intercept_this_type"), 't', compatible}
        };

        for (const auto& action : view.actions) {
            if (action.key == 'b') {
                auto pin = action;
                pin.label = action.label.substr(2);
                actions.push_back(pin);
            }
        }

        actions.push_back({community_messages().text("tui.workspace.copy_packet_details"), CONTEXT_COPY_PACKET, packet.packet.payload.size() < MAXIMUM_CLIPBOARD_BYTES / 2});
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
        case Page::TestResults:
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
                item.label = community_messages().text("tui.workspace.review_interception_target");
            }

            actions.push_back(std::move(item));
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

    if (
        page == Page::Packets &&
        model.packet_list_visible() &&
        model.packet_view != TuiPacketView::Catalog &&
        !model.history.entries.empty()
    ) {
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

    if (
        current.page != previous.page ||
        current.session != previous.session ||
        current.title != previous.title ||
        current.row != previous.row ||
        current.selected != previous.selected ||
        current.connection.has_value() != previous.connection.has_value() ||
        current.packet.has_value() != previous.packet.has_value()
    ) {
        return false;
    }

    if (current.connection) {
        const auto& first = *current.connection;
        const auto& second = *previous.connection;

        if (
            first.identity != second.identity ||
            first.protocol != second.protocol ||
            first.protocol_generation != second.protocol_generation ||
            first.state != second.state ||
            first.compression_threshold != second.compression_threshold ||
            first.ready != second.ready ||
            first.inspecting != second.inspecting ||
            first.encrypted != second.encrypted
        ) {
            return false;
        }
    }

    if (current.packet) {
        const auto& first = *current.packet;
        const auto& second = *previous.packet;
        return first.sequence == second.sequence &&
            first.packet.identifier == second.packet.identifier &&
            first.packet.payload == second.packet.payload &&
            first.context.protocol_version == second.context.protocol_version &&
            first.context.state == second.context.state &&
            first.context.direction == second.context.direction;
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
        notice = community_messages().text("tui.workspace.item_changed_actions_closed_select_the_current_item_again");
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
        notice = community_messages().text("tui.workspace.packet_details_exceed_the_64_kib_clipboard_limit");
        return;
    }

    const auto row = model.render(render_columns, render_rows).primary.lines[model.selected];
    const string text = community_messages().text("tui.workspace.protocol_payload_hex", {{"row", row}, {"context_protocol_version", to_string(packet.context.protocol_version)}, {"packet_payload", encode_packet_hex(packet.packet.payload)}});

    if (text.size() > MAXIMUM_CLIPBOARD_BYTES) {
        notice = community_messages().text("tui.workspace.packet_details_exceed_the_64_kib_clipboard_limit");
        return;
    }

    clipboard_request = clipboard_sequence(text);
    notice = community_messages().text("tui.workspace.clipboard_request_sent_osc_52_terminal_support_required");
    view_dirty = true;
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
            catalog.message = community_messages().text("tui.workspace.catalog_edit_cancelled");
        }

        filter_kind = 0;
        filter_text.clear();
        text_input.reset();
        model.message = community_messages().text("tui.workspace.filter_edit_cancelled");
        return;
    }

    if (inspector.input_active()) {
        inspector.cancel_input();
        return;
    }

    if (packet_testing.visible && packet_testing.input_active()) {
        packet_testing.key(TERMINAL_KEY_ESCAPE);
        return;
    }

    if (page == Page::Repeater && !inspector.visible && repeater.input_active()) {
        repeater.cancel_input();
        repeater.message = community_messages().text("tui.workspace.edit_cancelled_draft_unchanged");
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

    if (page == Page::TestResults && test_results.input_active()) {
        test_results.cancel_input();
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

    if (packet_testing.visible) {
        packet_testing.key(TERMINAL_KEY_ESCAPE);
        return;
    }

    if (page == Page::TestResults && test_results.inspecting_bytes()) {
        test_results.key(TERMINAL_KEY_ESCAPE);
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

    if (
        (page == Page::Entities && entities.go_back()) ||
        (page == Page::Server && fingerprint.go_back()) ||
        (page == Page::TestResults && test_results.go_back())
    ) {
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

    if (packet_testing.visible) {
        packet_testing.navigate(offset);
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
        case Page::TestResults:
            test_results.navigate(offset);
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

    if (displayed.action_toolbar && (help || (!input_active() && !packet_testing.visible))) {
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

    constexpr array<string_view, 9> function_keys{
        "\x1bOP",
        "\x1bOQ",
        "\x1bOR",
        "\x1bOS",
        "\x1b[15~",
        "\x1b[17~",
        "\x1b[18~",
        "\x1b[19~",
        "\x1b[20~"
    };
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

    if (packet_testing.visible) {
        packet_testing.escape(sequence);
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
        case Page::TestResults:
            test_results.escape(sequence);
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

    if (packet_testing.visible) {
        packet_testing.paste(value);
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
        case Page::TestResults:
            test_results.paste(value);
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

void TuiWorkspace::edit_active_input(unsigned char value) {
    if (filter_kind) {
        edit_filter(value);
    } else if (packet_testing.visible) {
        packet_testing.key(value);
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
            case Page::TestResults:
                test_results.key(value);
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
                notice = community_messages().text("tui.workspace.message_copied_to_terminal_clipboard");
            }
        } else if (value == 'g') {
            select_page(Page::Packets);
        }

        return;
    }

    if (
        page == Page::Packets &&
        model.packet_view == TuiPacketView::Catalog &&
        value != '1' &&
        value != '2' &&
        value != '3' &&
        value != '4'
    ) {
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
                packet_testing.open(*model.session, *draft);
            } else {
                repeater.message = community_messages().text("tui.workspace.select_a_draft_first");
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
        if (
            value == TERMINAL_KEY_FILTERS ||
            value == '/' ||
            value == 'f' ||
            value == 'd' ||
            value == 'o' ||
            value == 'z' ||
            value == 'a'
        ) {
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

bool TuiWorkspace::key(unsigned char value) {
    const bool was_dragging = pane_drag.has_value();
    cancel_drag();

    if (was_dragging && value == TERMINAL_KEY_ESCAPE) {
        return false;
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
                             ? selected - areas.primary.first_row
                             : 0;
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

    if (
        value == 'u' &&
        page == Page::Repeater &&
        !inspector.visible &&
        repeater.inspection_field()
    ) {
        open_inspector();
        return false;
    }

    if (input_active()) {
        edit_active_input(value);
        return false;
    }

    if (value == TERMINAL_KEY_LAYOUT && (!packet_testing.visible || byte_inspector_visible())) {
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
            notice = community_messages().text("tui.workspace.default_proportions_restored_for_this_view");
            save_preferences();
        } else if (value == 'c') {
            preferences.packet_colors = !preferences.packet_colors;
            notice = packet_colors_enabled() ? community_messages().text("tui.workspace.packet_family_colors_enabled") : community_messages().text("tui.workspace.packet_family_colors_disabled_preference_or_no_color");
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

    if (
        value == '\t' &&
        page != Page::Server &&
        page != Page::TestResults &&
        page != Page::Logs
    ) {
        list_viewports.clear();
        model.next_session();
        inspector.close();
        packet_testing.close();
        refresh();
        return false;
    }

    if (page == Page::Status) {
        if (value == 'j' || value == ']') {
            navigate(5);
        } else if (value == 'k' || value == '[') {
            navigate(-5);
        } else if (value == 'd' || value == '1' || value == '2') {
            status_diagnostics = value == 'd' ? !status_diagnostics : value == '2';
            info_offset = 0;
        } else if (value == 'i') {
            select_page(Page::Packets);
        }

        return false;
    }

    if (packet_testing.visible) {
        packet_testing.key(value);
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

    if (
        (value == '\r' || value == '\n') &&
        page == Page::Packets &&
        model.packet_list_visible() &&
        model.packet_view != TuiPacketView::Catalog
    ) {
        open_inspector();
        return false;
    }

    if (value == 'e' && (page == Page::Repeater || page == Page::Intercept)) {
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
                notice = community_messages().text("tui.workspace.script_copied_to_terminal_clipboard");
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
                notice = community_messages().text("tui.workspace.evidence_details_copied_to_terminal_clipboard");
            } else if (!contents.empty()) {
                notice = community_messages().text("tui.workspace.selection_exceeds_clipboard_limit_expand_the_group_and_copy");
            }
        } else {
            fingerprint.key(value);
        }

        return false;
    }

    if (page == Page::TestResults) {
        if (value == 'y' && !test_results.inspecting_bytes()) {
            const auto contents = test_results.copy_selection();

            if (!contents.empty() && contents.size() <= MAXIMUM_CLIPBOARD_BYTES) {
                clipboard_request = clipboard_sequence(contents);
                notice = community_messages().text("tui.workspace.investigation_details_copied_to_terminal_clipboard");
            } else if (!contents.empty()) {
                notice = community_messages().text("tui.workspace.details_exceed_the_clipboard_limit_copy_an_individual_case");
            }
        } else {
            test_results.key(value);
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

}
