// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiDocumentEditor.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/PacketJsonEditor.hpp"
#include "ui/components/TuiLayout.hpp"

#include <sstream>

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr size_t MAXIMUM_EDITOR_DOCUMENT_BYTES = 4 * 1024 * 1024;

}

void TuiDocumentEditor::open(const PacketDraft& draft) {
    source = draft;
    path.clear();
    text.clear();
    text_input.reset();
    original.clear();
    message.clear();
    paths.clear();
    details.clear();
    selected = 0;
    cursor = 0;
    first_column = 0;
    active = true;
    editing = false;
    whole_packet = false;

    const auto choices = packet_document_paths(source.packet, source.context);

    if (choices) {
        paths = *choices;
    }

    if (choices && paths.size() <= 1) {
        load();
    } else if (choices) {
        message = community_messages().text("tui.documenteditor.choose_a_value_to_open_in_full");
    } else {
        message = choices.error();
    }

    if (paths.empty() && !editing) {
        std::istringstream input(describe_packet_structure(decode_packet_structure(source.packet, source.context), source.packet.payload.size()));
        string line;

        while (std::getline(input, line)) {
            details.push_back(line);
        }
    }
}

void TuiDocumentEditor::load() {
    if (paths.empty()) {
        const auto document = read_packet_json(source.packet, source.context);

        if (!document) {
            message = document.error();
            return;
        }

        whole_packet = true;
        path = "packet";
        original = *document;
        text = original;
        text_input.reset();
        format = PacketDocumentFormat::Json;
        editing = true;
        cursor = 0;
        message = community_messages().text("tui.documenteditor.edit_values_keep_field_names_and_array_sizes_ctrl");
        return;
    }

    path = paths[selected];
    const auto document = read_packet_document(source.packet, source.context, path);

    if (!document) {
        message = document.error();
        return;
    }

    original = document->text;
    text = original;
    format = document->format;
    editing = true;
    cursor = 0;
    message = community_messages().text("tui.documenteditor.complete_value_loaded_ctrl_s_applies_changes_to_the");
}

void TuiDocumentEditor::cancel() {
    active = false;
    editing = false;
    whole_packet = false;
    text.clear();
    text_input.reset();
    original.clear();
    source = {};
    paths.clear();
    details.clear();
}

bool TuiDocumentEditor::matches(const PacketDraft& draft) const {
    return source.id == draft.id &&
        source.packet.identifier == draft.packet.identifier &&
        source.packet.payload == draft.packet.payload &&
        source.context.protocol_version == draft.context.protocol_version &&
        source.context.direction == draft.context.direction &&
        source.context.state == draft.context.state;
}

void TuiDocumentEditor::insert(unsigned char value) {
    text_input.insert(text, cursor, value, MAXIMUM_EDITOR_DOCUMENT_BYTES, TuiTextLines::Multiple);

    if (text_input.failed()) {
        message = text_input.error();
    }
}

void TuiDocumentEditor::paste(unsigned char value) {
    if (!active) {
        return;
    }

    if (editing) {
        insert(value);
    }
}

void TuiDocumentEditor::key(unsigned char value) {
    if (!active) {
        return;
    }

    if (value == TERMINAL_KEY_ESCAPE) {
        cancel();
        return;
    }

    if (!editing) {
        if (value == '\n' || value == '\r') {
            load();
        } else if (value == 'j' && selected + 1 < paths.size()) {
            ++selected;
        } else if (value == 'k' && selected) {
            --selected;
        }

        return;
    }

    if (value == TERMINAL_KEY_SAVE) {
        return;
    }

    if (value == TERMINAL_KEY_CLEAR) {
        text.clear();
        text_input.reset();
        cursor = 0;
        first_column = 0;
        message = community_messages().text("tui.documenteditor.buffer_cleared_draft_unchanged");
    } else if (value == TERMINAL_KEY_RELOAD) {
        text = original;
        text_input.reset();
        cursor = 0;
        first_column = 0;
        message = community_messages().text("tui.documenteditor.original_document_restored_in_the_editor_draft_unchanged");
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(text, cursor);
    } else {
        insert(value);
    }
}

bool TuiDocumentEditor::place_cursor(size_t line, size_t column) {
    if (!active || !editing) {
        return false;
    }

    cursor = tui_text_position(text, line, column);

    return true;
}

void TuiDocumentEditor::escape(string_view sequence) {
    if (!active) {
        return;
    }

    if (!editing) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            key('k');
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            key('j');
        }

        return;
    }

    if (sequence == "\x1b[5~") {
        cursor = 0;
    } else if (sequence == "\x1b[6~") {
        cursor = text.size();
    } else {
        tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);
    }
}

