#include "protocol/PacketJsonEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::set;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::unexpected;
using std::vector;

namespace {

constexpr StructuredDecodeLimits JSON_LIMITS{262144, 64, 65536};

struct FieldChange {
    string path;
    PacketFieldEncoding encoding;
    string value;
};

void check(bool condition, const string& message) {
    if (!condition) throw std::runtime_error(message);
}

string_view kind(const PacketField& field) {
    const auto separator = field.type.rfind(" / ");
    return separator == string::npos ? string_view(field.type) : string_view(field.type).substr(separator + 3);
}

vector<string> keys(const vector<PacketField>& fields, bool flags) {
    set<string> reserved, used;
    for (const auto& field : fields) reserved.insert(field.name);
    vector<string> result;
    for (const auto& field : fields) {
        if (flags && fields.size() > 1 && field.name == "raw") { result.emplace_back(); continue; }
        string key = field.name;
        for (size_t suffix = 2; used.contains(key); ++suffix) {
            key = field.name + "#" + to_string(suffix);
            while (reserved.contains(key)) key = field.name + "#" + to_string(++suffix);
        }
        used.insert(key);
        result.push_back(key);
    }
    return result;
}

json object_value(const vector<PacketField>& fields, const vector<byte>& payload, bool flags = false);

json field_value(const PacketField& field, const vector<byte>& payload) {
    const auto type = kind(field);
    check(!field.type.contains("NBT "), "Use the NBT document editor for this packet.");
    if (type == "array") {
        auto result = json::array();
        for (const auto& child : field.children) if (child.name != "length") result.push_back(field_value(child, payload));
        return result;
    }
    if (type == "buffer") {
        check(field.offset <= payload.size() && field.length <= payload.size() - field.offset, "Invalid buffer byte range.");
        string hex;
        constexpr string_view digits = "0123456789abcdef";
        for (size_t index = field.offset; index < field.offset + field.length; ++index) {
            const auto value = to_integer<unsigned int>(payload[index]);
            hex += digits[value >> 4];
            hex += digits[value & 15];
        }
        return json{{"hex", hex}};
    }
    if (field.encoding && field.encoding->kind == "string") {
        const auto& encoding = *field.encoding;
        check(encoding.offset <= payload.size() && encoding.length <= payload.size() - encoding.offset, "Invalid string byte range.");
        size_t start = encoding.offset;
        const size_t end = start + encoding.length;
        while (start < end && (to_integer<unsigned int>(payload[start++]) & 128)) {}
        string value;
        for (; start < end; ++start) value += static_cast<char>(to_integer<unsigned char>(payload[start]));
        return value;
    }
    if (!field.children.empty() || type == "container" || type == "bitflags" || type == "bitfield" || type == "option") return object_value(field.children, payload, type == "bitflags");
    if (type == "void") return nullptr;
    if (type == "bool" || (field.encoding && field.encoding->kind == "bit")) return field.integer.value_or(0) != 0;
    if (field.encoding && field.encoding->kind == "UUID") return field.value;
    if (field.encoding && !field.encoding->choices.empty() && field.integer) return *field.integer;
    const auto number = json::parse(field.value, nullptr, false);
    if (number.is_number()) return number;
    return field.value;
}

json object_value(const vector<PacketField>& fields, const vector<byte>& payload, bool flags) {
    auto result = json::object();
    const auto names = keys(fields, flags);
    for (size_t index = 0; index < fields.size(); ++index) if (!names[index].empty()) result[names[index]] = field_value(fields[index], payload);
    return result;
}

void collect_object(const vector<PacketField>& fields, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes, bool flags = false);

void collect_field(const PacketField& field, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes) {
    const auto type = kind(field);
    if (type == "array") {
        const auto count = static_cast<size_t>(std::count_if(field.children.begin(), field.children.end(), [](const auto& child) { return child.name != "length"; }));
        check(value.is_array() && value.size() == count, path + ": keep the existing array size.");
        size_t index = 0;
        for (const auto& child : field.children) if (child.name != "length") {
            collect_field(child, value[index], payload, path + "[" + to_string(index) + "]", changes);
            ++index;
        }
        return;
    }
    if (type != "buffer" && (!field.children.empty() || type == "container" || type == "bitflags" || type == "bitfield" || type == "option") && (!field.encoding || field.encoding->kind != "string")) {
        collect_object(field.children, value, payload, path, changes, type == "bitflags");
        return;
    }
    const auto original = field_value(field, payload);
    if (!field.encoding || type == "buffer") { check(value == original, path + ": this structural or opaque value is read-only."); return; }
    const auto& encoding = *field.encoding;
    const auto& encoding_kind = encoding.kind;
    string encoded;
    if (encoding_kind == "bool" || encoding_kind == "bit") check(value.is_boolean(), path + ": expected true or false.");
    else if (encoding_kind == "f32" || encoding_kind == "f64") check(value.is_number() || (value.is_string() && value == original), path + ": expected a finite number.");
    else if (encoding_kind == "UUID" || encoding_kind == "string") check(value.is_string(), path + ": expected a string.");
    else check(value.is_number_integer() || (!encoding.choices.empty() && value.is_string()), path + ": expected an integer or a known enum name.");
    if (value == original) return;
    if (encoding_kind == "UUID" || (!encoding.choices.empty() && value.is_string())) encoded = value.get<string>();
    else encoded = value.dump();
    changes.push_back({path, encoding, encoded});
}

void collect_object(const vector<PacketField>& fields, const json& value, const vector<byte>& payload, const string& path, vector<FieldChange>& changes, bool flags) {
    const auto names = keys(fields, flags);
    const auto count = static_cast<size_t>(std::count_if(names.begin(), names.end(), [](const auto& name) { return !name.empty(); }));
    check(value.is_object() && value.size() == count, (path.empty() ? "Packet" : path) + ": keep the existing field names.");
    for (size_t index = 0; index < fields.size(); ++index) if (!names[index].empty()) {
        check(value.contains(names[index]), (path.empty() ? "Packet" : path) + ": missing field " + names[index] + ".");
        collect_field(fields[index], value.at(names[index]), payload, path.empty() ? names[index] : path + "." + names[index], changes);
    }
}

bool same_shape(const vector<PacketField>& before, const vector<PacketField>& after) {
    if (before.size() != after.size()) return false;
    for (size_t index = 0; index < before.size(); ++index) {
        if (before[index].name != after[index].name || before[index].type != after[index].type || !same_shape(before[index].children, after[index].children)) return false;
    }
    return true;
}

StructuredPacket structure(const MinecraftPacket& packet, const PacketContext& context) {
    check(packet.payload.size() <= 65536, "Packet JSON editing is limited to 64 KiB drafts.");
    auto decoded = decode_packet_structure(packet, context, JSON_LIMITS);
    check(decoded.status == StructuredDecodeStatus::Complete, "Packet JSON requires a fully decoded layout; this packet is partial, unknown or malformed.");
    return decoded;
}

json parse(string_view text) {
    check(text.size() <= 4194304, "Packet JSON exceeds 4 MiB.");
    std::map<int, set<string>> names;
    return json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
        check(depth <= 256, "JSON nesting exceeds 256 levels.");
        if (event == json::parse_event_t::object_start) names[depth + 1].clear();
        if (event == json::parse_event_t::key) check(names[depth].insert(value.get<string>()).second, "Repeated JSON field names are not allowed in packet JSON.");
        return true;
    });
}

}

