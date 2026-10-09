#include "research/FingerprintCollector.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/status/StatusProtocolConstants.hpp"
#include "protocol/versions/v772/ConfigurationPacketDefinitions.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::system_clock;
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

namespace {

bool relevant(const FingerprintSource& source) {
    if (!source.session) return false;
    if (source.context.direction == PacketDirection::ClientToServer) return v772::supports_play_context(source.context) && source.packet_id == v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    if (source.context.state == ProtocolState::Status) return source.packet_id == STATUS_INFORMATION_PACKET_IDENTIFIER;
    if (source.context.protocol_version != MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8) return false;
    if (source.context.state == ProtocolState::Configuration) return source.packet_id == v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    return source.context.state == ProtocolState::Play && (source.packet_id == v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER || source.packet_id == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER || source.packet_id == v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER || source.packet_id == v772::CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER || source.packet_id == v772::CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER);
}

bool gameplay(FingerprintSignal signal) { return signal == FingerprintSignal::SystemMessage || signal == FingerprintSignal::MenuTitle; }

size_t sample_bytes(const FingerprintEvidence& entry) { return entry.sample.payload.size() + (entry.request ? entry.request->sample.payload.size() : 0); }

bool same_request(const FingerprintEvidence& entry, span<const byte> payload, const optional<FingerprintRequest>& request) {
    if (!entry.request || !request) return entry.request.has_value() == request.has_value();
    const auto left = decode_varint(entry.request->sample.payload), right = decode_varint(request->sample.payload);
    if (!left || !left->has_value() || !right || !right->has_value()) return false;
    const auto first = span<const byte>(entry.request->sample.payload).subspan((**left).encoded_byte_count);
    const auto last = span<const byte>(request->sample.payload).subspan((**right).encoded_byte_count);
    if (!std::ranges::equal(first, last)) return false;
    PacketReader old_reply(entry.sample.payload), new_reply(payload);
    if (!old_reply.read_varint() || !new_reply.read_varint()) return false;
    const auto old_start = old_reply.read_varint(), old_length = old_reply.read_varint(), new_start = new_reply.read_varint(), new_length = new_reply.read_varint();
    return old_start && old_length && new_start && new_length && *old_start == *new_start && *old_length == *new_length;
}

bool identifier(string_view value) {
    if (value.empty()) return false;
    const auto colon = value.find(':');
    if (colon == 0 || colon == value.size() - 1) return false;
    for (size_t index = 0; index < value.size(); ++index) {
        const char character = value[index];
        if (character == ':' && index == colon) continue;
        if (character >= 'a' && character <= 'z') continue;
        if (character >= '0' && character <= '9') continue;
        if (character == '_' || character == '-' || character == '.') continue;
        if (character == '/' && (colon == string_view::npos || index > colon)) continue;
        return false;
    }
    return true;
}

bool bounded_json(string_view text, size_t maximum_depth) {
    size_t depth = 0;
    bool quoted = false, escaped = false;
    for (const char character : text) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (character == '\\') escaped = true;
            else if (character == '"') quoted = false;
        } else if (character == '"') quoted = true;
        else if (character == '[' || character == '{') {
            if (++depth > maximum_depth) return false;
        } else if ((character == ']' || character == '}') && depth) --depth;
    }
    return true;
}

bool utf8(string_view value) {
    try { static_cast<void>(json(value).dump()); return true; }
    catch (const json::exception&) { return false; }
}

}

string_view fingerprint_signal_name(FingerprintSignal signal) {
    switch (signal) {
        case FingerprintSignal::StatusVersion: return "status.version.name";
        case FingerprintSignal::StatusProtocol: return "status.version.protocol";
        case FingerprintSignal::SecureChat: return "status.enforcesSecureChat";
        case FingerprintSignal::PayloadChannel: return "custom_payload.channel";
        case FingerprintSignal::ServerBrand: return "minecraft:brand";
        case FingerprintSignal::RegisteredChannel: return "minecraft:register.channel";
        case FingerprintSignal::CommandTree: return "command.tree";
        case FingerprintSignal::CommandSuggestion: return "command.suggestion";
        case FingerprintSignal::SystemMessage: return "gameplay.system_message";
        case FingerprintSignal::MenuTitle: return "gameplay.menu_title";
    }
    return "unknown";
}