std::expected<vector<std::byte>, string> TuiDocumentEditor::apply() const {
    if (!active || !editing) {
        return std::unexpected(community_messages().text("tui.documenteditor.open_a_document_before_applying_edits"));
    }

    if (!text_input.ready()) {
        return std::unexpected(text_input.error());
    }

    if (text == original) {
        return source.packet.payload;
    }

    if (whole_packet) {
        return edit_packet_json(source.packet, source.context, text);
    }

    return edit_packet_document(source.packet, source.context, path, text);
}

void TuiDocumentEditor::render_editor(TuiPage& page, size_t width) const {
    const auto position = tui_editor_panel(page.primary, text, cursor, width, first_column, true);
    page.status.push_back((text == original ? community_messages().text("tui.documenteditor.bytes_unchanged_line_column", {{"text_count", to_string(text.size())}, {"position_row", to_string(position.row + 1)}, {"position_column", to_string(position.column + 1)}}) : community_messages().text("tui.documenteditor.bytes_edited_line_column", {{"text_count", to_string(text.size())}, {"position_row", to_string(position.row + 1)}, {"position_column", to_string(position.column + 1)}})));

    if (first_column) {
        page.status.back() += community_messages().text("tui.documenteditor.view_from_column", {{"first_column", to_string(first_column + 1)}});
    }
}

bool TuiDocumentEditor::select_row(size_t row) {
    if (!active || editing || row >= paths.size()) {
        return false;
    }

    selected = row;

    return true;
}

TuiPage TuiDocumentEditor::render(size_t, size_t columns) const {
    TuiPage page;
    string kind = community_messages().text("tui.documenteditor.packet_json");

    if (!whole_packet) {
        if (format == PacketDocumentFormat::Nbt) {
            kind = community_messages().text("tui.documenteditor.nbt_typed_json");
        } else if (format == PacketDocumentFormat::Json) {
            kind = community_messages().text("tui.documenteditor.json");
        } else {
            kind = community_messages().text("tui.documenteditor.json_quoted_string");
        }
    }

    string title = paths.empty() ? community_messages().text("tui.documenteditor.no_document") : community_messages().text("tui.documenteditor.choose_value");

    if (editing) {
        title = path + " | " + kind;
    }

    page.title = community_messages().text("tui.documenteditor.document_editor_draft", {{"source_id", to_string(source.id)}, {"title", title}});
    const auto packet_key = source.context.direction == PacketDirection::ClientToServer ? "tui.documenteditor.c2s_id_protocol_bytes" : "tui.documenteditor.s2c_id_protocol_bytes";
    page.status.push_back(community_messages().text(packet_key, {{"source_context", packet_name(source.packet, source.context)}, {"packet_identifier", to_string(source.packet.identifier)}, {"context_protocol_version", to_string(source.context.protocol_version)}, {"packet_payload_count", to_string(source.packet.payload.size())}}));

    page.primary.title = community_messages().text("tui.documenteditor.document_values");

    if (editing) {
        page.primary.title = community_messages().text("tui.documenteditor.local_edits", {{"kind", kind}});
        render_editor(page, columns);
        page.shortcuts = {
            community_messages().text("tui.documenteditor.click_to_position_arrows_home_end_delete_enter_newline"),
            community_messages().text("tui.documenteditor.ctrl_s_apply_ctrl_r_restore_esc_cancel_shift")
        };
        page.actions = {{community_messages().text("tui.documenteditor.ctrl_s_apply"), TERMINAL_KEY_SAVE}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    } else if (paths.empty()) {
        page.status.push_back(community_messages().text("tui.documenteditor.packet_json_requires_a_fully_decoded_layout_nbt_and"));
        page.primary.lines = details;
        page.shortcuts = {community_messages().text("tui.documenteditor.esc_returns_to_the_draft_shift_e_edits_fields")};
        page.actions = {{community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}};
    } else {
        page.primary.lines = paths;
        page.primary.wrap = false;
        page.primary.selectable = true;
        page.primary.list_key = "document.paths";
        page.primary.list_generation = source.id;
        page.primary.selected = selected;
        page.shortcuts = {community_messages().text("tui.documenteditor.arrows_or_j_k_select_a_value_enter_opens")};
        page.actions = {{community_messages().text("tui.documenteditor.enter_open"), '\r'}, {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}};
    }

    page.message = message;

    return page;
}

}
