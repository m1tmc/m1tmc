// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintCollector.hpp"

#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::int32_t;
using std::int64_t;
using std::make_shared;
using std::move;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::uint64_t;
using std::vector;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::system_clock;

namespace {

constexpr size_t GAMEPLAY_EVIDENCE_SHARE = 4;
constexpr size_t MAXIMUM_GAMEPLAY_EVIDENCE = 32;
constexpr size_t MAXIMUM_PENDING_REQUESTS = 64;
constexpr size_t MAXIMUM_GAMEPLAY_VALUE_BYTES = 512;

bool is_relevant_packet(const FingerprintSource& source) {
    if (source.session == 0) {
        return false;
    }
    if (source.context.direction == PacketDirection::ClientToServer) {
        return is_play_packet(source.packet_id, "tab_complete", source.context);
    }
    if (source.context.direction != PacketDirection::ServerToClient) {
        return false;
    }
    if (source.context.state == ProtocolState::Status) {
        return source.packet_id == STATUS_INFORMATION_PACKET_IDENTIFIER;
    }
    if (!is_supported_interception_protocol(source.context.protocol_version)) {
        return false;
    }
    if (source.context.state == ProtocolState::Configuration) {
        const auto identifier = get_configuration_custom_payload_identifier(source.context);
        return identifier && source.packet_id == *identifier;
    }
    if (source.context.state != ProtocolState::Play) {
        return false;
    }
    return is_play_packet(source.packet_id, "custom_payload", source.context) || is_play_packet(source.packet_id, "declare_commands", source.context) ||
        is_play_packet(source.packet_id, "tab_complete", source.context) || is_play_packet(source.packet_id, "system_chat", source.context) ||
        is_play_packet(source.packet_id, "chat", source.context) || is_play_packet(source.packet_id, "open_window", source.context);
}

bool is_gameplay_signal(FingerprintSignal signal) {
    return signal == FingerprintSignal::SystemMessage || signal == FingerprintSignal::MenuTitle;
}

size_t sample_bytes(const FingerprintEvidence& entry) {
    size_t bytes = entry.sample.payload.size();
    if (entry.request) {
        bytes += entry.request->sample.payload.size();
    }
    return bytes;
}

bool same_request(const FingerprintEvidence& entry, span<const byte> payload, const optional<FingerprintRequest>& request) {
    if (!entry.request || !request) {
        return entry.request.has_value() == request.has_value();
    }
    const auto previous_transaction = decode_varint(entry.request->sample.payload);
    const auto current_transaction = decode_varint(request->sample.payload);
    if (!previous_transaction || !previous_transaction->has_value() || !current_transaction || !current_transaction->has_value()) {
        return false;
    }
    const auto previous_input = span<const byte>(entry.request->sample.payload).subspan((**previous_transaction).encoded_byte_count);
    const auto current_input = span<const byte>(request->sample.payload).subspan((**current_transaction).encoded_byte_count);
    if (!std::ranges::equal(previous_input, current_input)) {
        return false;
    }
    PacketReader previous_reply(entry.sample.payload);
    PacketReader current_reply(payload);
    if (!previous_reply.read_varint() || !current_reply.read_varint()) {
        return false;
    }
    const auto previous_start = previous_reply.read_varint();
    const auto previous_length = previous_reply.read_varint();
    const auto current_start = current_reply.read_varint();
    const auto current_length = current_reply.read_varint();
    return previous_start && previous_length && current_start && current_length && *previous_start == *current_start && *previous_length == *current_length;
}

bool bounded_json(string_view text, size_t maximum_depth) {
    size_t depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (const char character : text) {
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (character == '\\') {
                escaped = true;
            } else if (character == '"') {
                quoted = false;
            }
        } else if (character == '"') {
            quoted = true;
        } else if (character == '[' || character == '{') {
            ++depth;
            if (depth > maximum_depth) {
                return false;
            }
        } else if ((character == ']' || character == '}') && depth > 0) {
            --depth;
        }
    }
    return true;
}

bool valid_utf8(string_view value) {
    try {
        static_cast<void>(json(value).dump());
        return true;
    } catch (const json::exception&) {
        return false;
    }
}