FingerprintCollector::FingerprintCollector(FingerprintLimits limits) : limits(limits) {}

void FingerprintCollector::record_frame(span<const byte> packet_data, FingerprintSource source) {
    if (!source.session || source.context.direction != PacketDirection::ServerToClient) return;
    if (source.context.state != ProtocolState::Status && source.context.state != ProtocolState::Configuration) return;
    close_session(source.session);
    if (source.context.state == ProtocolState::Configuration && source.context.protocol_version != MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8) return;
    const auto decoded = decode_varint(packet_data);
    if (!decoded || !decoded->has_value() || (**decoded).value < 0) { ++counters.malformed_packets; return; }
    source.packet_id = (**decoded).value;
    record(packet_data.subspan((**decoded).encoded_byte_count), move(source));
}

void FingerprintCollector::record_play(const PlayPacketEvent& event, uint64_t session) {
    const bool changed_request = event.transform && event.transform->packet && event.transform->packet->identifier == v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    if (event.original.context.direction == PacketDirection::ClientToServer && (event.interception || changed_request || event.original.identifier == v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER)) {
        if (event.injected || event.interception || event.decode_error || event.transform_error || event.apply_error || (event.transform && event.transform->action != PlayPacketTransformAction::Pass)) { close_session(session); return; }
    }
    if (event.injected || event.delivery || event.interception || event.original.context.state != ProtocolState::Play) return;
    record(event.original.payload, {session, event.original.context, event.original.identifier, event.sequence, event.timestamp_unix_us});
}

void FingerprintCollector::record(span<const byte> payload, FingerprintSource source) {
    if (!relevant(source)) return;
    ++counters.relevant_packets;
    if (payload.size() > limits.packet_bytes || payload.size() > limits.payload_bytes) { ++counters.skipped_packets; if (source.context.direction == PacketDirection::ClientToServer) close_session(source.session); return; }
    if (!source.timestamp_unix_us) source.timestamp_unix_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    std::erase_if(requests, [&](const auto& entry) {
        if (source.timestamp_unix_us < entry.request.source.timestamp_unix_us || source.timestamp_unix_us - entry.request.source.timestamp_unix_us <= COMPLETION_REQUEST_TIMEOUT_US) return false;
        ++counters.requests_evicted;
        return true;
    });
    if (source.context.direction == PacketDirection::ClientToServer) record_request(payload, source);
    else if (source.context.state == ProtocolState::Status) record_status(payload, source);
    else if (source.context.state == ProtocolState::Play && (source.packet_id == v772::CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER || source.packet_id == v772::CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER)) record_gameplay(payload, source);
    else if (source.context.state == ProtocolState::Play && source.packet_id != v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER) record_commands(payload, source);
    else record_custom_payload(payload, source);
}

