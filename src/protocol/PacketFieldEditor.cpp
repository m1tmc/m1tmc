#include "protocol/PacketFieldEditor.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::expected;
using std::from_chars;
using std::int64_t;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::uint32_t;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

string_view trim(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

void locate(const vector<PacketField>& fields, string_view requested, const string& prefix, const PacketField*& found, bool& ambiguous) {
    for (const auto& field : fields) {
        const string path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        if (path == requested) {
            if (found) ambiguous = true;
            found = &field;
        }
        locate(field.children, requested, path, found, ambiguous);
    }
}

bool same_shape(const vector<PacketField>& before, const vector<PacketField>& after) {
    if (before.size() != after.size()) return false;
    for (size_t index = 0; index < before.size(); ++index) {
        if (before[index].name != after[index].name || before[index].type != after[index].type || !same_shape(before[index].children, after[index].children)) return false;
    }
    return true;
}

expected<uint64_t, string> integer_bits(string_view text, size_t bits, bool signed_value) {
    if (text.empty() || bits == 0 || bits > 64) return unexpected("Expected an integer.");
    const bool negative = text.front() == '-';
    if (negative) text.remove_prefix(1);
    if (negative && !signed_value) return unexpected("This field requires an unsigned integer.");
    int base = 10;
    if (text.starts_with("0x") || text.starts_with("0X")) { base = 16; text.remove_prefix(2); }
    uint64_t magnitude = 0;
    const auto parsed = from_chars(text.data(), text.data() + text.size(), magnitude, base);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return unexpected("Expected a decimal or 0x-prefixed integer within the field range.");
    const uint64_t maximum = signed_value ? (uint64_t{1} << (bits - 1)) - (negative ? 0 : 1) : bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
    if (magnitude > maximum) return unexpected("Integer is outside the field range.");
    return negative ? uint64_t{0} - magnitude : magnitude;
}

void append_fixed(vector<byte>& bytes, uint64_t value, size_t count) {
    for (size_t remaining = count; remaining > 0; --remaining) bytes.push_back(static_cast<byte>((value >> ((remaining - 1) * 8)) & 255));
}

void append_varint(vector<byte>& bytes, uint64_t value) {
    do {
        auto next = static_cast<unsigned int>(value & 127);
        value >>= 7;
        if (value) next |= 128;
        bytes.push_back(static_cast<byte>(next));
    } while (value);
}

expected<vector<byte>, string> encode_value(const PacketFieldEncoding& encoding, string_view value, const vector<byte>& payload) {
    vector<byte> bytes;
    const auto& kind = encoding.kind;
    if (kind == "string" || kind == "nbt_string") {
        const auto decoded = json::parse(value, nullptr, false);
        if (decoded.is_discarded() || !decoded.is_string()) return unexpected("Strings require JSON quotes, for example text=\"hello\".");
        const auto text = decoded.get<string>();
        if (text.size() > 65536) return unexpected("String exceeds the draft payload limit.");
        if (kind == "string") {
            append_varint(bytes, text.size());
            for (unsigned char character : text) bytes.push_back(static_cast<byte>(character));
        } else {
            bytes.resize(2);
            const auto unit = [&](uint32_t value) {
                if (value && value < 128) bytes.push_back(static_cast<byte>(value));
                else if (value < 2048) { bytes.push_back(static_cast<byte>(0xc0 | (value >> 6))); bytes.push_back(static_cast<byte>(0x80 | (value & 63))); }
                else { bytes.push_back(static_cast<byte>(0xe0 | (value >> 12))); bytes.push_back(static_cast<byte>(0x80 | ((value >> 6) & 63))); bytes.push_back(static_cast<byte>(0x80 | (value & 63))); }
            };
            for (size_t index = 0; index < text.size();) {
                const auto lead = static_cast<unsigned char>(text[index++]);
                const size_t extra = lead < 128 ? 0 : lead < 224 ? 1 : lead < 240 ? 2 : 3;
                uint32_t codepoint = extra ? lead & (0x7f >> extra) : lead;
                for (size_t part = 0; part < extra; ++part) codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[index++]) & 63);
                if (codepoint <= 0xffff) unit(codepoint);
                else { codepoint -= 0x10000; unit(0xd800 | (codepoint >> 10)); unit(0xdc00 | (codepoint & 1023)); }
            }
            const auto length = bytes.size() - 2;
            if (length > 65535) return unexpected("NBT string exceeds the unsigned-short byte length.");
            bytes[0] = static_cast<byte>(length >> 8);
            bytes[1] = static_cast<byte>(length & 255);
        }
        return bytes;
    }
    if (kind == "UUID") {
        if (value.size() != 36) return unexpected("Use a UUID in 8-4-4-4-12 hexadecimal format.");
        for (size_t index = 0; index < value.size();) {
            if (index == 8 || index == 13 || index == 18 || index == 23) {
                if (value[index++] != '-') return unexpected("Invalid UUID separator.");
                continue;
            }
            unsigned int number = 0;
            const auto parsed = from_chars(value.data() + index, value.data() + index + 2, number, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + index + 2) return unexpected("Invalid UUID hexadecimal digits.");
            bytes.push_back(static_cast<byte>(number));
            index += 2;
        }
        return bytes;
    }
    if (kind == "f32" || kind == "f64") {
        if (kind == "f32") {
            float number = 0;
            const auto parsed = from_chars(value.data(), value.data() + value.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !std::isfinite(number)) return unexpected("Expected a finite 32-bit floating-point number.");
            append_fixed(bytes, bit_cast<uint32_t>(number), 4);
        } else {
            double number = 0;
            const auto parsed = from_chars(value.data(), value.data() + value.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !std::isfinite(number)) return unexpected("Expected a finite 64-bit floating-point number.");
            append_fixed(bytes, bit_cast<uint64_t>(number), 8);
        }
        return bytes;
    }
    uint64_t encoded = 0;
    if (kind == "bool" || kind == "bit") {
        if (value != "true" && value != "false") return unexpected("Boolean fields accept true or false.");
        encoded = value == "true" ? 1 : 0;
    } else {
        string mapped;
        for (const auto& [number, label] : encoding.choices) if (value == label) { mapped = number; value = mapped; break; }
        const size_t bits = encoding.bits ? encoding.bits : kind == "varint" ? 32 : kind == "varlong" ? 64 : encoding.length * 8;
        const bool signed_value = kind == "packed_i" || kind == "varint" || kind == "varlong" || kind.starts_with('i');
        const auto parsed = integer_bits(value, bits, signed_value);
        if (!parsed) return unexpected(parsed.error());
        encoded = *parsed;
        if (!encoding.choices.empty()) {
            bool known = false;
            for (const auto& [number, label] : encoding.choices) {
                const auto choice = integer_bits(number, bits, signed_value);
                if (choice && *choice == encoded) known = true;
            }
            if (!known) return unexpected("Value is not one of this field's known enum choices.");
        }
    }
    if (encoding.bits) {
        if (encoding.length > 8 || encoding.bits > 64 || encoding.shift + encoding.bits > encoding.length * 8) return unexpected("Unsupported packed field encoding.");
        uint64_t original = 0;
        for (size_t index = 0; index < encoding.length; ++index) original = (original << 8) | to_integer<unsigned int>(payload[encoding.offset + index]);
        const auto mask = encoding.bits == 64 ? ~uint64_t{0} : (uint64_t{1} << encoding.bits) - 1;
        append_fixed(bytes, (original & ~(mask << encoding.shift)) | ((encoded & mask) << encoding.shift), encoding.length);
    } else if (kind == "varint") append_varint(bytes, static_cast<uint32_t>(encoded));
    else if (kind == "varlong") append_varint(bytes, encoded);
    else append_fixed(bytes, encoded, encoding.length);
    return bytes;
}

}

