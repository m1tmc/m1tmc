// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiRepeater.hpp"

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
    page.title = "Repeater | " + to_string(workspace.drafts.size()) + " local drafts";
    page.status = connection_status.empty() ? vector<string>{session ? "Current connection" : "No connection"} : connection_status;
    page.primary.title = "Local drafts";
    size_t id_columns = 6;

    for (const auto& draft : workspace.drafts) {
        id_columns = std::max(id_columns, to_string(draft.id).size() + 1);
    }

    page.primary.heading = "DRAFT" + string(id_columns - 5, ' ') + "STATE      DIR   SIZE  PACKET";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;

    for (size_t index = 0; index < workspace.drafts.size(); ++index) {
        const auto& item = workspace.drafts[index];
        const string direction = item.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        string state = "[edited]";

        if (item.packet.payload == item.original_payload) {
            state = item.source_sequence == 0 ? "[template]" : "[original]";
        }

        const auto name = packet_name(item.packet, item.context);
        ostringstream row;
        row << std::left << std::setw(static_cast<int>(id_columns)) << item.id << std::setw(11) << state << direction << ' ' << std::right << std::setw(5)
            << item.packet.payload.size() << "B " << name;
        page.primary.lines.push_back(row.str());
        page.primary.styles.push_back({{id_columns, state.size(), state == "[edited]" ? TuiTone::Overlap : TuiTone::Muted}});
        tui_highlight_packet(page.primary, index, name);

        if (selected == item.id) {
            page.primary.selected = index;
        }
    }

    page.stacked = columns < 110;
    size_t list_columns = page.primary.heading.size() + 4;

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
        page.status.push_back("Draft #" + to_string(draft->id) + " | Session #" + to_string(session.value_or(0)) +
            (modified ? " | Modified locally" : " | Unchanged") + (send_available ? " | Ready to review send" : " | Send unavailable"));
        if (!encoded) {
            page.status.push_back("Payload: " + encoded.error());
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status_tones.back() = TuiTone::Error;
        }

        page.secondary = comparing ? tui_packet_comparison({draft->packet.identifier, draft->original_payload}, draft->packet, draft->context)
                                   : tui_packet_details(draft->packet, draft->context);
        if (!comparing) {
            page.secondary.title = "Selected draft";
        }

        page.secondary.offset = detail_offset;
        ostringstream source;
        source << (draft->source_sequence == 0 ? "Local template | review placeholders" : "Source packet #" + to_string(draft->source_sequence)) << " | "
            << (draft->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << std::hex << draft->packet.identifier
            << " | protocol " << std::dec << draft->context.protocol_version;
        page.status.push_back(source.str());
        const auto send = describe_send(draft->id);

        if (!send.empty()) {
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status.push_back(send);
            TuiTone tone = TuiTone::Value;

            if (send.find(": failed:") != string::npos) {
                tone = TuiTone::Error;
            } else if (send.find(": queued") != string::npos) {
                tone = TuiTone::Modified;
            }

            page.status_tones.push_back(tone);
        }
    } else {
        page.primary.title = "Create a local draft";
        page.primary.heading.clear();
        page.primary.lines = {
            session ? "No local drafts for this connection." : "No active Minecraft connection.",
            "Choose a packet or catalog template in Packets."
        };
        page.primary.selectable = false;
        page.primary.compact = true;
        page.resizable = false;
    }

    page.message = message;
    page.message_tone = input_active() && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {"Edits stay local | Arrows select | { } details | Esc back"};
    page.actions = {
        {"Enter Fields", '\r'},
        {"e Hex", 'e'},
        {"J Document", 'J'},
        {"u Bytes", 'u'},
        {comparing ? "c Show edited" : "c Compare", 'c', true, comparing},
        {"s Send once", 's', send_available, false, false, true},
        {"r Reset", 'r', draft && draft->packet.payload != draft->original_payload},
        {"x Delete", 'x', true, false, true},
        {"M Packet experiments", 'M'}
    };

    if (!draft) {
        page.actions = {{"v Open packets", 'v'}};
        page.shortcuts.clear();
    }

    if (input_mode == InputMode::FieldSelection || input_mode == InputMode::FieldEdit) {
        page.primary.title = "Packet fields";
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
            page.primary.lines.push_back(terminal_text(field.path, 1024) + " = " + terminal_text(field.value, 1024) + (writable ? "" : " [read-only]"));
            const auto value = page.primary.lines.back().find(" = ");
            page.primary.styles.push_back({
                {0, value, writable ? TuiTone::Field : TuiTone::Muted},
                {value + 3, page.primary.lines.back().size() - value - 3, writable ? TuiTone::Value : TuiTone::Muted}
            });
        }

        const auto& field = fields.fields[selected_field];
        page.secondary.lines = {"Field: " + field.path, "Type: " + field.type, "Current value: " + field.value};

        if (field.encoding) {
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " (" + number + ")");
            }

            if (packet_field_value_type(*field.encoding) == "boolean") {
                page.secondary.lines.push_back("Values: true or false");
            }
        }

        const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
        page.actions = {{"Enter Edit value", '\r', writable}, {"u Bytes", 'u'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {"Arrows select a field | Enter edits its value | Strings do not require quotes"};
    }

    if (input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit) {
        string label = "Hex (Ctrl+U clear): ";

        if (input_mode == InputMode::FieldEdit) {
            label = "Set " + fields.fields[selected_field].path + " = ";
        }

        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.shortcuts = {"Enter saves locally | Esc cancels | Ctrl+U clears | Enter string text without quotes"};
        page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (input_mode == InputMode::SendConfirmation && draft) {
        const string target = draft->context.direction == PacketDirection::ClientToServer ? "server" : "client";
        page.prompt = "SEND draft " + to_string(draft->id) + " to " + target + " on session #" + to_string(session.value_or(0)) + "?";
        page.shortcuts = {"Enter sends once | Esc cancels"};
        page.actions = {{"Enter Send once", '\r', true, false, true}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }

    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size() + !page.primary.heading.empty()), std::max(size_t{1}, panel_rows / 3)});

    return page;
}

string TuiRepeater::describe_send(uint64_t id) const {
    for (auto entry = workspace.sends.rbegin(); entry != workspace.sends.rend(); ++entry) {
        const DraftSendStatus& send = *entry;

        if (send.draft_id != id) {
            continue;
        }

        string status;

        if (!send.written.has_value()) {
            status = "queued";
        } else if (*send.written) {
            status = "written to socket";
        } else {
            status = "failed: " + send.error;
        }

        return "Last send #" + to_string(send.sequence) + ": " + status;
    }

    return {};
}

}
