#include "research/CommandEvidence.hpp"
#include "codec/PacketReader.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace m1tmc {

using std::array;
using std::byte;
using std::int32_t;
using std::int64_t;
using std::runtime_error;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::vector;

namespace {

const PacketField& child(const vector<PacketField>& fields, string_view name) {
    const auto found = std::ranges::find(fields, name, &PacketField::name);
    if (found == fields.end()) throw runtime_error("Missing command field.");
    return *found;
}

int64_t integer(const PacketField& field) {
    if (!field.integer) throw runtime_error("Missing command integer.");
    return *field.integer;
}

size_t index(const PacketField& field, size_t count) {
    const auto value = integer(field);
    if (value < 0 || static_cast<size_t>(value) >= count) throw runtime_error("Command node reference is outside the received tree.");
    return static_cast<size_t>(value);
}

string text(const PacketField& field, const MinecraftPacket& packet) {
    if (field.offset > packet.payload.size() || field.length > packet.payload.size() - field.offset) throw runtime_error("Command string range exceeds the packet.");
    PacketReader reader(span<const byte>(packet.payload).subspan(field.offset, field.length));
    const auto value = reader.read_string(packet.payload.size());
    if (!value || reader.has_remaining_data()) throw runtime_error("Invalid command string envelope.");
    return *value;
}

string digest(const vector<byte>& payload) {
    array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(reinterpret_cast<const unsigned char*>(payload.data()), payload.size(), hash.data());
    constexpr string_view digits = "0123456789abcdef";
    string result;
    for (const auto value : hash) { result += digits[value >> 4]; result += digits[value & 15]; }
    return result;
}

void unique(vector<string>& values) {
    std::ranges::sort(values);
    const auto duplicates = std::ranges::unique(values);
    values.erase(duplicates.begin(), duplicates.end());
}

}

CommandEvidence decode_command_evidence(const MinecraftPacket& packet, const PacketContext& context) {
    CommandEvidence result;
    const bool tree = packet.identifier == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER;
    if (!v772::supports_play_context(context) || context.direction != PacketDirection::ServerToClient || (!tree && packet.identifier != v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER)) {
        result.status = CommandEvidenceStatus::Limited;
        result.message = "No command evidence decoder for this packet context.";
        return result;
    }
    const auto decoded = decode_packet_structure(packet, context, {65536, 32, 4096, 128 * 1024});
    if (decoded.status != StructuredDecodeStatus::Complete) {
        result.status = decoded.status == StructuredDecodeStatus::Malformed ? CommandEvidenceStatus::Malformed : CommandEvidenceStatus::Limited;
        result.message = decoded.message;
        return result;
    }
    try {
        if (tree) {
            const auto& nodes = child(decoded.fields, "nodes").children;
            result.nodes = static_cast<size_t>(integer(child(nodes, "length")));
            if (!result.nodes || nodes.size() != result.nodes + 1) throw runtime_error("Invalid command node count.");
            result.root_index = index(child(decoded.fields, "rootIndex"), result.nodes);
            vector<int64_t> kinds;
            for (size_t number = 0; number < result.nodes; ++number) {
                const auto& fields = nodes[number + 1].children;
                const auto& flags = child(fields, "flags").children;
                const auto kind = integer(child(flags, "command_node_type"));
                if (kind < 0 || kind > 2 || integer(child(flags, "unused")) || (kind != 2 && integer(child(flags, "has_custom_suggestions")))) throw runtime_error("Invalid command node flags.");
                kinds.push_back(kind);
                const auto& children = child(fields, "children").children;
                if (integer(child(children, "length")) != static_cast<int64_t>(children.size() - 1)) throw runtime_error("Invalid command child count.");
                for (size_t number = 1; number < children.size(); ++number) static_cast<void>(index(children[number], result.nodes));
                if (integer(child(flags, "has_redirect_node"))) static_cast<void>(index(child(fields, "redirectNode"), result.nodes));
            }
            if (kinds[result.root_index] != 0) throw runtime_error("Declared root is not a root command node.");
            const auto& children = child(nodes[result.root_index + 1].children, "children").children;
            vector<bool> seen(result.nodes);
            for (size_t number = 1; number < children.size(); ++number) {
                const auto root = index(children[number], result.nodes);
                if (kinds[root] != 1) throw runtime_error("Command root children must be literals.");
                if (seen[root]) continue;
                seen[root] = true;
                result.roots.push_back(text(child(child(nodes[root + 1].children, "extraNodeData").children, "name"), packet));
            }
            unique(result.roots);
            result.summary = to_string(result.nodes) + " nodes, " + to_string(result.roots.size()) + " roots, sha256=" + digest(packet.payload);
        } else {
            result.transaction_id = static_cast<int32_t>(integer(child(decoded.fields, "transactionId")));
            const auto start = integer(child(decoded.fields, "start")), length = integer(child(decoded.fields, "length"));
            if (start < 0 || length < 0 || start > std::numeric_limits<int32_t>::max() - length) throw runtime_error("Invalid autocomplete replacement range.");
            result.start = static_cast<int32_t>(start);
            result.length = static_cast<int32_t>(length);
            const auto& matches = child(decoded.fields, "matches").children;
            if (integer(child(matches, "length")) != static_cast<int64_t>(matches.size() - 1)) throw runtime_error("Invalid autocomplete match count.");
            for (size_t number = 1; number < matches.size(); ++number) result.suggestions.push_back(text(child(matches[number].children, "match"), packet));
            unique(result.suggestions);
        }
        result.status = CommandEvidenceStatus::Complete;
    } catch (const std::exception& error) {
        result.roots.clear();
        result.suggestions.clear();
        result.message = error.what();
    }
    return result;
}

bool command_evidence_matches(const CommandEvidence& evidence, const MinecraftPacket& packet) {
    return evidence.status == CommandEvidenceStatus::Complete && packet.identifier == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER && packet.payload.size() <= 128 * 1024 && evidence.summary == to_string(evidence.nodes) + " nodes, " + to_string(evidence.roots.size()) + " roots, sha256=" + digest(packet.payload);
}

string command_namespace(const string& command) {
    const auto colon = command.find(':');
    if (colon == string::npos || !colon || colon + 1 == command.size() || command.find(':', colon + 1) != string::npos) return {};
    for (size_t index = 0; index < colon; ++index) {
        const char value = command[index];
        if ((value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '_' || value == '-' || value == '.') continue;
        return {};
    }
    return command.substr(0, colon);
}

}