bool valid_channel_name(string_view value, bool legacy = false) {
    if (value.empty()) {
        return false;
    }
    if (legacy) {
        return valid_utf8(value);
    }
    const auto colon = value.find(':');
    if (colon == 0 || colon == value.size() - 1) {
        return false;
    }
    for (size_t index = 0; index < value.size(); ++index) {
        const char character = value[index];
        if (character == ':' && index == colon) {
            continue;
        }
        if (character >= 'a' && character <= 'z') {
            continue;
        }
        if (character >= '0' && character <= '9') {
            continue;
        }
        if (character == '_' || character == '-' || character == '.') {
            continue;
        }
        if (character == '/' && (colon == string_view::npos || index > colon)) {
            continue;
        }
        return false;
    }
    return true;
}

bool valid_protocol_number(const json& value) {
    if (!value.is_number_integer()) {
        return false;
    }
    if (value.is_number_unsigned()) {
        return value.get<uint64_t>() <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
    }
    const auto number = value.get<int64_t>();
    return number >= std::numeric_limits<int32_t>::min() && number <= std::numeric_limits<int32_t>::max();
}

}

string_view fingerprint_signal_name(FingerprintSignal signal) {
    switch (signal) {
        case FingerprintSignal::StatusVersion:
            return "status.version.name";
        case FingerprintSignal::StatusProtocol:
            return "status.version.protocol";
        case FingerprintSignal::SecureChat:
            return "status.enforcesSecureChat";
        case FingerprintSignal::StatusPlayersOnline:
            return "status.players.online";
        case FingerprintSignal::StatusPlayersMaximum:
            return "status.players.max";
        case FingerprintSignal::PayloadChannel:
            return "custom_payload.channel";
        case FingerprintSignal::ServerBrand:
            return "minecraft:brand";
        case FingerprintSignal::RegisteredChannel:
            return "minecraft:register.channel";
        case FingerprintSignal::CommandTree:
            return "command.tree";
        case FingerprintSignal::CommandSuggestion:
            return "command.suggestion";
        case FingerprintSignal::SystemMessage:
            return "gameplay.system_message";
        case FingerprintSignal::MenuTitle:
            return "gameplay.menu_title";
    }
    return "unknown";
}

FingerprintCollector::FingerprintCollector(FingerprintLimits limits) : limits(limits) {
}

void FingerprintCollector::record_frame(span<const byte> packet_data, FingerprintSource source) {
    if (source.session == 0 || source.context.direction != PacketDirection::ServerToClient) {
        return;
    }
    if (source.context.state != ProtocolState::Status && source.context.state != ProtocolState::Configuration) {
        return;
    }
    close_session(source.session);
    if (source.context.state == ProtocolState::Configuration && !is_supported_interception_protocol(source.context.protocol_version)) {
        return;
    }
    const auto decoded = decode_varint(packet_data);
    if (!decoded || !decoded->has_value() || (**decoded).value < 0) {
        ++counters.malformed_packets;
        return;
    }
    source.packet_id = (**decoded).value;
    record(packet_data.subspan((**decoded).encoded_byte_count), move(source));
}

void FingerprintCollector::record_play(const PlayPacketEvent& event, uint64_t session) {
    if (event.original.context.direction == PacketDirection::ClientToServer && event.original.context.state == ProtocolState::Play &&
        !is_supported_interception_protocol(event.original.context.protocol_version)) {
        close_session(session);
        return;
    }
    const bool request = is_play_packet(event.original.identifier, "tab_complete", event.original.context);
    if (event.original.context.direction == PacketDirection::ClientToServer && (event.interception || request) &&
        (event.injected || event.interception || event.decode_error)) {
        close_session(session);
        return;
    }
    if (event.injected || event.delivery || event.interception || event.original.context.state != ProtocolState::Play) {
        return;
    }
    record(event.original.payload, {session, event.original.context, event.original.identifier, event.sequence, event.timestamp_unix_us});
}

void FingerprintCollector::expire_requests(int64_t timestamp_unix_us) {
    std::erase_if(requests, [this, timestamp_unix_us](const PendingRequest& entry) {
        const auto request_time = entry.request.source.timestamp_unix_us;
        if (timestamp_unix_us < request_time || timestamp_unix_us - request_time <= COMPLETION_REQUEST_TIMEOUT_US) {
            return false;
        }
        ++counters.requests_evicted;
        return true;
    });
}

