// SPDX-License-Identifier: MPL-2.0

#include "control/PacketInspection.hpp"

#include "control/PacketHex.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "ui/localization/Localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

namespace m1tmc {

using std::byte;
using std::map;
using std::min;
using std::ostringstream;
using std::set;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HEX_PREVIEW_BYTES = 256;
constexpr size_t MAXIMUM_FIELD_DISPLAY_CHARACTERS = 256;
constexpr size_t MAXIMUM_DISPLAYED_FIELD_CHANGES = 32;

}

string packet_name(const MinecraftPacket& packet, const PacketContext& context) {
    return string(get_play_packet_name(packet.identifier, context).value_or("unknown"));
}

string describe_packet(const MinecraftPacket& packet, const PacketContext& context, const std::function<string(string_view)>& display_text) {
    ostringstream output;
    output << community_messages().text("cli.packet.name", {{"name", packet_name(packet, context)}});
    output << describe_packet_structure(decode_packet_structure(packet, context), packet.payload.size(), display_text);

    const auto preview = span(packet.payload).first(min(packet.payload.size(), MAXIMUM_HEX_PREVIEW_BYTES));
    const auto bytes = packet.payload.empty() ? "-" : encode_packet_hex(preview);

    if (packet.payload.size() > MAXIMUM_HEX_PREVIEW_BYTES) {
        output << community_messages().text("cli.packet.hex_limited", {{"bytes", bytes}});
    } else {
        output << community_messages().text("cli.packet.hex", {{"bytes", bytes}});
    }

    return output.str();
}

namespace {

string display(string_view value) {
    string bounded(value.substr(0, MAXIMUM_FIELD_DISPLAY_CHARACTERS));

    if (value.size() > MAXIMUM_FIELD_DISPLAY_CHARACTERS) {
        bounded += "...";
    }

    return nlohmann::json(bounded).dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
}

const char* decode_status(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete:
            return "complete";
        case StructuredDecodeStatus::Partial:
            return "partial";
        case StructuredDecodeStatus::Malformed:
            return "malformed";
        default:
            return "unknown";
    }
}

bool collect_leaf_fields(const vector<PacketField>& fields, const string& prefix, map<string, const PacketField*>& leaves) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        const bool data = field.type == "pstring" ||
            field.type.ends_with(" / pstring") ||
            field.type == "buffer" ||
            field.type.ends_with(" / buffer") ||
            (field.encoding && field.encoding->kind == "string");

        if ((field.children.empty() || data) && !leaves.emplace(path, &field).second) {
            return false;
        }

        if (!collect_leaf_fields(field.children, path, leaves)) {
            return false;
        }
    }

    return true;
}

const PacketField* find_field(const map<string, const PacketField*>& fields, const string& path) {
    const auto found = fields.find(path);

    if (found == fields.end()) {
        return nullptr;
    }

    return found->second;
}

bool same_encoding(const PacketField& left, const PacketField& right, span<const byte> left_bytes, span<const byte> right_bytes) {
    if (left.encoding && right.encoding && (left.encoding->bits || right.encoding->bits)) {
        return true;
    }

    if (left.length != right.length ||
        left.offset > left_bytes.size() ||
        left.length > left_bytes.size() - left.offset ||
        right.offset > right_bytes.size() ||
        right.length > right_bytes.size() - right.offset) {
        return false;
    }

    return std::equal(left_bytes.begin() + left.offset, left_bytes.begin() + left.offset + left.length, right_bytes.begin() + right.offset);
}

void print_field(ostringstream& output, const PacketField* field) {
    if (!field) {
        output << community_messages().text("cli.packet.absent");
        return;
    }

    output << display(field->value) << " [" << display(field->type) << ", @" << field->offset << '+' << field->length << ']';
}

}

string compare_packet_fields(const MinecraftPacket& left, const PacketContext& left_context, const MinecraftPacket& right, const PacketContext& right_context) {
    ostringstream output;

    if (left_context.protocol_version != right_context.protocol_version ||
        left_context.state != right_context.state ||
        left_context.direction != right_context.direction ||
        left.identifier != right.identifier) {
        output << community_messages().text("cli.packet.context_differs");

        return output.str();
    }

    const auto left_decode = decode_packet_structure(left, left_context);
    const auto right_decode = decode_packet_structure(right, right_context);

    if (left_decode.status != StructuredDecodeStatus::Complete || right_decode.status != StructuredDecodeStatus::Complete) {
        output << community_messages().text("cli.packet.decode_unavailable", {
            {"left", decode_status(left_decode.status)},
            {"right", decode_status(right_decode.status)}
        });

        if (!left_decode.message.empty()) {
            output << community_messages().text("cli.packet.left_decode", {{"message", display(left_decode.message)}});
        }

        if (!right_decode.message.empty()) {
            output << community_messages().text("cli.packet.right_decode", {{"message", display(right_decode.message)}});
        }

        return output.str();
    }

    map<string, const PacketField*> left_fields;
    map<string, const PacketField*> right_fields;

    if (!collect_leaf_fields(left_decode.fields, "", left_fields) || !collect_leaf_fields(right_decode.fields, "", right_fields)) {
        output << community_messages().text("cli.packet.ambiguous");

        return output.str();
    }

    set<string> paths;

    for (const auto& [path, field] : left_fields) {
        paths.insert(path);
    }

    for (const auto& [path, field] : right_fields) {
        paths.insert(path);
    }

    size_t changes = 0;
    output << community_messages().text("cli.packet.fields");

    for (const auto& path : paths) {
        const PacketField* before = find_field(left_fields, path);
        const PacketField* after = find_field(right_fields, path);
        const bool same_value = before && after && before->type == after->type && before->value == after->value;

        if (same_value && same_encoding(*before, *after, left.payload, right.payload)) {
            continue;
        }

        ++changes;

        if (changes > MAXIMUM_DISPLAYED_FIELD_CHANGES) {
            continue;
        }

        output << display(path) << ": ";
        print_field(output, before);
        output << " -> ";
        print_field(output, after);

        if (same_value) {
            output << community_messages().text("cli.packet.encoding_changed");
        }

        output << '\n';
    }

    output << community_messages().text("cli.packet.changed_fields", {}, changes);

    return output.str();
}

}
