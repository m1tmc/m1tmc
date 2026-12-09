// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketFieldEditor.hpp"

#include "codec/FloatParsing.hpp"
#include "codec/VarInt.hpp"
#include "protocol/NbtDocument.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::errc;
using std::expected;
using std::from_chars;
using std::int16_t;
using std::int32_t;
using std::isfinite;
using std::numeric_limits;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::uint32_t;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_PAYLOAD_BYTES = 65536;
constexpr size_t MAXIMUM_EDIT_CHARACTERS = 8192;
constexpr size_t MAXIMUM_NBT_STRING_BYTES = 65535;
constexpr size_t UUID_TEXT_CHARACTERS = 36;
constexpr size_t MAXIMUM_ASSIGNMENT_PATH_CHARACTERS = 256;
constexpr size_t LEGACY_PAYLOAD_LENGTH_BYTES = sizeof(int16_t);

expected<void, string> refresh_custom_payload_length(const MinecraftPacket& packet, const PacketContext& context, const vector<PacketField>& fields, vector<byte>& payload) {
    const auto definition = get_protocol_definition(context.protocol_version);

    if (!definition || !definition->short_custom_payload || !is_play_packet(packet.identifier, "custom_payload", context)) {
        return {};
    }

    for (const auto& field : fields) {
        if (field.name != "data_length") {
            continue;
        }

        if (field.length != LEGACY_PAYLOAD_LENGTH_BYTES || field.offset > payload.size() || payload.size() - field.offset < field.length) {
            return unexpected("Invalid legacy Custom Payload length range.");
        }

        const size_t length = payload.size() - field.offset - field.length;

        if (length > static_cast<size_t>(numeric_limits<int16_t>::max())) {
            return unexpected("Legacy Custom Payload data exceeds its signed-short length.");
        }

        payload[field.offset] = static_cast<byte>(length >> 8);
        payload[field.offset + 1] = static_cast<byte>(length & 255);

        return {};
    }

    return unexpected("Legacy Custom Payload is missing its length field.");
}

string_view trim(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }

    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }

    return text;
}

expected<uint64_t, string> parse_integer_bits(string_view text, size_t bits, bool signed_value) {
    if (text.empty() || bits == 0 || bits > 64) {
        return unexpected("Expected an integer.");
    }

    const bool negative = text.front() == '-';

    if (negative) {
        text.remove_prefix(1);
    }

    if (negative && !signed_value) {
        return unexpected("This field requires an unsigned integer.");
    }

    int base = 10;

    if (text.starts_with("0x") || text.starts_with("0X")) {
        base = 16;
        text.remove_prefix(2);
    }

    uint64_t magnitude = 0;
    const auto parsed = from_chars(text.data(), text.data() + text.size(), magnitude, base);

    if (text.empty() || parsed.ec != errc{} || parsed.ptr != text.data() + text.size()) {
        return unexpected("Expected a decimal or 0x-prefixed integer within the field range.");
    }

    uint64_t maximum;

    if (signed_value) {
        maximum = uint64_t{1} << (bits - 1);

        if (!negative) {
            --maximum;
        }
    } else if (bits == 64) {
        maximum = numeric_limits<uint64_t>::max();
    } else {
        maximum = (uint64_t{1} << bits) - 1;
    }

    if (magnitude > maximum) {
        return unexpected("Integer is outside the field range.");
    }

    if (negative) {
        return uint64_t{0} - magnitude;
    }

    return magnitude;
}

void append_fixed_bytes(vector<byte>& bytes, uint64_t value, size_t count) {
    for (size_t remaining = count; remaining > 0; --remaining) {
        const size_t shift = (remaining - 1) * 8;
        bytes.push_back(static_cast<byte>((value >> shift) & 255));
    }
}

vector<byte> encode_varlong_bits(uint64_t value) {
    vector<byte> bytes;
    do {
        unsigned int next = static_cast<unsigned int>(value & 127);
        value >>= 7;

        if (value != 0) {
            next |= 128;
        }

        bytes.push_back(static_cast<byte>(next));
    } while (value != 0);

    return bytes;
}