void FingerprintCollector::record(span<const byte> payload, FingerprintSource source) {
    if (!is_relevant_packet(source)) {
        return;
    }
    ++counters.relevant_packets;
    if (payload.size() > limits.packet_bytes || payload.size() > limits.payload_bytes) {
        ++counters.skipped_packets;
        if (source.context.direction == PacketDirection::ClientToServer) {
            close_session(source.session);
        }
        return;
    }
    if (source.timestamp_unix_us == 0) {
        source.timestamp_unix_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    }
    expire_requests(source.timestamp_unix_us);
    if (source.context.direction == PacketDirection::ClientToServer) {
        record_request(payload, source);
    } else if (source.context.state == ProtocolState::Status) {
        record_status(payload, source);
    } else if (is_play_packet(source.packet_id, "system_chat", source.context) || is_play_packet(source.packet_id, "chat", source.context) ||
        is_play_packet(source.packet_id, "open_window", source.context)) {
        record_gameplay(payload, source);
    } else if (source.context.state == ProtocolState::Play && !is_play_packet(source.packet_id, "custom_payload", source.context)) {
        record_commands(payload, source);
    } else {
        record_custom_payload(payload, source);
    }
}

bool FingerprintCollector::make_room(size_t bytes, bool gameplay) {
    const size_t gameplay_limit = std::min(limits.evidence / GAMEPLAY_EVIDENCE_SHARE, MAXIMUM_GAMEPLAY_EVIDENCE);
    while (true) {
        const bool rows_full = evidence.size() >= limits.evidence;
        const bool bytes_full = bytes > limits.payload_bytes - retained_bytes;
        bool gameplay_full = false;
        if (gameplay) {
            const auto count = std::ranges::count_if(evidence, [](const FingerprintEvidence& entry) { return is_gameplay_signal(entry.signal); });
            gameplay_full = static_cast<size_t>(count) >= gameplay_limit;
        }
        if (!rows_full && !bytes_full && !gameplay_full) {
            return true;
        }
        auto victim = std::ranges::find_if(evidence, [](const FingerprintEvidence& entry) { return is_gameplay_signal(entry.signal); });
        if (victim == evidence.end()) {
            if (gameplay || evidence.empty()) {
                ++counters.skipped_packets;
                return false;
            }
            victim = evidence.begin();
        }
        retained_bytes -= sample_bytes(*victim);
        evidence.erase(victim);
        ++counters.evicted_evidence;
    }
}

void FingerprintCollector::append(FingerprintSignal signal, string value, span<const byte> payload, const FingerprintSource& source,
    std::shared_ptr<const CommandEvidence> command_tree, optional<FingerprintRequest> request) {
    if (value.empty() || value.size() > limits.value_bytes || limits.evidence == 0) {
        ++counters.rejected_signals;
        return;
    }
    const auto found = std::ranges::find_if(evidence, [&](const FingerprintEvidence& entry) {
        return entry.signal == signal && entry.value == value && entry.first.session == source.session && entry.first.context.state == source.context.state &&
            entry.first.context.protocol_version == source.context.protocol_version && same_request(entry, payload, request);
    });
    if (found != evidence.end()) {
        found->last = source;
        if (found->observations != std::numeric_limits<uint64_t>::max()) {
            ++found->observations;
        }
        return;
    }
    size_t bytes = payload.size();
    if (request) {
        bytes += request->sample.payload.size();
    }
    if (bytes > limits.payload_bytes) {
        ++counters.skipped_packets;
        return;
    }
    if (!make_room(bytes, is_gameplay_signal(signal))) {
        return;
    }
    FingerprintEvidence entry;
    entry.id = next_id++;
    entry.signal = signal;
    entry.value = move(value);
    entry.observations = 1;
    entry.first = source;
    entry.last = source;
    entry.sample = {source.packet_id, vector<byte>(payload.begin(), payload.end())};
    entry.command_tree = move(command_tree);
    entry.request = move(request);
    evidence.push_back(move(entry));
    retained_bytes += bytes;
}