void FingerprintCollector::append(FingerprintSignal signal, string value, span<const byte> payload, const FingerprintSource& source, std::shared_ptr<const CommandEvidence> command_tree, optional<FingerprintRequest> request) {
    if (value.empty() || value.size() > limits.value_bytes || !limits.evidence) { ++counters.rejected_signals; return; }
    const auto found = std::ranges::find_if(evidence, [&](const auto& entry) {
        return entry.signal == signal && entry.value == value && entry.first.session == source.session && entry.first.context.state == source.context.state && entry.first.context.protocol_version == source.context.protocol_version && same_request(entry, payload, request);
    });
    if (found != evidence.end()) {
        found->last = source;
        if (found->observations != std::numeric_limits<uint64_t>::max()) ++found->observations;
        return;
    }
    const size_t bytes = payload.size() + (request ? request->sample.payload.size() : 0);
    if (bytes > limits.payload_bytes) { ++counters.skipped_packets; return; }
    const size_t gameplay_limit = std::min(limits.evidence / 4, size_t{32});
    while (evidence.size() >= limits.evidence || bytes > limits.payload_bytes - retained_bytes || (gameplay(signal) && static_cast<size_t>(std::ranges::count_if(evidence, [](const auto& entry) { return gameplay(entry.signal); })) >= gameplay_limit)) {
        auto victim = std::ranges::find_if(evidence, [](const auto& entry) { return gameplay(entry.signal); });
        if (victim == evidence.end()) {
            if (gameplay(signal) || evidence.empty()) { ++counters.skipped_packets; return; }
            victim = evidence.begin();
        }
        retained_bytes -= sample_bytes(*victim);
        evidence.erase(victim);
        ++counters.evicted_evidence;
    }
    evidence.push_back({next_id++, signal, move(value), 1, source, source, {source.packet_id, vector<byte>(payload.begin(), payload.end())}, move(command_tree), move(request)});
    retained_bytes += bytes;
}

void FingerprintCollector::record_status(span<const byte> payload, const FingerprintSource& source) {
    PacketReader reader(payload);
    const auto text = reader.read_string(limits.packet_bytes);
    if (!text || reader.has_remaining_data()) { ++counters.malformed_packets; return; }
    if (!bounded_json(*text, limits.json_depth)) { ++counters.skipped_packets; return; }
    const auto document = json::parse(*text, nullptr, false);
    if (!document.is_object()) { ++counters.malformed_packets; return; }
    const auto version = document.find("version");
    if (version != document.end() && version->is_object()) {
        const auto name = version->find("name"), protocol = version->find("protocol");
        if (name != version->end() && name->is_string()) append(FingerprintSignal::StatusVersion, name->get<string>(), payload, source);
        if (protocol != version->end() && protocol->is_number_integer()) {
            const bool bounded = protocol->is_number_unsigned() ? protocol->get<uint64_t>() <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max()) : protocol->get<int64_t>() >= std::numeric_limits<int32_t>::min() && protocol->get<int64_t>() <= std::numeric_limits<int32_t>::max();
            if (bounded) append(FingerprintSignal::StatusProtocol, protocol->dump(), payload, source);
        }
    }
    const auto secure_chat = document.find("enforcesSecureChat");
    if (secure_chat != document.end() && secure_chat->is_boolean()) append(FingerprintSignal::SecureChat, secure_chat->dump(), payload, source);
}

void FingerprintCollector::record_custom_payload(span<const byte> payload, const FingerprintSource& source) {
    PacketReader reader(payload);
    const auto channel = reader.read_string(limits.value_bytes);
    if (!channel || !identifier(*channel)) { ++counters.malformed_packets; return; }
    append(FingerprintSignal::PayloadChannel, *channel, payload, source);
    if (*channel == "minecraft:brand") {
        const auto brand = reader.read_string(limits.value_bytes);
        if (!brand || reader.has_remaining_data() || !utf8(*brand)) { ++counters.malformed_packets; return; }
        append(FingerprintSignal::ServerBrand, *brand, payload, source);
    } else if (*channel == "minecraft:register") {
        const auto prefix = decode_varint(payload);
        const auto offset = (**prefix).encoded_byte_count + channel->size();
        const auto data = payload.subspan(offset);
        vector<string> channels;
        string current;
        for (size_t index = 0; index <= data.size(); ++index) {
            if (index < data.size() && data[index] != byte{0}) {
                if (current.size() >= limits.value_bytes) { ++counters.skipped_packets; return; }
                current += static_cast<char>(to_integer<unsigned char>(data[index]));
                continue;
            }
            if (index == data.size() && current.empty()) break;
            if (!identifier(current)) { ++counters.malformed_packets; return; }
            if (channels.size() >= limits.registered_channels) { ++counters.skipped_packets; return; }
            channels.push_back(move(current));
            current.clear();
        }
        std::ranges::sort(channels);
        const auto duplicates = std::ranges::unique(channels);
        channels.erase(duplicates.begin(), duplicates.end());
        for (auto& name : channels) append(FingerprintSignal::RegisteredChannel, move(name), payload, source);
    }
}