void append_modified_utf8_unit(vector<byte>& bytes, uint32_t unit) {
    if (unit != 0 && unit < 128) {
        bytes.push_back(static_cast<byte>(unit));
    } else if (unit < 2048) {
        bytes.push_back(static_cast<byte>(0xc0 | (unit >> 6)));
        bytes.push_back(static_cast<byte>(0x80 | (unit & 63)));
    } else {
        bytes.push_back(static_cast<byte>(0xe0 | (unit >> 12)));
        bytes.push_back(static_cast<byte>(0x80 | ((unit >> 6) & 63)));
        bytes.push_back(static_cast<byte>(0x80 | (unit & 63)));
    }
}

expected<vector<byte>, string> encode_string_value(string_view kind, string_view value) {
    const auto decoded = json::parse(value, nullptr, false);

    if (decoded.is_discarded() || !decoded.is_string()) {
        return unexpected("Strings require JSON quotes, for example text=\"hello\".");
    }

    const string text = decoded.get<string>();

    if (text.size() > MAXIMUM_PAYLOAD_BYTES) {
        return unexpected("String exceeds the draft payload limit.");
    }

    if (kind == "string") {
        vector<byte> bytes = encode_varint(static_cast<int32_t>(text.size()));

        for (unsigned char character : text) {
            bytes.push_back(static_cast<byte>(character));
        }

        return bytes;
    }

    vector<byte> bytes(2);

    for (uint32_t unit : detail::nbt_utf16_units(text)) {
        append_modified_utf8_unit(bytes, unit);
    }

    const size_t length = bytes.size() - 2;

    if (length > MAXIMUM_NBT_STRING_BYTES) {
        return unexpected("NBT string exceeds the unsigned-short byte length.");
    }

    bytes[0] = static_cast<byte>(length >> 8);
    bytes[1] = static_cast<byte>(length & 255);

    return bytes;
}

expected<vector<byte>, string> encode_uuid_value(string_view value) {
    if (value.size() != UUID_TEXT_CHARACTERS) {
        return unexpected("Use a UUID in 8-4-4-4-12 hexadecimal format.");
    }

    vector<byte> bytes;

    for (size_t position = 0; position < value.size();) {
        if (position == 8 || position == 13 || position == 18 || position == 23) {
            if (value[position++] != '-') {
                return unexpected("Invalid UUID separator.");
            }

            continue;
        }

        unsigned int number = 0;
        const char* start = value.data() + position;
        const auto parsed = from_chars(start, start + 2, number, 16);

        if (parsed.ec != errc{} || parsed.ptr != start + 2) {
            return unexpected("Invalid UUID hexadecimal digits.");
        }

        bytes.push_back(static_cast<byte>(number));
        position += 2;
    }

    return bytes;
}

expected<vector<byte>, string> encode_float_value(string_view kind, string_view value) {
    vector<byte> bytes;

    if (kind == "f32") {
        float number = 0;
        const auto parsed = parse_float(value.data(), value.data() + value.size(), number);

        if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size() || !isfinite(number)) {
            return unexpected("Expected a finite 32-bit floating-point number.");
        }

        append_fixed_bytes(bytes, bit_cast<uint32_t>(number), 4);
    } else {
        double number = 0;
        const auto parsed = parse_float(value.data(), value.data() + value.size(), number);

        if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size() || !isfinite(number)) {
            return unexpected("Expected a finite 64-bit floating-point number.");
        }

        append_fixed_bytes(bytes, bit_cast<uint64_t>(number), 8);
    }

    return bytes;
}

size_t integer_field_bits(const PacketFieldEncoding& encoding) {
    if (encoding.bits != 0) {
        return encoding.bits;
    }

    if (encoding.kind == "varint") {
        return 32;
    }

    if (encoding.kind == "varlong") {
        return 64;
    }

    return encoding.length * 8;
}

expected<vector<byte>, string> encode_packed_value(const PacketFieldEncoding& encoding, uint64_t value, const vector<byte>& payload) {
    if (encoding.length > 8 ||
        encoding.bits > 64 ||
        encoding.shift > 64 - encoding.bits ||
        encoding.shift + encoding.bits > encoding.length * 8) {
        return unexpected("Unsupported packed field encoding.");
    }

    uint64_t original = 0;

    for (size_t index = 0; index < encoding.length; ++index) {
        original = (original << 8) | to_integer<unsigned int>(payload[encoding.offset + index]);
    }

    const uint64_t mask = encoding.bits == 64 ? ~uint64_t{0} : (uint64_t{1} << encoding.bits) - 1;
    const uint64_t unchanged_bits = original & ~(mask << encoding.shift);
    const uint64_t replacement_bits = (value & mask) << encoding.shift;
    vector<byte> bytes;
    append_fixed_bytes(bytes, unchanged_bits | replacement_bits, encoding.length);

    return bytes;
}

