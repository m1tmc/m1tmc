// SPDX-License-Identifier: MPL-2.0

#include "protocol/StructuredPacketDecoder.hpp"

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

void format_fields(ostringstream& text, const vector<PacketField>& fields, size_t depth, const string& prefix = {}) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        text << string(depth * 2, ' ') << path << ": " << field.value << " [" << field.type << ", @" << field.offset << "+" << field.length << "]\n";
        format_fields(text, field.children, depth + 1, path);
    }
}

string_view decode_status_description(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete:
            return "fully decoded layout";
        case StructuredDecodeStatus::Partial:
            return "partially decoded";
        case StructuredDecodeStatus::Malformed:
            return "malformed layout";
        default:
            return "unknown layout";
    }
}

}

string describe_packet_structure(const StructuredPacket& decoded, size_t payload_size) {
    ostringstream text;
    text << "Structure: " << decode_status_description(decoded.status) << " (" << decoded.consumed << '/' << payload_size << " bytes consumed)\n";

    if (!decoded.message.empty()) {
        text << decoded.message << '\n';
    }

    text << "Ranges: @payload offset + byte count; packed fields may overlap.\n";
    format_fields(text, decoded.fields, 0);

    if (decoded.consumed < payload_size) {
        text << "Undecoded bytes: @" << decoded.consumed << '+' << payload_size - decoded.consumed << '\n';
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