expected<vector<byte>, string> encode_packet_field_value(const PacketFieldEncoding& encoding, string_view value, const vector<byte>& payload) {
    if (encoding.offset > payload.size() || encoding.length > payload.size() - encoding.offset) return unexpected("Invalid field byte range.");
    return encode_value(encoding, value, payload);
}

expected<vector<byte>, string> edit_packet_field(const MinecraftPacket& packet, const PacketContext& context, string_view expression) {
    if (expression.size() > 8192) return unexpected("Field edit exceeds 8192 characters.");
    const auto equals = expression.find('=');
    if (equals == string_view::npos) return unexpected("Use path=value, for example x=101.5 or flags.onGround=true.");
    const auto path = trim(expression.substr(0, equals));
    const auto value = trim(expression.substr(equals + 1));
    if (path.empty() || value.empty()) return unexpected("Both field path and value are required.");
    const auto decoded = decode_packet_structure(packet, context);
    if (decoded.status != StructuredDecodeStatus::Complete) return unexpected("Typed editing requires a fully decoded layout; this packet is partial, unknown, or malformed.");
    const PacketField* field = nullptr;
    bool ambiguous = false;
    locate(decoded.fields, path, {}, field, ambiguous);
    if (!field || ambiguous) return unexpected(ambiguous ? "Field path is ambiguous." : "Field path does not exist; use the exact path shown in inspection.");
    if (!field->encoding) return unexpected("This field is structural or opaque and cannot be edited directly.");
    const auto& encoding = *field->encoding;
    if (encoding.offset > packet.payload.size() || encoding.length > packet.payload.size() - encoding.offset) return unexpected("Invalid field byte range.");
    const auto replacement = encode_packet_field_value(encoding, value, packet.payload);
    if (!replacement) return unexpected(replacement.error());
    const size_t size = packet.payload.size() - encoding.length + replacement->size();
    if (size > 65536) return unexpected("Edited packet exceeds the 64 KiB draft limit.");
    vector<byte> payload;
    payload.reserve(size);
    payload.insert(payload.end(), packet.payload.begin(), packet.payload.begin() + encoding.offset);
    payload.insert(payload.end(), replacement->begin(), replacement->end());
    payload.insert(payload.end(), packet.payload.begin() + encoding.offset + encoding.length, packet.payload.end());
    const auto checked = decode_packet_structure({packet.identifier, payload}, context);
    if (checked.status != StructuredDecodeStatus::Complete || !same_shape(decoded.fields, checked.fields)) return unexpected("Edit changes the packet layout or makes it undecodable; the draft was not changed.");
    return payload;
}

}