expected<vector<byte>, string> encode_integer_value(const PacketFieldEncoding& encoding, string_view value, const vector<byte>& payload) {
    const string& kind = encoding.kind;

    if (kind == "registry_id") {
        const auto id = parse_integer_bits(value, 31, false);

        if (!id || *id == static_cast<uint64_t>(numeric_limits<int32_t>::max())) {
            return unexpected("Registry IDs require an integer in 0..2147483646.");
        }

        return encode_varint(static_cast<int32_t>(*id + 1));
    }

    uint64_t encoded = 0;

    if (kind == "bool" || kind == "bit") {
        if (value != "true" && value != "false") {
            return unexpected("Boolean fields accept true or false.");
        }

        encoded = value == "true" ? 1 : 0;
    } else {
        string mapped_value;

        for (const auto& [number, label] : encoding.choices) {
            if (value == label) {
                mapped_value = number;
                value = mapped_value;
                break;
            }
        }

        const size_t bits = integer_field_bits(encoding);
        const bool signed_value = kind == "packed_i" || kind == "varint" || kind == "varlong" || kind.starts_with('i');
        const auto parsed = parse_integer_bits(value, bits, signed_value);

        if (!parsed) {
            return unexpected(parsed.error());
        }

        encoded = *parsed;

        if (!encoding.choices.empty()) {
            bool known_choice = false;

            for (const auto& [number, label] : encoding.choices) {
                const auto choice = parse_integer_bits(number, bits, signed_value);

                if (choice && *choice == encoded) {
                    known_choice = true;
                    break;
                }
            }

            if (!known_choice) {
                return unexpected("Value is not one of this field's known enum choices.");
            }
        }
    }

    if (encoding.bits != 0) {
        return encode_packed_value(encoding, encoded, payload);
    }

    if (kind == "varint") {
        return encode_varint(bit_cast<int32_t>(static_cast<uint32_t>(encoded)));
    }

    if (kind == "varlong") {
        return encode_varlong_bits(encoded);
    }

    if (encoding.length > 8) {
        return unexpected("Unsupported fixed field encoding.");
    }

    vector<byte> bytes;
    append_fixed_bytes(bytes, encoded, encoding.length);

    return bytes;
}

expected<const PacketFieldEncoding*, string> resolve_field_encoding(const vector<PacketField>& fields, string_view path) {
    const auto field = find_packet_field(fields, path);

    if (!field) {
        return unexpected(field.error());
    }

    if (!(*field)->encoding) {
        return unexpected("This field is structural or opaque and cannot be edited directly.");
    }

    return &*(*field)->encoding;
}

bool field_edits_overlap(const PacketFieldEncoding& first, const PacketFieldEncoding& second) {
    if (first.offset >= second.offset + second.length || second.offset >= first.offset + first.length) {
        return false;
    }

    if (first.offset != second.offset ||
        first.length != second.length ||
        first.bits == 0 ||
        second.bits == 0 ||
        first.shift >= 64 ||
        second.shift >= 64 ||
        first.bits > 64 - first.shift ||
        second.bits > 64 - second.shift) {
        return true;
    }

    return first.shift < second.shift + second.bits && second.shift < first.shift + first.bits;
}