void FingerprintCollector::record_status(span<const byte> payload, const FingerprintSource& source) {
    PacketReader reader(payload);
    const auto text = reader.read_string(limits.packet_bytes);
    if (!text || reader.has_remaining_data()) {
        ++counters.malformed_packets;
        return;
    }
    if (!bounded_json(*text, limits.json_depth)) {
        ++counters.skipped_packets;
        return;
    }
    const auto document = json::parse(*text, nullptr, false);
    if (!document.is_object()) {
        ++counters.malformed_packets;
        return;
    }
    const auto version = document.find("version");
    if (version != document.end() && version->is_object()) {
        const auto name = version->find("name");
        if (name != version->end() && name->is_string()) {
            append(FingerprintSignal::StatusVersion, name->get<string>(), payload, source);
        }
        const auto protocol = version->find("protocol");
        if (protocol != version->end() && valid_protocol_number(*protocol)) {
            append(FingerprintSignal::StatusProtocol, protocol->dump(), payload, source);
        }
    }
    const auto players = document.find("players");
    if (players != document.end() && players->is_object()) {
        for (const auto& [field, signal] :
            {std::pair{"online", FingerprintSignal::StatusPlayersOnline}, std::pair{"max", FingerprintSignal::StatusPlayersMaximum}}) {
            const auto count = players->find(field);
            if (count != players->end() && valid_protocol_number(*count) && *count >= 0) {
                append(signal, count->dump(), payload, source);
            }
        }
    }
    const auto secure_chat = document.find("enforcesSecureChat");
    if (secure_chat != document.end() && secure_chat->is_boolean()) {
        append(FingerprintSignal::SecureChat, secure_chat->dump(), payload, source);
    }
}

void FingerprintCollector::record_registered_channels(span<const byte> data, span<const byte> payload, const FingerprintSource& source) {
    const auto definition = get_protocol_definition(source.context.protocol_version);
    const bool legacy = definition && definition->brand_channel == "MC|Brand";
    vector<string> channels;
    string current;
    for (size_t index = 0; index <= data.size(); ++index) {
        if (index < data.size() && data[index] != byte{0}) {
            if (current.size() >= limits.value_bytes) {
                ++counters.skipped_packets;
                return;
            }
            current += static_cast<char>(to_integer<unsigned char>(data[index]));
            continue;
        }
        if (index == data.size() && current.empty()) {
            break;
        }
        if (!valid_channel_name(current, legacy)) {
            ++counters.malformed_packets;
            return;
        }
        if (channels.size() >= limits.registered_channels) {
            ++counters.skipped_packets;
            return;
        }
        channels.push_back(move(current));
        current.clear();
    }
    std::ranges::sort(channels);
    const auto duplicates = std::ranges::unique(channels);
    channels.erase(duplicates.begin(), duplicates.end());
    for (string& name : channels) {
        append(FingerprintSignal::RegisteredChannel, move(name), payload, source);
    }
}

void FingerprintCollector::record_custom_payload(span<const byte> payload, const FingerprintSource& source) {
    const auto definition = get_protocol_definition(source.context.protocol_version);
    if (!definition) {
        return;
    }
    const bool legacy = definition->brand_channel == "MC|Brand";
    PacketReader reader(payload);
    const auto channel = reader.read_string(limits.value_bytes);
    if (!channel || !valid_channel_name(*channel, legacy)) {
        ++counters.malformed_packets;
        return;
    }
    const auto prefix = decode_varint(payload);
    size_t offset = (**prefix).encoded_byte_count + channel->size();
    if (definition->short_custom_payload) {
        const auto length = reader.read_unsigned_short();
        if (!length || *length > std::numeric_limits<std::int16_t>::max() || payload.size() - offset < 2 || *length != payload.size() - offset - 2) {
            ++counters.malformed_packets;
            return;
        }
        offset += 2;
    }
    append(FingerprintSignal::PayloadChannel, *channel, payload, source);
    if (*channel == definition->brand_channel) {
        const auto brand = reader.read_string(limits.value_bytes);
        if (!brand || reader.has_remaining_data() || !valid_utf8(*brand)) {
            ++counters.malformed_packets;
            return;
        }
        append(FingerprintSignal::ServerBrand, *brand, payload, source);
    } else if (*channel == definition->registration_channel) {
        record_registered_channels(payload.subspan(offset), payload, source);
    }
}

