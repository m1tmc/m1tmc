// SPDX-License-Identifier: MPL-2.0

#include "research/CommandEvidence.hpp"

#include "codec/Hex.hpp"
#include "codec/PacketReader.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::int64_t;
using std::runtime_error;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr StructuredDecodeLimits COMMAND_TREE_LIMITS{.nodes = 65536, .depth = 32, .entries = 4096, .packet_bytes = 128 * 1024};

const PacketField& find_field(const vector<PacketField>& fields, string_view name) {
    const auto found = std::ranges::find(fields, name, &PacketField::name);
    if (found == fields.end()) {
        throw runtime_error("Missing command field.");
    }
    return *found;
}

int64_t read_integer(const PacketField& field) {
    if (!field.integer) {
        throw runtime_error("Missing command integer.");
    }
    return *field.integer;
}

size_t read_node_index(const PacketField& field, size_t count) {
    const auto value = read_integer(field);
    if (value < 0 || static_cast<size_t>(value) >= count) {
        throw runtime_error("Command node reference is outside the received tree.");
    }
    return static_cast<size_t>(value);
}

string read_text(const PacketField& field, const MinecraftPacket& packet) {
    if (field.offset > packet.payload.size() || field.length > packet.payload.size() - field.offset) {
        throw runtime_error("Command string range exceeds the packet.");
    }
    PacketReader reader(span<const byte>(packet.payload).subspan(field.offset, field.length));
    const auto value = reader.read_string(packet.payload.size());
    if (!value || reader.has_remaining_data()) {
        throw runtime_error("Invalid command string envelope.");
    }
    return *value;
}

string payload_digest(const vector<byte>& payload) {
    const auto digest = sha256_digest(payload);
    if (!digest) {
        throw runtime_error("Could not fingerprint the command payload.");
    }
    string result;
    append_hex(result, *digest);
    return result;
}

void sort_unique(vector<string>& values) {
    std::ranges::sort(values);
    const auto duplicates = std::ranges::unique(values);
    values.erase(duplicates.begin(), duplicates.end());
}

string tree_summary(const CommandEvidence& evidence, const MinecraftPacket& packet) {
    return to_string(evidence.nodes) + " nodes, " + to_string(evidence.roots.size()) + " roots, sha256=" + payload_digest(packet.payload);
}

int64_t validate_node(const PacketField& node, size_t node_count) {
    const auto& fields = node.children;
    const auto& flags = find_field(fields, "flags").children;
    const auto kind = read_integer(find_field(flags, "command_node_type"));
    const auto unused = read_integer(find_field(flags, "unused"));
    const auto custom_suggestions = read_integer(find_field(flags, "has_custom_suggestions"));
    if (kind < 0 || kind > 2 || unused != 0 || (kind != 2 && custom_suggestions != 0)) {
        throw runtime_error("Invalid command node flags.");
    }
    const auto& children = find_field(fields, "children").children;
    if (read_integer(find_field(children, "length")) != static_cast<int64_t>(children.size() - 1)) {
        throw runtime_error("Invalid command child count.");
    }
    for (size_t index = 1; index < children.size(); ++index) {
        static_cast<void>(read_node_index(children[index], node_count));
    }
    if (read_integer(find_field(flags, "has_redirect_node")) != 0) {
        static_cast<void>(read_node_index(find_field(fields, "redirectNode"), node_count));
    }
    return kind;
}

void read_command_tree(CommandEvidence& result, const StructuredPacket& decoded, const MinecraftPacket& packet) {
    const auto& nodes = find_field(decoded.fields, "nodes").children;
    result.nodes = static_cast<size_t>(read_integer(find_field(nodes, "length")));
    if (result.nodes == 0 || nodes.size() != result.nodes + 1) {
        throw runtime_error("Invalid command node count.");
    }
    result.root_index = read_node_index(find_field(decoded.fields, "rootIndex"), result.nodes);
    vector<int64_t> kinds;
    for (size_t index = 0; index < result.nodes; ++index) {
        kinds.push_back(validate_node(nodes[index + 1], result.nodes));
    }
    if (kinds[result.root_index] != 0) {
        throw runtime_error("Declared root is not a root command node.");
    }
    const auto& root_fields = nodes[result.root_index + 1].children;
    const auto& children = find_field(root_fields, "children").children;
    vector<bool> seen(result.nodes);
    for (size_t index = 1; index < children.size(); ++index) {
        const auto child_index = read_node_index(children[index], result.nodes);
        if (kinds[child_index] != 1) {
            throw runtime_error("Command root children must be literals.");
        }
        if (seen[child_index]) {
            continue;
        }
        seen[child_index] = true;
        const auto& literal_fields = nodes[child_index + 1].children;
        const auto& extra_fields = find_field(literal_fields, "extraNodeData").children;
        result.roots.push_back(read_text(find_field(extra_fields, "name"), packet));
    }
    sort_unique(result.roots);
    result.summary = tree_summary(result, packet);
}