expected<vector<byte>, string> apply_field_edit(const MinecraftPacket& packet, const PacketContext& context, StructuredPacket& decoded, const PacketFieldEncoding& encoding, const vector<byte>& replacement, size_t payload_limit = MAXIMUM_PAYLOAD_BYTES) {
    const size_t edited_size = packet.payload.size() - encoding.length + replacement.size();

    if (edited_size > MAXIMUM_PAYLOAD_BYTES) {
        return unexpected("Edited packet exceeds the 64 KiB draft limit.");
    }

    MinecraftPacket edited{packet.identifier, {}};
    auto& payload = edited.payload;
    payload.reserve(edited_size);
    payload.insert(payload.end(), packet.payload.begin(), packet.payload.begin() + encoding.offset);
    payload.insert(payload.end(), replacement.begin(), replacement.end());
    payload.insert(payload.end(), packet.payload.begin() + encoding.offset + encoding.length, packet.payload.end());

    const auto refreshed = refresh_custom_payload_length(packet, context, decoded.fields, payload);

    if (!refreshed) {
        return unexpected(refreshed.error());
    }

    auto checked = decode_packet_structure(edited, context);

    if (checked.status != StructuredDecodeStatus::Complete || !same_packet_field_layout(decoded.fields, checked.fields)) {
        return unexpected("Edit changes the packet layout or makes it undecodable; the draft was not changed.");
    }

    if (payload.size() > payload_limit) {
        return unexpected("Structured assignment exceeds its payload limit.");
    }

    decoded = std::move(checked);

    return std::move(payload);
}

}

string packet_field_value_type(const PacketFieldEncoding& encoding) {
    const auto& kind = encoding.kind;

    if (kind == "bool" || kind == "bit") {
        return "boolean";
    }

    if (kind == "string" || kind == "nbt_string" || kind == "UUID") {
        return "string";
    }

    if (
        kind == "i8" ||
        kind == "i16" ||
        kind == "i32" ||
        kind == "i64" ||
        kind == "u8" ||
        kind == "u16" ||
        kind == "u32" ||
        kind == "u64" ||
        kind == "f32" ||
        kind == "f64" ||
        kind == "varint" ||
        kind == "varlong" ||
        kind == "packed_i" ||
        kind == "packed_u" ||
        kind == "registry_id"
    ) {
        return "number";
    }

    return {};
}

expected<vector<byte>, string> encode_packet_field_value(const PacketFieldEncoding& encoding, string_view value, const vector<byte>& payload) {
    if (encoding.offset > payload.size() || encoding.length > payload.size() - encoding.offset) {
        return unexpected("Invalid field byte range.");
    }

    const string& kind = encoding.kind;

    if (kind == "string" || kind == "nbt_string") {
        return encode_string_value(kind, value);
    }

    if (kind == "UUID") {
        return encode_uuid_value(value);
    }

    if (kind == "f32" || kind == "f64") {
        return encode_float_value(kind, value);
    }

    return encode_integer_value(encoding, value, payload);
}

expected<void, string> validate_packet_field_literal(PacketFieldEncoding encoding, string_view value) {
    if (packet_field_value_type(encoding).empty()) {
        return unexpected("Field has no supported value encoder.");
    }

    encoding.offset = 0;
    encoding.length = std::min(encoding.length, size_t{8});
    const auto encoded = encode_packet_field_value(encoding, value, vector<byte>(encoding.length));

    if (!encoded) {
        return unexpected(encoded.error());
    }

    return {};
}