optional<FingerprintRequest> FingerprintCollector::take_request(const CommandEvidence& commands, const FingerprintSource& source) {
    optional<FingerprintRequest> request;
    if (!commands.transaction_id) {
        ++counters.responses_unmatched;
        return request;
    }
    const auto found = std::ranges::find_if(
        requests, [&](const PendingRequest& entry) { return entry.transaction == *commands.transaction_id && entry.request.source.session == source.session; });
    if (found != requests.end()) {
        if (!found->ambiguous && match_completion(found->request, source, commands)) {
            request = move(found->request);
        }
        requests.erase(found);
    }
    if (!request) {
        ++counters.responses_unmatched;
    }
    return request;
}

void FingerprintCollector::record_commands(span<const byte> payload, const FingerprintSource& source) {
    const MinecraftPacket packet{source.packet_id, vector<byte>(payload.begin(), payload.end())};
    auto decoded = decode_command_evidence(packet, source.context);
    if (decoded.status != CommandEvidenceStatus::Complete) {
        if (decoded.status == CommandEvidenceStatus::Limited) {
            ++counters.skipped_packets;
        } else {
            ++counters.malformed_packets;
        }
        if (is_play_packet(source.packet_id, "tab_complete", source.context)) {
            close_session(source.session);
        }
        return;
    }
    if (is_play_packet(source.packet_id, "declare_commands", source.context)) {
        const auto summary = decoded.summary;
        append(FingerprintSignal::CommandTree, summary, payload, source, make_shared<CommandEvidence>(move(decoded)));
        return;
    }
    const auto request = take_request(decoded, source);
    for (const string& suggestion : decoded.suggestions) {
        append(FingerprintSignal::CommandSuggestion, suggestion, payload, source, {}, request);
    }
}

void FingerprintCollector::record_request(span<const byte> payload, const FingerprintSource& source) {
    MinecraftPacket packet{source.packet_id, vector<byte>(payload.begin(), payload.end())};
    const auto decoded = decode_completion_request(packet, source.context);
    if (!decoded || !source.play_sequence || *source.play_sequence == 0 || source.timestamp_unix_us <= 0) {
        ++counters.skipped_packets;
        close_session(source.session);
        return;
    }
    ++counters.requests_observed;
    if (!decoded->transaction) {
        return;
    }
    const auto existing = std::ranges::find_if(
        requests, [&](const PendingRequest& entry) { return entry.transaction == *decoded->transaction && entry.request.source.session == source.session; });
    if (existing != requests.end()) {
        existing->ambiguous = true;
        return;
    }
    if (limits.pending_requests == 0) {
        ++counters.requests_evicted;
        return;
    }
    while (requests.size() >= std::min(limits.pending_requests, MAXIMUM_PENDING_REQUESTS)) {
        requests.pop_front();
        ++counters.requests_evicted;
    }
    requests.push_back({{source, move(packet)}, *decoded->transaction});
}

void FingerprintCollector::record_gameplay(span<const byte> payload, const FingerprintSource& source) {
    const auto signal = is_play_packet(source.packet_id, "open_window", source.context) ? FingerprintSignal::MenuTitle : FingerprintSignal::SystemMessage;
    const MinecraftPacket packet{source.packet_id, vector<byte>(payload.begin(), payload.end())};
    const auto value = fingerprint_gameplay_value(packet, source.context, signal, std::min(limits.value_bytes, MAXIMUM_GAMEPLAY_VALUE_BYTES));
    if (!value) {
        if (value.error() == StructuredDecodeStatus::Malformed) {
            ++counters.malformed_packets;
        } else {
            ++counters.skipped_packets;
        }
        return;
    }
    append(signal, *value, payload, source);
}

void FingerprintCollector::close_session(uint64_t session) {
    std::erase_if(requests, [session](const PendingRequest& entry) { return entry.request.source.session == session; });
}

optional<FingerprintEvidence> FingerprintCollector::find(uint64_t id) const {
    const auto found = std::ranges::find(evidence, id, &FingerprintEvidence::id);
    if (found == evidence.end()) {
        return nullopt;
    }
    return *found;
}

FingerprintSnapshot FingerprintCollector::snapshot(uint64_t session) const {
    FingerprintSnapshot result;
    result.enabled = true;
    result.stats = counters;
    result.stats.evidence = evidence.size();
    result.stats.payload_bytes = retained_bytes;
    for (const FingerprintEvidence& entry : evidence) {
        if (session == 0 || entry.first.session == session) {
            result.entries.push_back(entry);
        }
    }
    return result;
}

}