expected<string, string> read_packet_json(const MinecraftPacket& packet, const PacketContext& context) {
    try {
        const auto decoded = structure(packet, context);
        auto text = object_value(decoded.fields, packet.payload).dump(2, ' ', true);
        check(text.size() <= 4194304, "Packet JSON exceeds 4 MiB.");
        return text;
    } catch (const std::exception& error) { return unexpected(string("Packet JSON: ") + error.what()); }
}

expected<vector<byte>, string> edit_packet_json(const MinecraftPacket& packet, const PacketContext& context, string_view text) {
    try {
        const auto decoded = structure(packet, context);
        vector<FieldChange> changes;
        collect_object(decoded.fields, parse(text), packet.payload, {}, changes);
        std::stable_sort(changes.begin(), changes.end(), [](const auto& left, const auto& right) { return left.encoding.offset > right.encoding.offset; });
        auto payload = packet.payload;
        for (const auto& change : changes) {
            const auto& encoding = change.encoding;
            const auto bytes = encode_packet_field_value(encoding, change.value, payload);
            check(bytes.has_value(), change.path + ": " + (bytes ? string{} : bytes.error()));
            check(payload.size() - encoding.length + bytes->size() <= 65536, "Edited packet exceeds the 64 KiB draft limit.");
            if (bytes->size() == encoding.length) std::copy(bytes->begin(), bytes->end(), payload.begin() + encoding.offset);
            else {
                payload.erase(payload.begin() + encoding.offset, payload.begin() + encoding.offset + encoding.length);
                payload.insert(payload.begin() + encoding.offset, bytes->begin(), bytes->end());
            }
        }
        const auto checked = decode_packet_structure({packet.identifier, payload}, context, JSON_LIMITS);
        check(checked.status == StructuredDecodeStatus::Complete && same_shape(decoded.fields, checked.fields), "Edit changes the packet layout or makes it undecodable; the draft was not changed.");
        return payload;
    } catch (const std::exception& error) { return unexpected(string("Packet JSON: ") + error.what()); }
}

}
