// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiFieldInput.hpp"

#include "ui/localization/Localization.hpp"

#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"

namespace m1tmc {

using std::string;

std::expected<string, string> tui_field_input(const MinecraftPacket& packet, const PacketContext& context, const PacketFieldRange& field) {
    if (!field.encoding || packet_field_value_type(*field.encoding).empty()) {
        return std::unexpected(community_messages().text("tui.fieldinput.this_structural_or_opaque_field_has_no_supported_encoder"));
    }

    string input = field.value;

    if (field.encoding->kind == "string" || field.encoding->kind == "nbt_string") {
        const auto text = read_packet_document(packet, context, field.path);

        if (!text) {
            return std::unexpected(text.error());
        }

        const auto decoded = nlohmann::json::parse(text->text, nullptr, false);

        if (text->format == PacketDocumentFormat::Json) {
            input = text->text;
        } else if (decoded.is_string()) {
            input = decoded.get<string>();
        } else {
            return std::unexpected(community_messages().text("tui.fieldinput.this_string_requires_a_typed_document_editor_or_raw"));
        }
    } else {
        for (const auto& [number, label] : field.encoding->choices) {
            if (field.value == label + " (" + number + ")") {
                input = label;
            }
        }
    }

    return input;
}

string tui_field_expression(const PacketFieldRange& field, std::string_view input) {
    const bool text = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");
    const auto value = text ? nlohmann::json(input).dump() : string(input);

    return field.path + "=" + value;
}

}
