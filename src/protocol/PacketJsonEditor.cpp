// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketJsonEditor.hpp"

#include "protocol/PacketFieldEditor.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <map>
#include <set>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::copy;
using std::count_if;
using std::exception;
using std::expected;
using std::map;
using std::runtime_error;
using std::set;
using std::size_t;
using std::stable_sort;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::unexpected;
using std::vector;

namespace {

constexpr StructuredDecodeLimits JSON_LIMITS{.nodes = 262144, .depth = 64, .entries = 65536};
constexpr size_t MAXIMUM_PAYLOAD_BYTES = 65536;
constexpr size_t MAXIMUM_JSON_BYTES = 4194304;
constexpr int MAXIMUM_JSON_DEPTH = 256;

struct FieldChange {
    string path;
    PacketFieldEncoding encoding;
    string value;
};

void check(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

string_view field_kind(const PacketField& field) {
    const size_t separator = field.type.rfind(" / ");

    if (separator == string::npos) {
        return field.type;
    }

    return string_view(field.type).substr(separator + 3);
}

vector<string> object_field_names(const vector<PacketField>& fields, bool flags) {
    set<string> reserved;

    for (const auto& field : fields) {
        reserved.insert(field.name);
    }

    set<string> used;
    vector<string> names;

    for (const auto& field : fields) {
        if (flags && fields.size() > 1 && field.name == "raw") {
            names.emplace_back();
            continue;
        }

        string name = field.name;

        for (size_t suffix = 2; used.contains(name); ++suffix) {
            name = field.name + "#" + to_string(suffix);
            while (reserved.contains(name)) {
                name = field.name + "#" + to_string(++suffix);
            }
        }

        used.insert(name);
        names.push_back(name);
    }

    return names;
}

json object_value(const vector<PacketField>& fields, const vector<byte>& payload, bool flags = false);

string string_value(const PacketFieldEncoding& encoding, const vector<byte>& payload) {
    check(encoding.offset <= payload.size() && encoding.length <= payload.size() - encoding.offset, "Invalid string byte range.");

    size_t position = encoding.offset;
    const size_t end = position + encoding.length;

    while (position < end) {
        const unsigned int prefix_byte = to_integer<unsigned int>(payload[position++]);

        if ((prefix_byte & 128) == 0) {
            break;
        }
    }

    string text;

    for (; position < end; ++position) {
        text += static_cast<char>(to_integer<unsigned char>(payload[position]));
    }

    return text;
}

json buffer_value(const PacketField& field, const vector<byte>& payload) {
    check(field.offset <= payload.size() && field.length <= payload.size() - field.offset, "Invalid buffer byte range.");

    constexpr string_view digits = "0123456789abcdef";
    string hex;

    for (size_t position = field.offset; position < field.offset + field.length; ++position) {
        const unsigned int value = to_integer<unsigned int>(payload[position]);
        hex += digits[value >> 4];
        hex += digits[value & 15];
    }

    return json{{"hex", hex}};
}

bool has_object_value(const PacketField& field, string_view kind) {
    return !field.children.empty() ||
        kind == "container" ||
        kind == "bitflags" ||
        kind == "bitfield" ||
        kind == "option";
}

json field_value(const PacketField& field, const vector<byte>& payload) {
    const string_view kind = field_kind(field);
    check(!field.type.contains("NBT "), "Use the NBT document editor for this packet.");

    if (kind == "array") {
        auto value = json::array();

        for (const auto& child : field.children) {
            if (child.name != "length") {
                value.push_back(field_value(child, payload));
            }
        }

        return value;
    }

    if (kind == "buffer") {
        return buffer_value(field, payload);
    }

    if (field.encoding && field.encoding->kind == "string") {
        return string_value(*field.encoding, payload);
    }

    if (has_object_value(field, kind)) {
        return object_value(field.children, payload, kind == "bitflags");
    }

    if (kind == "void") {
        return nullptr;
    }

    if (kind == "bool" || (field.encoding && field.encoding->kind == "bit")) {
        return field.integer.value_or(0) != 0;
    }

    if (field.encoding && field.encoding->kind == "UUID") {
        return field.value;
    }

    if (field.encoding && !field.encoding->choices.empty() && field.integer) {
        return *field.integer;
    }

    const auto number = json::parse(field.value, nullptr, false);

    if (number.is_number()) {
        return number;
    }

    return field.value;
}

json object_value(const vector<PacketField>& fields, const vector<byte>& payload, bool flags) {
    auto value = json::object();
    const auto names = object_field_names(fields, flags);

    for (size_t index = 0; index < fields.size(); ++index) {
        if (!names[index].empty()) {
            value[names[index]] = field_value(fields[index], payload);
        }
    }

    return value;
}

void collect_object_changes(const vector<PacketField>& fields, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes, bool flags = false);
void collect_field_changes(const PacketField& field, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes);

void collect_array_changes(const PacketField& field, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes) {
    const size_t count = static_cast<size_t>(count_if(field.children.begin(), field.children.end(), [](const auto& child) {
        return child.name != "length";
    }));

    check(value.is_array() && value.size() == count, path + ": keep the existing array size.");

    size_t index = 0;

    for (const auto& child : field.children) {
        if (child.name == "length") {
            continue;
        }

        collect_field_changes(child, value[index], payload, path + "[" + to_string(index) + "]", changes);
        ++index;
    }
}

void check_scalar_type(const PacketFieldEncoding& encoding, const json& value, const json& original, const string& path) {
    const string& kind = encoding.kind;

    if (kind == "bool" || kind == "bit") {
        check(value.is_boolean(), path + ": expected true or false.");
    } else if (kind == "f32" || kind == "f64") {
        check(value.is_number() || (value.is_string() && value == original), path + ": expected a finite number.");
    } else if (kind == "UUID" || kind == "string") {
        check(value.is_string(), path + ": expected a string.");
    } else {
        check(value.is_number_integer() || (!encoding.choices.empty() && value.is_string()), path + ": expected an integer or a known enum name.");
    }
}

void collect_field_changes(const PacketField& field, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes) {
    const string_view kind = field_kind(field);

    if (kind == "array") {
        collect_array_changes(field, value, payload, path, changes);
        return;
    }

    const bool encoded_string = field.encoding && field.encoding->kind == "string";

    if (kind != "buffer" && has_object_value(field, kind) && !encoded_string) {
        collect_object_changes(field.children, value, payload, path, changes, kind == "bitflags");
        return;
    }

    const auto original = field_value(field, payload);

    if (!field.encoding || kind == "buffer") {
        check(value == original, path + ": this structural or opaque value is read-only.");
        return;
    }

    const auto& encoding = *field.encoding;
    check_scalar_type(encoding, value, original, path);

    if (value == original) {
        return;
    }

    string encoded;

    if (encoding.kind == "UUID" || (!encoding.choices.empty() && value.is_string())) {
        encoded = value.get<string>();
    } else {
        encoded = value.dump();
    }

    changes.push_back({path, encoding, encoded});
}

void collect_object_changes(const vector<PacketField>& fields, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes, bool flags) {
    const auto names = object_field_names(fields, flags);
    const size_t count = static_cast<size_t>(count_if(names.begin(), names.end(), [](const auto& name) {
        return !name.empty();
    }));
    const string label = path.empty() ? "Packet" : path;

    check(value.is_object() && value.size() == count, label + ": keep the existing field names.");

    for (size_t index = 0; index < fields.size(); ++index) {
        if (names[index].empty()) {
            continue;
        }

        check(value.contains(names[index]), label + ": missing field " + names[index] + ".");

        const string child_path = path.empty() ? names[index] : path + "." + names[index];
        collect_field_changes(fields[index], value.at(names[index]), payload, child_path, changes);
    }
}

StructuredPacket editable_structure(const MinecraftPacket& packet, const PacketContext& context) {
    check(packet.payload.size() <= MAXIMUM_PAYLOAD_BYTES, "Packet JSON editing is limited to 64 KiB drafts.");

    auto decoded = decode_packet_structure(packet, context, JSON_LIMITS);
    check(decoded.status == StructuredDecodeStatus::Complete, "Packet JSON requires a fully decoded layout; this packet is partial, unknown or malformed.");

    return decoded;
}

json parse_packet_json(string_view text) {
    check(text.size() <= MAXIMUM_JSON_BYTES, "Packet JSON exceeds 4 MiB.");

    map<int, set<string>> names;

    return json::parse(text, [&names](int depth, json::parse_event_t event, json& value) {
        check(depth <= MAXIMUM_JSON_DEPTH, "JSON nesting exceeds 256 levels.");

        if (event == json::parse_event_t::object_start) {
            names[depth + 1].clear();
        }

        if (event == json::parse_event_t::key) {
            check(names[depth].insert(value.get<string>()).second, "Repeated JSON field names are not allowed in packet JSON.");
        }

        return true;
    });
}

void apply_field_changes(vector<byte>& payload, vector<FieldChange>& changes) {
    stable_sort(changes.begin(), changes.end(), [](const auto& left, const auto& right) {
        return left.encoding.offset > right.encoding.offset;
    });

    for (const auto& change : changes) {
        const auto& encoding = change.encoding;
        const auto bytes = encode_packet_field_value(encoding, change.value, payload);

        if (!bytes) {
            throw runtime_error(change.path + ": " + bytes.error());
        }

        check(payload.size() - encoding.length + bytes->size() <= MAXIMUM_PAYLOAD_BYTES, "Edited packet exceeds the 64 KiB draft limit.");

        if (bytes->size() == encoding.length) {
            copy(bytes->begin(), bytes->end(), payload.begin() + encoding.offset);
        } else {
            payload.erase(payload.begin() + encoding.offset, payload.begin() + encoding.offset + encoding.length);
            payload.insert(payload.begin() + encoding.offset, bytes->begin(), bytes->end());
        }
    }
}

}

expected<string, string> read_packet_json(const MinecraftPacket& packet, const PacketContext& context) {
    try {
        const auto decoded = editable_structure(packet, context);
        const string text = object_value(decoded.fields, packet.payload).dump(2, ' ', true);

        check(text.size() <= MAXIMUM_JSON_BYTES, "Packet JSON exceeds 4 MiB.");

        return text;
    } catch (const exception& error) {
        return unexpected(string("Packet JSON: ") + error.what());
    }
}

expected<vector<byte>, string> edit_packet_json(const MinecraftPacket& packet, const PacketContext& context, string_view text) {
    try {
        const auto decoded = editable_structure(packet, context);

        vector<FieldChange> changes;
        collect_object_changes(decoded.fields, parse_packet_json(text), packet.payload, {}, changes);

        auto payload = packet.payload;
        apply_field_changes(payload, changes);

        const auto checked = decode_packet_structure({packet.identifier, payload}, context, JSON_LIMITS);
        check(
            checked.status == StructuredDecodeStatus::Complete &&
            same_packet_field_layout(decoded.fields, checked.fields),
            "Edit changes the packet layout or makes it undecodable; the draft was not changed."
        );

        return payload;
    } catch (const exception& error) {
        return unexpected(string("Packet JSON: ") + error.what());
    }
}

}
