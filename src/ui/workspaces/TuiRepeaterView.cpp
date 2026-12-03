// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiRepeater.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInjection.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::nullopt;
using std::ostringstream;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;
using std::vector;

TuiPage TuiRepeater::render(size_t rows, size_t columns, const vector<string>& connection_status) const {
    if (document.active) {
        return document.render(rows, columns);
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.title = community_messages().text("tui.repeater.repeater_local_drafts", {}, workspace.drafts.size());
    page.status = connection_status.empty() ? vector<string>{session ? community_messages().text("tui.repeater.current_connection") : community_messages().text("tui.repeater.no_connection")} : connection_status;
    page.primary.title = community_messages().text("tui.repeater.local_drafts");
    size_t id_columns = 6;

    for (const auto& draft : workspace.drafts) {
        id_columns = std::max(id_columns, to_string(draft.id).size() + 1);
    }

    page.primary.heading = tui_pad_columns(community_messages().text("tui.table.draft"), id_columns) + tui_pad_columns(community_messages().text("tui.table.state"), 11) + tui_pad_columns(community_messages().text("tui.table.direction"), 6) + tui_pad_columns(community_messages().text("tui.table.size"), 6) + community_messages().text("tui.table.packet");
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;

    for (size_t index = 0; index < workspace.drafts.size(); ++index) {
        const auto& item = workspace.drafts[index];
        const string direction = item.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        string state = community_messages().text("tui.repeater.edited");

        if (item.packet.payload == item.original_payload) {
            state = item.source_sequence == 0 ? community_messages().text("tui.repeater.template") : community_messages().text("tui.repeater.original");
        }

        const auto name = packet_name(item.packet, item.context);
        ostringstream row;
        row << std::left << std::setw(static_cast<int>(id_columns)) << item.id << tui_pad_columns(state, 11) << direction << ' ' << std::right << std::setw(5)
            << item.packet.payload.size() << "B " << name;
        page.primary.lines.push_back(row.str());
        page.primary.styles.push_back({{id_columns, tui_pad_columns(state, 11).size(), item.packet.payload != item.original_payload ? TuiTone::Overlap : TuiTone::Muted}});
        tui_highlight_packet(page.primary, index, name);

        if (selected == item.id) {
            page.primary.selected = index;
        }
    }

    page.stacked = columns < 110;
    size_t list_columns = static_cast<size_t>(ftxui::string_width(page.primary.heading)) + 4;

    for (const auto& line : page.primary.lines) {
        list_columns = std::max(list_columns, static_cast<size_t>(ftxui::string_width(line)) + 4);
    }

    page.primary_columns = std::min(columns / 2, list_columns);
    const auto* draft = selected_draft();
    bool send_available = false;

    if (draft) {
        const auto encoded = encode_injected_packet(draft->packet, draft->context, nullopt);
        send_available = send_ready && access.send && encoded.has_value();
        const bool modified = draft->packet.payload != draft->original_payload;
        const char* draft_key = "tui.repeater.draft_session_unchanged_send_unavailable";

        if (modified) {
            draft_key = send_available ? "tui.repeater.draft_session_modified_locally_ready_to_review_send" : "tui.repeater.draft_session_modified_locally_send_unavailable";
        } else if (send_available) {
            draft_key = "tui.repeater.draft_session_unchanged_ready_to_review_send";
        }

        page.status.push_back(community_messages().text(draft_key, {{"draft_id", to_string(draft->id)}, {"session_value_or", to_string(session.value_or(0))}}));
        if (!encoded) {
            page.status.push_back(community_messages().text("tui.repeater.payload", {{"encoded_error", encoded.error()}}));
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status_tones.back() = TuiTone::Error;
        }

        page.secondary = comparing ? tui_packet_comparison({draft->packet.identifier, draft->original_payload}, draft->packet, draft->context)
                                   : tui_packet_details(draft->packet, draft->context);
        if (!comparing) {
            page.secondary.title = community_messages().text("tui.repeater.selected_draft");
        }

        page.secondary.offset = detail_offset;
        ostringstream identifier;
        identifier << "0x" << std::hex << draft->packet.identifier;
        const auto source_key = draft->source_sequence == 0 ? "tui.repeater.template_source" : "tui.repeater.packet_source";
        page.status.push_back(community_messages().text(source_key, {
            {"sequence", to_string(draft->source_sequence)},
            {"direction", draft->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
            {"id", identifier.str()},
            {"protocol", to_string(draft->context.protocol_version)}
        }));
        const auto [send, tone] = describe_send(draft->id);

        if (!send.empty()) {
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status.push_back(send);
            page.status_tones.push_back(tone);
        }
    } else {
        page.primary.title = community_messages().text("tui.repeater.create_a_local_draft");
        page.primary.heading.clear();
        page.primary.lines = {
            session ? community_messages().text("tui.repeater.no_local_drafts_for_this_connection") : community_messages().text("tui.model.no_active_minecraft_connection"),
            community_messages().text("tui.repeater.choose_a_packet_or_catalog_template_in_packets")
        };
        page.primary.selectable = false;
        page.primary.compact = true;
        page.resizable = false;
    }

    page.message = message;
    page.message_tone = input_active() && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {community_messages().text("tui.repeater.edits_stay_local_arrows_select_details_esc_back", {{"details_keys", "{ }"}})};
    page.actions = {
        {community_messages().text("tui.repeater.enter_fields"), '\r'},
        {community_messages().text("tui.repeater.e_hex"), 'e'},
        {community_messages().text("tui.repeater.j_document"), 'J'},
        {community_messages().text("tui.model.u_bytes"), 'u'},
        {comparing ? community_messages().text("tui.interception.c_show_edited") : community_messages().text("tui.byteinspector.c_compare"), 'c', true, comparing},
        {community_messages().text("tui.repeater.s_send_once"), 's', send_available, false, false, true},
        {community_messages().text("tui.interception.r_reset"), 'r', draft && draft->packet.payload != draft->original_payload},
        {community_messages().text("tui.repeater.x_delete"), 'x', true, false, true},
        {community_messages().text("tui.repeater.m_packet_experiments"), 'M'}
    };

    if (!draft) {
        page.actions = {{community_messages().text("tui.repeater.v_open_packets"), 'v'}};
        page.shortcuts.clear();
    }

    if (input_mode == InputMode::FieldSelection || input_mode == InputMode::FieldEdit) {
        page.primary.title = community_messages().text("tui.packetpresentation.packet_fields");
        page.primary.heading.clear();
        page.primary.packet_labels.clear();
        page.primary.styles.clear();
        page.primary.lines.clear();
        page.primary.highlights.clear();
        page.secondary.offset = 0;
        page.primary.selected = selected_field;
        page.primary.selectable = true;
        page.primary.list_key = "fields";
        page.primary.list_generation = draft->id;

        for (const auto& field : fields.fields) {
            const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
            page.primary.lines.push_back(terminal_text(field.path, 1024) + " = " + terminal_text(field.value, 1024) + (writable ? "" : community_messages().text("tui.interception.read_only")));
            const auto value = page.primary.lines.back().find(" = ");
            page.primary.styles.push_back({
                {0, value, writable ? TuiTone::Field : TuiTone::Muted},
                {value + 3, page.primary.lines.back().size() - value - 3, writable ? TuiTone::Value : TuiTone::Muted}
            });
        }

        const auto& field = fields.fields[selected_field];
        page.secondary.lines = {community_messages().text("tui.interception.field", {{"field_path", field.path}}), community_messages().text("tui.interception.type", {{"field_type", field.type}}), community_messages().text("tui.repeater.current_value", {{"field_value", field.value}})};

        if (field.encoding) {
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " (" + number + ")");
            }

            if (packet_field_value_type(*field.encoding) == "boolean") {
                page.secondary.lines.push_back(community_messages().text("tui.interception.values_true_or_false"));
            }
        }

        const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
        page.actions = {{community_messages().text("tui.interception.enter_edit_value"), '\r', writable}, {community_messages().text("tui.model.u_bytes"), 'u'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {community_messages().text("tui.repeater.arrows_select_a_field_enter_edits_its_value_strings")};
    }

    if (input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit) {
        string label = community_messages().text("tui.repeater.hex_ctrl_u_clear");

        if (input_mode == InputMode::FieldEdit) {
            label = community_messages().text("tui.repeater.set", {{"selected_field_path", fields.fields[selected_field].path}});
        }

        const size_t available = columns > tui_character_column(label, label.size()) ? columns - tui_character_column(label, label.size()) : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.shortcuts = {community_messages().text("tui.repeater.enter_saves_locally_esc_cancels_ctrl_u_clears_enter")};
        page.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    } else if (input_mode == InputMode::SendConfirmation && draft) {
        const auto confirmation_key = draft->context.direction == PacketDirection::ClientToServer ? "tui.repeater.send_draft_to_server" : "tui.repeater.send_draft_to_client";
        page.prompt = community_messages().text(confirmation_key, {{"draft_id", to_string(draft->id)}, {"session_value_or", to_string(session.value_or(0))}});
        page.shortcuts = {community_messages().text("tui.repeater.enter_sends_once_esc_cancels")};
        page.actions = {{community_messages().text("tui.repeater.enter_send_once"), '\r', true, false, true}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    }

    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size() + !page.primary.heading.empty()), std::max(size_t{1}, panel_rows / 3)});

    return page;
}

std::pair<string, TuiTone> TuiRepeater::describe_send(uint64_t id) const {
    for (auto entry = workspace.sends.rbegin(); entry != workspace.sends.rend(); ++entry) {
        const DraftSendStatus& send = *entry;

        if (send.draft_id != id) {
            continue;
        }

        string status;
        TuiTone tone = TuiTone::Value;

        if (!send.written.has_value()) {
            status = community_messages().text("tui.repeater.queued_2");
            tone = TuiTone::Modified;
        } else if (*send.written) {
            status = community_messages().text("tui.repeater.written_to_socket");
        } else {
            status = community_messages().text("tui.repeater.failed_2", {{"send_error", send.error}});
            tone = TuiTone::Error;
        }

        return {community_messages().text("tui.repeater.last_send", {{"send_sequence", to_string(send.sequence)}, {"status", status}}), tone};
    }

    return {};
}

}
