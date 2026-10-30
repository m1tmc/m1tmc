// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintContext.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_COMPONENT_DEPTH = 32;
constexpr size_t MAXIMUM_COMPLETION_CHARACTERS = 512;
constexpr StructuredDecodeLimits COMPLETION_PACKET_LIMITS{.nodes = 128, .depth = 16, .entries = 16, .packet_bytes = COMPLETION_REQUEST_BYTES};
constexpr StructuredDecodeLimits GAMEPLAY_PACKET_LIMITS{.nodes = 8192, .depth = 32, .entries = 512, .packet_bytes = 65536};

constexpr size_t INVALID_UTF16_OFFSET = std::numeric_limits<size_t>::max();

optional<size_t> utf8_continuation_count(unsigned char lead) {
    if (lead < 0x80) {
        return 0;
    }
    if (lead >= 0xc2 && lead <= 0xdf) {
        return 1;
    }
    if (lead >= 0xe0 && lead <= 0xef) {
        return 2;
    }
    if (lead >= 0xf0 && lead <= 0xf4) {
        return 3;
    }
    return nullopt;
}

optional<vector<size_t>> utf16_offsets(string_view text) {
    vector<size_t> offsets{0};
    for (size_t index = 0; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index++]);
        const auto extra = utf8_continuation_count(lead);
        if (!extra || *extra > text.size() - index) {
            return nullopt;
        }
        unsigned codepoint = lead;
        if (*extra > 0) {
            codepoint = lead & (0x7f >> *extra);
        }
        for (size_t part = 0; part < *extra; ++part) {
            const auto next = static_cast<unsigned char>(text[index++]);
            if ((next & 0xc0) != 0x80) {
                return nullopt;
            }
            codepoint = (codepoint << 6) | (next & 63);
        }
        const bool overlong = (*extra == 1 && codepoint < 128) || (*extra == 2 && codepoint < 2048) || (*extra == 3 && codepoint < 65536);
        const bool surrogate = codepoint >= 0xd800 && codepoint <= 0xdfff;
        if (overlong || surrogate || codepoint > 0x10ffff) {
            return nullopt;
        }
        if (codepoint > 65535) {
            offsets.push_back(INVALID_UTF16_OFFSET);
        }
        offsets.push_back(index);
    }
    return offsets;
}

bool is_command_space(unsigned char value) {
    return value <= 32 || value == 127;
}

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
                if (!child.is_object() || !child.contains("name") || !child.at("name").is_string() ||
                    child.at("name").get_ref<const string&>() != name) {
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

bool matching_provenance(const FingerprintRequest& request, const FingerprintSource& response) {
    const auto& source = request.source;
    if (source.session == 0 || source.session != response.session || source.packet_id != request.sample.identifier) {
        return false;
    }
    if (!source.play_sequence || *source.play_sequence == 0 || !response.play_sequence || *response.play_sequence <= *source.play_sequence) {
        return false;
    }
    if (source.context.protocol_version != response.context.protocol_version || response.context.state != ProtocolState::Play) {
        return false;
    }
    if (response.context.direction != PacketDirection::ServerToClient || !is_play_packet(response.packet_id, "tab_complete", response.context)) {
        return false;
    }
    if (source.timestamp_unix_us <= 0 || response.timestamp_unix_us < source.timestamp_unix_us) {
        return false;
    }
    return response.timestamp_unix_us - source.timestamp_unix_us <= COMPLETION_REQUEST_TIMEOUT_US;
}

}

optional<CompletionRequest> decode_completion_request(const MinecraftPacket& packet, const PacketContext& context) {
    if (!supports_play_context(context) || context.direction != PacketDirection::ClientToServer) {
        return nullopt;
    }
    if (!is_play_packet(packet.identifier, "tab_complete", context) || packet.payload.size() > COMPLETION_REQUEST_BYTES) {
        return nullopt;
    }
    const auto layout = decode_packet_structure(packet, context, COMPLETION_PACKET_LIMITS);
    if (layout.status != StructuredDecodeStatus::Complete) {
        return nullopt;
    }
    const auto text = std::ranges::find(layout.fields, "text", &PacketField::name);
    if (text == layout.fields.end() || text->offset > packet.payload.size() || text->length > packet.payload.size() - text->offset) {
        return nullopt;
    }
    PacketReader reader(span<const byte>(packet.payload).subspan(text->offset, text->length));
    const auto input = reader.read_string(COMPLETION_REQUEST_BYTES);
    if (!input || reader.has_remaining_data() || !utf16_offsets(*input)) {
        return nullopt;
    }
    const auto field = std::ranges::find(layout.fields, "transactionId", &PacketField::name);
    optional<int32_t> transaction;
    if (field != layout.fields.end()) {
        if (!field->integer) {
            return nullopt;
        }
        transaction = static_cast<int32_t>(*field->integer);
    }
    return CompletionRequest{transaction, *input};
}