expected<vector<byte>, string> edit_packet_fields(const MinecraftPacket& packet, const PacketContext& context, const vector<PacketFieldAssignment>& assignments, size_t payload_limit) {
    if (assignments.empty() || assignments.size() > MAXIMUM_PACKET_FIELD_ASSIGNMENTS) {
        return unexpected("Structured editing requires 1..16 assignments.");
    }

    if (payload_limit > MAXIMUM_PAYLOAD_BYTES || packet.payload.size() > payload_limit) {
        return unexpected("Structured packet exceeds its payload limit.");
    }

    auto decoded = decode_packet_structure(packet, context);

    if (decoded.status != StructuredDecodeStatus::Complete) {
        return unexpected("Structured editing requires a fully decoded packet layout.");
    }

    std::set<string> assigned;
    vector<const PacketFieldEncoding*> encodings;
    vector<string> literals;
    vector<byte> first_replacement;

    for (const auto& assignment : assignments) {
        if (
            assignment.field.empty() ||
            assignment.field.size() > MAXIMUM_ASSIGNMENT_PATH_CHARACTERS ||
            assignment.field.find_first_of("= \t\r\n") != string::npos ||
            !assigned.insert(assignment.field).second
        ) {
            return unexpected("Structured assignments require distinct supported field paths.");
        }

        const auto found = resolve_field_encoding(decoded.fields, assignment.field);

        if (!found) {
            return unexpected("Structured assignment requires an existing unambiguous writable field.");
        }

        const auto& encoding = **found;
        const auto type = packet_field_value_type(encoding);
        const auto& value = assignment.value;

        if (
            (type == "number" && !value.is_number()) ||
            (type == "boolean" && !value.is_boolean()) ||
            (type == "string" && !value.is_string()) ||
            type.empty()
        ) {
            return unexpected("Assignment value type differs from the field encoder: " + assignment.field);
        }

        for (const auto* previous : encodings) {
            if (field_edits_overlap(encoding, *previous)) {
                return unexpected("Structured assignments overlap or write the same field more than once.");
            }
        }

        string literal;

        if (encoding.kind == "UUID") {
            literal = value.get<string>();
        } else if (value.is_number_float() && encoding.kind != "f32" && encoding.kind != "f64") {
            const double number = value.get<double>();

            if (!isfinite(number) || std::floor(number) != number || std::abs(number) > 9007199254740991.0) {
                return unexpected("Integer fields require an exact integer value.");
            }

            literal = std::to_string(static_cast<std::int64_t>(number));
        } else {
            try {
                literal = value.dump();
            } catch (const json::exception&) {
                return unexpected("Field value has invalid text encoding.");
            }
        }

        if (literal.size() > MAXIMUM_EDIT_CHARACTERS || assignment.field.size() + 1 > MAXIMUM_EDIT_CHARACTERS - literal.size()) {
            return unexpected("Structured assignment exceeds 8192 characters.");
        }

        auto encoded = encode_packet_field_value(encoding, literal, packet.payload);

        if (!encoded) {
            return unexpected(encoded.error());
        }

        if (encodings.empty()) {
            first_replacement = std::move(*encoded);
        }

        encodings.push_back(&encoding);
        literals.push_back(std::move(literal));
    }

    auto payload = apply_field_edit(packet, context, decoded, *encodings.front(), first_replacement, payload_limit);

    if (!payload) {
        return unexpected(payload.error());
    }

    MinecraftPacket edited{packet.identifier, std::move(*payload)};

    for (size_t index = 1; index < assignments.size(); ++index) {
        const auto encoding = resolve_field_encoding(decoded.fields, assignments[index].field);

        if (!encoding) {
            return unexpected(encoding.error());
        }

        const auto replacement = encode_packet_field_value(**encoding, literals[index], edited.payload);

        if (!replacement) {
            return unexpected(replacement.error());
        }

        auto next_payload = apply_field_edit(edited, context, decoded, **encoding, *replacement, payload_limit);

        if (!next_payload) {
            return unexpected(next_payload.error());
        }

        edited.payload = std::move(*next_payload);
    }

    if (!validate_play_packet(edited, context)) {
        return unexpected("Structured assignments failed packet validation.");
    }

    return std::move(edited.payload);
}

expected<vector<byte>, string> edit_packet_field(const MinecraftPacket& packet, const PacketContext& context, string_view expression) {
    if (expression.size() > MAXIMUM_EDIT_CHARACTERS) {
        return unexpected("Field edit exceeds 8192 characters.");
    }

    const size_t equals = expression.find('=');

    if (equals == string_view::npos) {
        return unexpected("Use path=value, for example x=101.5 or flags.onGround=true.");
    }

    const string_view path = trim(expression.substr(0, equals));
    const string_view value = trim(expression.substr(equals + 1));

    if (path.empty() || value.empty()) {
        return unexpected("Both field path and value are required.");
    }

    auto decoded = decode_packet_structure(packet, context);

    if (decoded.status != StructuredDecodeStatus::Complete) {
        return unexpected("Typed editing requires a fully decoded layout; this packet is partial, unknown, or malformed.");
    }

    const auto encoding = resolve_field_encoding(decoded.fields, path);

    if (!encoding) {
        return unexpected(encoding.error());
    }

    const auto replacement = encode_packet_field_value(**encoding, value, packet.payload);

    if (!replacement) {
        return unexpected(replacement.error());
    }

    return apply_field_edit(packet, context, decoded, **encoding, *replacement);
}

expected<bool, string> matches_packet_field_condition(const MinecraftPacket& packet, const PacketContext& context, string_view expression) {
    const auto edited = edit_packet_field(packet, context, expression);

    if (!edited) {
        return unexpected(edited.error());
    }

    return *edited == packet.payload;
}

}
