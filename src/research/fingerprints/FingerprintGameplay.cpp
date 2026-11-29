// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintContext.hpp"

#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_COMPONENT_DEPTH = 32;
constexpr StructuredDecodeLimits GAMEPLAY_PACKET_LIMITS{
    .nodes = 8192,
    .depth = 32,
    .entries = 512,
    .packet_bytes = 65536
};

bool component_text(const json& tag, string& text, size_t maximum, size_t depth = 0) {
    if (depth > MAXIMUM_COMPONENT_DEPTH || !tag.is_object() || !tag.contains("type") || !tag.contains("value")) {
        return false;
    }

    const auto& value = tag.at("value");

    if (tag.at("type") == "string") {
        if (!value.is_string()) {
            return false;
        }

        const auto literal = value.get<string>();

        if (literal.size() > maximum - text.size()) {
            return false;
        }

        text += literal;
    } else if (tag.at("type") == "list") {
        if (!value.is_array()) {
            return false;
        }

        for (const auto& child : value) {
            if (!component_text(child, text, maximum, depth + 1)) {
                return false;
            }
        }
    } else if (tag.at("type") == "compound") {
        if (!value.is_array()) {
            return false;
        }

        for (const string_view name : {"text", "translate", "extra"}) {
            for (const auto& child : value) {
                if (
                    !child.is_object() ||
                    !child.contains("name") ||
                    !child.at("name").is_string() ||
                    child.at("name").get_ref<const string&>() != name
                ) {
                    continue;
                }

                if (name == "translate") {
                    constexpr string_view prefix = "[translate:";

                    if (prefix.size() > maximum - text.size()) {
                        return false;
                    }

                    text += prefix;

                    if (!component_text(child, text, maximum, depth + 1) || text.size() == maximum) {
                        return false;
                    }

                    text += ']';
                } else if (!component_text(child, text, maximum, depth + 1)) {
                    return false;
                }
            }
        }
    }

    return true;
}

bool json_component_text(const json& component, string& text, size_t maximum, size_t depth = 0) {
    if (depth > MAXIMUM_COMPONENT_DEPTH) {
        return false;
    }

    if (component.is_string()) {
        const auto& literal = component.get_ref<const string&>();

        if (literal.size() > maximum - text.size()) {
            return false;
        }

        text += literal;

        return true;
    }

    if (component.is_array()) {
        for (const auto& child : component) {
            if (!json_component_text(child, text, maximum, depth + 1)) {
                return false;
            }
        }

        return true;
    }

    if (!component.is_object()) {
        return false;
    }

    for (const string_view name : {"text", "translate", "extra"}) {
        if (!component.contains(name)) {
            continue;
        }

        if (name == "translate") {
            constexpr string_view prefix = "[translate:";

            if (!component.at(name).is_string() || prefix.size() > maximum - text.size()) {
                return false;
            }

            text += prefix;

            if (!json_component_text(component.at(name), text, maximum, depth + 1) || text.size() == maximum) {
                return false;
            }

            text += ']';
        } else if (!json_component_text(component.at(name), text, maximum, depth + 1)) {
            return false;
        }
    }

    return true;
}

}

expected<string, StructuredDecodeStatus> fingerprint_gameplay_value(const MinecraftPacket& packet, const PacketContext& context, FingerprintSignal signal, size_t maximum) {
    if ((signal != FingerprintSignal::SystemMessage && signal != FingerprintSignal::MenuTitle) || !supports_play_context(context)) {
        return unexpected(StructuredDecodeStatus::Unknown);
    }

    const bool legacy_chat = signal == FingerprintSignal::SystemMessage && is_play_packet(packet.identifier, "chat", context);
    const bool menu_title = signal == FingerprintSignal::MenuTitle;
    string_view name = "system_chat";
    string_view field = "content";

    if (menu_title) {
        name = "open_window";
        field = "windowTitle";
    } else if (legacy_chat) {
        name = "chat";
        field = "message";
    }

    if (context.direction != PacketDirection::ServerToClient || !is_play_packet(packet.identifier, name, context)) {
        return unexpected(StructuredDecodeStatus::Unknown);
    }

    const auto layout = decode_packet_structure(packet, context, GAMEPLAY_PACKET_LIMITS);

    if (layout.status != StructuredDecodeStatus::Complete) {
        return unexpected(layout.status);
    }

    if (legacy_chat) {
        const auto position = std::ranges::find(layout.fields, "position", &PacketField::name);

        if (position == layout.fields.end() || position->integer != 1) {
            return unexpected(StructuredDecodeStatus::Unknown);
        }
    }

    const auto document = read_packet_document(packet, context, field);

    if (!document) {
        return unexpected(StructuredDecodeStatus::Malformed);
    }

    auto component = json::parse(document->text, nullptr, false);

    if (document->format == PacketDocumentFormat::String && component.is_string()) {
        auto decoded = json::parse(component.get_ref<const string&>(), nullptr, false);
        const auto provided_title = std::ranges::find(layout.fields, "useProvidedTitle", &PacketField::name);

        if (!decoded.is_discarded() || provided_title == layout.fields.end()) {
            component = move(decoded);
        }
    }

    string result;
    const bool extracted = document->format == PacketDocumentFormat::Nbt ? component_text(component, result, maximum) : json_component_text(component, result, maximum);

    if (component.is_discarded() || !extracted || result.empty()) {
        return unexpected(StructuredDecodeStatus::Partial);
    }

    return result;
}

}