void read_suggestions(CommandEvidence& result, const StructuredPacket& decoded, const MinecraftPacket& packet) {
    const auto transaction = std::ranges::find(decoded.fields, "transactionId", &PacketField::name);
    if (transaction == decoded.fields.end()) {
        const auto& matches = find_field(decoded.fields, "matches").children;
        if (read_integer(find_field(matches, "length")) != static_cast<int64_t>(matches.size() - 1)) {
            throw runtime_error("Invalid autocomplete match count.");
        }
        for (size_t index = 1; index < matches.size(); ++index) {
            result.suggestions.push_back(read_text(matches[index], packet));
        }
        sort_unique(result.suggestions);
        return;
    }
    result.transaction_id = static_cast<int32_t>(read_integer(find_field(decoded.fields, "transactionId")));
    const auto start = read_integer(find_field(decoded.fields, "start"));
    const auto length = read_integer(find_field(decoded.fields, "length"));
    if (start < 0 || length < 0 || start > std::numeric_limits<int32_t>::max() - length) {
        throw runtime_error("Invalid autocomplete replacement range.");
    }
    result.start = static_cast<int32_t>(start);
    result.length = static_cast<int32_t>(length);
    const auto& matches = find_field(decoded.fields, "matches").children;
    if (read_integer(find_field(matches, "length")) != static_cast<int64_t>(matches.size() - 1)) {
        throw runtime_error("Invalid autocomplete match count.");
    }
    for (size_t index = 1; index < matches.size(); ++index) {
        result.suggestions.push_back(read_text(find_field(matches[index].children, "match"), packet));
    }
    sort_unique(result.suggestions);
}

}

CommandEvidence decode_command_evidence(const MinecraftPacket& packet, const PacketContext& context) {
    CommandEvidence result;
    const bool tree = is_play_packet(packet.identifier, "declare_commands", context);
    const bool suggestions = is_play_packet(packet.identifier, "tab_complete", context);
    if (context.direction != PacketDirection::ServerToClient || (!tree && !suggestions)) {
        result.status = CommandEvidenceStatus::Limited;
        result.message = "No command evidence decoder for this packet context.";
        return result;
    }
    const auto decoded = decode_packet_structure(packet, context, COMMAND_TREE_LIMITS);
    if (decoded.status != StructuredDecodeStatus::Complete) {
        result.status = CommandEvidenceStatus::Limited;
        if (decoded.status == StructuredDecodeStatus::Malformed) {
            result.status = CommandEvidenceStatus::Malformed;
        }
        result.message = decoded.message;
        return result;
    }
    try {
        if (tree) {
            read_command_tree(result, decoded, packet);
        } else {
            read_suggestions(result, decoded, packet);
        }
        result.status = CommandEvidenceStatus::Complete;
    } catch (const std::exception& error) {
        result.roots.clear();
        result.suggestions.clear();
        result.message = error.what();
    }
    return result;
}

bool command_evidence_matches(const CommandEvidence& evidence, const MinecraftPacket& packet, const PacketContext& context) {
    if (evidence.status != CommandEvidenceStatus::Complete || context.direction != PacketDirection::ServerToClient ||
        !is_play_packet(packet.identifier, "declare_commands", context)) {
        return false;
    }
    return packet.payload.size() <= COMMAND_TREE_LIMITS.packet_bytes && evidence.summary == tree_summary(evidence, packet);
}

string command_namespace(const string& command) {
    const auto colon = command.find(':');
    if (colon == string::npos || colon == 0 || colon + 1 == command.size() || command.find(':', colon + 1) != string::npos) {
        return {};
    }
    for (size_t index = 0; index < colon; ++index) {
        const char character = command[index];
        const bool letter = character >= 'a' && character <= 'z';
        const bool digit = character >= '0' && character <= '9';
        if (!letter && !digit && character != '_' && character != '-' && character != '.') {
            return {};
        }
    }
    return command.substr(0, colon);
}

}