optional<CompletionContext> match_completion(const FingerprintRequest& request, const FingerprintSource& response, const CommandEvidence& commands) {
    if (!matching_provenance(request, response)) {
        return nullopt;
    }
    const auto decoded = decode_completion_request(request.sample, request.source.context);
    if (!decoded || !decoded->transaction || !commands.transaction_id || commands.status != CommandEvidenceStatus::Complete ||
        decoded->transaction != commands.transaction_id) {
        return nullopt;
    }
    if (commands.start < 0 || commands.length < 0) {
        return nullopt;
    }
    const auto offsets = utf16_offsets(decoded->input);
    const auto first = static_cast<size_t>(commands.start);
    const auto last = first + static_cast<size_t>(commands.length);
    if (last >= offsets->size() || (*offsets)[first] == INVALID_UTF16_OFFSET || (*offsets)[last] == INVALID_UTF16_OFFSET) {
        return nullopt;
    }
    CompletionContext result;
    result.input = decoded->input;
    result.start = (*offsets)[first];
    result.end = (*offsets)[last];
    result.root_start = result.input.starts_with('/') ? 1 : 0;
    result.root_end = result.root_start;
    while (result.root_end < result.input.size() && !is_command_space(static_cast<unsigned char>(result.input[result.root_end]))) {
        ++result.root_end;
    }
    if (result.start >= result.root_start && result.end <= result.root_end) {
        result.target = CompletionTarget::Root;
    } else if (result.root_end > result.root_start && result.start > result.root_end) {
        result.target = CompletionTarget::Argument;
    }
    return result;
}

optional<CompletionContext> completion_context(const FingerprintEvidence& evidence) {
    if (evidence.signal != FingerprintSignal::CommandSuggestion || !evidence.request || evidence.sample.identifier != evidence.first.packet_id) {
        return nullopt;
    }
    const auto decoded = decode_command_evidence(evidence.sample, evidence.first.context);
    if (std::ranges::find(decoded.suggestions, evidence.value) == decoded.suggestions.end()) {
        return nullopt;
    }
    return match_completion(*evidence.request, evidence.first, decoded);
}

optional<string> completed_root(const CompletionContext& context, string_view suggestion) {
    if (context.target != CompletionTarget::Root || suggestion.size() > MAXIMUM_COMPLETION_CHARACTERS || !utf16_offsets(suggestion)) {
        return nullopt;
    }
    const auto prefix = context.input.substr(context.root_start, context.start - context.root_start);
    const auto suffix = context.input.substr(context.end, context.root_end - context.end);
    string result = prefix + string(suggestion) + suffix;
    const bool invalid_character = std::ranges::any_of(result, [](unsigned char value) { return is_command_space(value) || value == '/'; });
    if (result.empty() || result.size() > MAXIMUM_COMPLETION_CHARACTERS || invalid_character) {
        return nullopt;
    }
    return result;
}

string_view completion_target_name(CompletionTarget target) {
    switch (target) {
        case CompletionTarget::Root:
            return "root";
        case CompletionTarget::Argument:
            return "argument";
        default:
            return "unknown";
    }
}

expected<string, StructuredDecodeStatus> fingerprint_gameplay_value(
    const MinecraftPacket& packet, const PacketContext& context, FingerprintSignal signal, size_t maximum) {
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
    const bool extracted =
        document->format == PacketDocumentFormat::Nbt ? component_text(component, result, maximum) : json_component_text(component, result, maximum);
    if (component.is_discarded() || !extracted || result.empty()) {
        return unexpected(StructuredDecodeStatus::Partial);
    }
    return result;
}

}