void FingerprintCollector::record_commands(span<const byte> payload, const FingerprintSource& source) {
    auto decoded = decode_command_evidence({source.packet_id, vector<byte>(payload.begin(), payload.end())}, source.context);
    if (decoded.status == CommandEvidenceStatus::Limited) { ++counters.skipped_packets; if (source.packet_id == v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER) close_session(source.session); return; }
    if (decoded.status == CommandEvidenceStatus::Malformed) { ++counters.malformed_packets; if (source.packet_id == v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER) close_session(source.session); return; }
    if (source.packet_id == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER) {
        const auto summary = decoded.summary;
        append(FingerprintSignal::CommandTree, summary, payload, source, make_shared<CommandEvidence>(move(decoded)));
    }
    else {
        optional<FingerprintRequest> request;
        const auto found = std::ranges::find_if(requests, [&](const auto& entry) { return entry.transaction == decoded.transaction_id && entry.request.source.session == source.session; });
        if (found != requests.end()) {
            if (!found->ambiguous && match_completion(found->request, source, decoded)) request = move(found->request);
            requests.erase(found);
        }
        if (!request) ++counters.responses_unmatched;
        for (const auto& suggestion : decoded.suggestions) append(FingerprintSignal::CommandSuggestion, suggestion, payload, source, {}, request);
    }
}

void FingerprintCollector::record_request(span<const byte> payload, const FingerprintSource& source) {
    MinecraftPacket packet{source.packet_id, vector<byte>(payload.begin(), payload.end())};
    const auto decoded = decode_completion_request(packet, source.context);
    if (!decoded || !source.play_sequence || !*source.play_sequence || source.timestamp_unix_us <= 0) { ++counters.skipped_packets; close_session(source.session); return; }
    ++counters.requests_observed;
    const auto existing = std::ranges::find_if(requests, [&](const auto& entry) { return entry.transaction == decoded->transaction && entry.request.source.session == source.session; });
    if (existing != requests.end()) { existing->ambiguous = true; return; }
    if (!limits.pending_requests) { ++counters.requests_evicted; return; }
    while (requests.size() >= std::min(limits.pending_requests, size_t{64})) { requests.pop_front(); ++counters.requests_evicted; }
    requests.push_back({{source, move(packet)}, decoded->transaction});
}

void FingerprintCollector::record_gameplay(span<const byte> payload, const FingerprintSource& source) {
    const auto signal = source.packet_id == v772::CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER ? FingerprintSignal::SystemMessage : FingerprintSignal::MenuTitle;
    const auto value = fingerprint_gameplay_value({source.packet_id, vector<byte>(payload.begin(), payload.end())}, source.context, signal, std::min(limits.value_bytes, size_t{512}));
    if (!value) { if (value.error() == StructuredDecodeStatus::Malformed) ++counters.malformed_packets; else ++counters.skipped_packets; return; }
    append(signal, *value, payload, source);
}

void FingerprintCollector::close_session(uint64_t session) { std::erase_if(requests, [&](const auto& entry) { return entry.request.source.session == session; }); }

optional<FingerprintEvidence> FingerprintCollector::find(uint64_t id) const {
    const auto found = std::ranges::find(evidence, id, &FingerprintEvidence::id);
    return found == evidence.end() ? nullopt : optional<FingerprintEvidence>{*found};
}

FingerprintSnapshot FingerprintCollector::snapshot(uint64_t session) const {
    FingerprintSnapshot result{true, counters, {}};
    result.stats.evidence = evidence.size();
    result.stats.payload_bytes = retained_bytes;
    for (const auto& entry : evidence) if (!session || entry.first.session == session) result.entries.push_back(entry);
    return result;
}

}
