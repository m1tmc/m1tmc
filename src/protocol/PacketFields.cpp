// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketFieldCapabilities.hpp"

#include "ui/localization/Localization.hpp"

#include <bit>
#include <sstream>

namespace m1tmc {

using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::vector;

namespace {

void locate_field(span<const PacketField> fields, string_view requested, const string& prefix, const PacketField*& found, bool& ambiguous) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);

        if (path == requested) {
            if (found) {
                ambiguous = true;
            }

            found = &field;
        }

        locate_field(field.children, requested, path, found, ambiguous);
    }
}

void format_fields(ostringstream& text, const vector<PacketField>& fields, size_t depth, const string& prefix, const std::function<string(string_view)>& display_text) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        ostringstream row;
        row << string(depth * 2, ' ') << path << ": " << field.value << " [" << field.type << ", @" << field.offset << "+" << field.length << "]\n";
        const auto line = row.str();
        text << (display_text ? display_text(line) : line);

        format_fields(text, field.children, depth + 1, path, display_text);
    }
}

string_view structure_message(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete:
            return "cli.packet.structure_complete";
        case StructuredDecodeStatus::Partial:
            return "cli.packet.structure_partial";
        case StructuredDecodeStatus::Malformed:
            return "cli.packet.structure_malformed";
        default:
            return "cli.packet.structure_unknown";
    }
}

}

string describe_packet_structure(const StructuredPacket& decoded, size_t payload_size, const std::function<string(string_view)>& display_text, bool include_ranges) {
    ostringstream text;
    text << community_messages().text(structure_message(decoded.status), {
        {"consumed", std::to_string(decoded.consumed)},
        {"bytes", std::to_string(payload_size)}
    });

    if (!decoded.message.empty()) {
        text << (display_text ? display_text(decoded.message) : decoded.message) << '\n';
    }

    if (include_ranges) {
        text << community_messages().text("cli.packet.ranges");
    }

    format_fields(text, decoded.fields, 0, {}, display_text);

    if (decoded.consumed < payload_size) {
        text << community_messages().text("cli.packet.undecoded", {
            {"offset", std::to_string(decoded.consumed)},
            {"bytes", std::to_string(payload_size - decoded.consumed)}
        });
    }

    return text.str();
}

const PacketField* find_field_in_anonymous_groups(span<const PacketField> fields, string_view name) {
    for (const auto& field : fields) {
        if (field.name == name) {
            return &field;
        }

        if (field.name != "anonymous") {
            continue;
        }

        if (const auto* nested = find_field_in_anonymous_groups(field.children, name)) {
            return nested;
        }
    }

    return nullptr;
}

string packet_field_path(string_view prefix, string_view name) {
    if (prefix.empty()) {
        return string(name);
    }

    string path(prefix);

    if (!name.starts_with('[')) {
        path += '.';
    }

    path += name;

    return path;
}

std::expected<const PacketField*, string> find_packet_field(span<const PacketField> fields, string_view path) {
    const PacketField* field = nullptr;
    bool ambiguous = false;
    locate_field(fields, path, {}, field, ambiguous);

    if (ambiguous) {
        return std::unexpected("Field path is ambiguous.");
    }

    if (!field) {
        return std::unexpected("Field path does not exist; use the exact path shown in inspection.");
    }

    return field;
}

std::optional<string> packet_exact_integer_text(const PacketField& field) {
    const auto& encoding = field.read_encoding ? field.read_encoding : field.encoding;

    if (!encoding || !field.integer || !packet_field_has_exact_integer(*encoding)) {
        return std::nullopt;
    }

    if (encoding->kind == "u64" || encoding->kind == "packed_u") {
        return std::to_string(std::bit_cast<std::uint64_t>(*field.integer));
    }

    return std::to_string(*field.integer);
}

bool same_packet_field_layout(const vector<PacketField>& before, const vector<PacketField>& after) {
    if (before.size() != after.size()) {
        return false;
    }

    for (size_t index = 0; index < before.size(); ++index) {
        const auto& original = before[index];
        const auto& edited = after[index];

        if (
            original.name != edited.name ||
            original.type != edited.type ||
            !same_packet_field_layout(original.children, edited.children)
        ) {
            return false;
        }
    }

    return true;
}

}
