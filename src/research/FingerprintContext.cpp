#include "research/FingerprintContext.hpp"
#include "codec/PacketReader.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_COMPONENT_DEPTH = 32;
constexpr size_t MAXIMUM_COMPLETION_CHARACTERS = 512;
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
        const bool overlong = (*extra == 1 && codepoint < 128) || (*extra == 2 && codepoint < 2048) ||
            (*extra == 3 && codepoint < 65536);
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
                if (!child.is_object() || !child.contains("name") || child.at("name") != name) {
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
    if (response.context.direction != PacketDirection::ServerToClient || response.packet_id != v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER) {
        return false;
    }
    if (source.timestamp_unix_us <= 0 || response.timestamp_unix_us < source.timestamp_unix_us) {
        return false;
    }
    return response.timestamp_unix_us - source.timestamp_unix_us <= COMPLETION_REQUEST_TIMEOUT_US;
}

}

optional<CompletionRequest> decode_completion_request(const MinecraftPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context) || context.direction != PacketDirection::ClientToServer) {
        return nullopt;
    }
    if (packet.identifier != v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER || packet.payload.size() > COMPLETION_REQUEST_BYTES) {
        return nullopt;
    }
    PacketReader reader(packet.payload);
    const auto transaction = reader.read_varint();
    const auto input = reader.read_string(COMPLETION_REQUEST_BYTES);
    if (!transaction || !input || reader.has_remaining_data() || !utf16_offsets(*input)) {
        return nullopt;
    }
    return CompletionRequest{*transaction, *input};
}

optional<CompletionContext> match_completion(const FingerprintRequest& request, const FingerprintSource& response, const CommandEvidence& commands) {
    if (!matching_provenance(request, response)) {
        return nullopt;
    }
    const auto decoded = decode_completion_request(request.sample, request.source.context);
    if (!decoded || commands.status != CommandEvidenceStatus::Complete || decoded->transaction != commands.transaction_id) {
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
    const bool invalid_character = std::ranges::any_of(result, [](unsigned char value) {
        return is_command_space(value) || value == '/';
    });
    if (result.empty() || result.size() > MAXIMUM_COMPLETION_CHARACTERS || invalid_character) {
        return nullopt;
    }
    return result;
}

string_view completion_target_name(CompletionTarget target) {
    switch (target) {
        case CompletionTarget::Root: return "root";
        case CompletionTarget::Argument: return "argument";
        default: return "unknown";
    }
}

expected<string, StructuredDecodeStatus> fingerprint_gameplay_value(const MinecraftPacket& packet, const PacketContext& context, FingerprintSignal signal, size_t maximum) {
    if ((signal != FingerprintSignal::SystemMessage && signal != FingerprintSignal::MenuTitle) || !v772::supports_play_context(context)) {
        return unexpected(StructuredDecodeStatus::Unknown);
    }
    const auto identifier = signal == FingerprintSignal::SystemMessage ? v772::CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER : v772::CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER;
    if (context.direction != PacketDirection::ServerToClient || packet.identifier != identifier) {
        return unexpected(StructuredDecodeStatus::Unknown);
    }
    const auto layout = decode_packet_structure(packet, context, GAMEPLAY_PACKET_LIMITS);
    if (layout.status != StructuredDecodeStatus::Complete) {
        return unexpected(layout.status);
    }
    const string_view field = signal == FingerprintSignal::SystemMessage ? "content" : "windowTitle";
    const auto document = read_packet_document(packet, context, field);
    if (!document) {
        return unexpected(StructuredDecodeStatus::Malformed);
    }
    const auto tag = json::parse(document->text, nullptr, false);
    string result;
    if (tag.is_discarded() || !component_text(tag, result, maximum) || result.empty()) {
        return unexpected(StructuredDecodeStatus::Partial);
    }
    return result;
}

}
