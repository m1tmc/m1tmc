// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketDocumentEditor.hpp"

#include "codec/Binary.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/VarInt.hpp"
#include "protocol/NbtDocument.hpp"

#include <nlohmann/json.hpp>

#include <exception>
#include <limits>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::exception;
using std::expected;
using std::int32_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::unexpected;
using std::vector;

using detail::read_nbt_tag;
using detail::read_nbt_text;

namespace {

constexpr size_t MAXIMUM_FIELD_PATH_CHARACTERS = 1024;
constexpr StructuredDecodeLimits DOCUMENT_LIMITS{.nodes = 262144, .depth = 64, .entries = 65536};
constexpr size_t MAXIMUM_DOCUMENT_BYTES = 4194304;
constexpr int MAXIMUM_JSON_DEPTH = 256;

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

json parse_document_json(string_view text) {
    check(text.size() <= MAXIMUM_DOCUMENT_BYTES, "Document exceeds 4 MiB.");

    return json::parse(text, [](int depth, json::parse_event_t, json&) {
        check(depth <= MAXIMUM_JSON_DEPTH, "JSON nesting exceeds 256 levels.");

        return true;
    });
}

bool is_compressed_tag(const PacketField& field) {
    return field.type == "compressedNbt" && field.read_encoding.has_value();
}

bool is_nbt_tag(const PacketField& field) {
    return field.type.contains("NBT anonymous tag") || field.type.contains("NBT named tag");
}

void collect_document_paths(const vector<PacketField>& fields, const string& prefix, vector<string>& paths) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        const bool encoded_string = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");

        if (is_nbt_tag(field) || is_compressed_tag(field) || encoded_string) {
            paths.push_back(path);
        } else {
            collect_document_paths(field.children, path, paths);
        }
    }
}

const PacketField& select_field(const StructuredPacket& decoded, string_view path) {
    check(decoded.status == StructuredDecodeStatus::Complete, "Document editing requires a fully decoded packet layout.");
    check(!path.empty() && path.size() <= MAXIMUM_FIELD_PATH_CHARACTERS, "Use the exact field path shown in inspection.");

    const auto found = find_packet_field(decoded.fields, path);

    if (!found) {
        throw runtime_error(found.error());
    }

    return **found;
}

string read_string_value(const PacketField& field, const vector<byte>& bytes) {
    check(field.encoding && field.encoding->kind == "string", "Field is not an encoded string.");

    size_t position = field.encoding->offset;
    const size_t end = position + field.encoding->length;

    for (unsigned int index = 0; index < 5; ++index) {
        if ((to_integer<unsigned int>(bytes.at(position++)) & 128) == 0) {
            return string(reinterpret_cast<const char*>(bytes.data() + position), end - position);
        }
    }

    throw runtime_error("Invalid string length.");
}

PacketDocument read_document(const PacketField& field, const vector<byte>& bytes) {
    if (is_compressed_tag(field)) {
        const auto& range = *field.read_encoding;
        const auto data = decompress_gzip_payload(std::span(bytes).subspan(range.offset, range.length), detail::MAXIMUM_DOCUMENT_PAYLOAD_BYTES);
        check(data.has_value(), "Cannot decompress this NBT document.");
        const auto decoded = decode_nbt_structure(*data, DOCUMENT_LIMITS, true);
        check(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == data->size(), "Incomplete compressed NBT document.");
        return read_document(decoded.fields.front(), *data);
    }

    if (is_nbt_tag(field)) {
        return {PacketDocumentFormat::Nbt, read_nbt_tag(field, bytes).dump(2, ' ', true)};
    }

    if (field.encoding && field.encoding->kind == "nbt_string") {
        return {PacketDocumentFormat::NbtString, read_nbt_text(bytes, field.offset).dump(2, ' ', true)};
    }

    const string text = read_string_value(field, bytes);
    json value;

    try {
        value = parse_document_json(text);
    } catch (const json::exception&) {
    }

    if (value.is_object() || value.is_array()) {
        return {PacketDocumentFormat::Json, text};
    }

    return {PacketDocumentFormat::String, json(text).dump(2, ' ', true)};
}

vector<byte> encode_document(const PacketDocument& original, const PacketField& field, const json& edited, string_view text) {
    if (is_compressed_tag(field)) {
        const auto data = detail::encode_nbt_tag(edited, true);
        check(!data.empty() && data.front() == byte{NBT_TAG_COMPOUND}, "Compressed NBT requires a named compound.");
        const auto compressed = compress_gzip_payload(data);
        check(compressed && compressed->size() <= std::numeric_limits<std::int16_t>::max(), "Compressed NBT exceeds the signed short length limit.");

        vector<byte> replacement;
        append_fixed_bytes(replacement, compressed->size(), 2);
        replacement.insert(replacement.end(), compressed->begin(), compressed->end());
        return replacement;
    }

    if (original.format == PacketDocumentFormat::Nbt) {
        return detail::encode_nbt_tag(edited, field.type.contains("NBT named tag"));
    }

    if (original.format == PacketDocumentFormat::NbtString) {
        return detail::encode_nbt_text(edited);
    }

    check(original.format == PacketDocumentFormat::Json || edited.is_string(), "String fields require a JSON string.");
    const string value = original.format == PacketDocumentFormat::Json ? string(text) : edited.get<string>();
    check(value.size() <= detail::MAXIMUM_DOCUMENT_PAYLOAD_BYTES, "String value exceeds the draft limit.");
    vector<byte> replacement = encode_varint(static_cast<int32_t>(value.size()));

    for (unsigned char character : value) {
        replacement.push_back(static_cast<byte>(character));
    }

    return replacement;
}

}

expected<json, string> read_packet_text_value(const PacketField& field, const vector<byte>& payload) {
    try {
        check(
            field.encoding &&
            field.encoding->offset <= payload.size() &&
            field.encoding->length <= payload.size() - field.encoding->offset,
            "Invalid text field range."
        );

        if (field.encoding->kind == "nbt_string") {
            return read_nbt_text(payload, field.encoding->offset);
        }

        return json(read_string_value(field, payload));
    } catch (const exception& error) {
        return unexpected(string("Cannot read text field: ") + error.what());
    }
}

expected<vector<string>, string> packet_document_paths(const MinecraftPacket& packet, const PacketContext& context) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        check(decoded.status == StructuredDecodeStatus::Complete, "Document editing requires a fully decoded packet layout. " + decoded.message);

        vector<string> paths;
        collect_document_paths(decoded.fields, {}, paths);

        return paths;
    } catch (const exception& error) {
        return unexpected(string("Cannot open document: ") + error.what());
    }
}

expected<PacketDocument, string> read_packet_document(const MinecraftPacket& packet, const PacketContext& context, string_view path) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        const auto result = read_document(select_field(decoded, path), packet.payload);
        check(result.text.size() <= MAXIMUM_DOCUMENT_BYTES, "Complete document exceeds the editor's 4 MiB limit.");

        return result;
    } catch (const exception& error) {
        return unexpected(string("Cannot open document: ") + error.what());
    }
}

expected<vector<byte>, string> edit_packet_document(const MinecraftPacket& packet, const PacketContext& context, string_view path, string_view text) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        const auto& field = select_field(decoded, path);
        const auto original = read_document(field, packet.payload);
        const auto edited = parse_document_json(text);
        bool unchanged;

        if (original.format == PacketDocumentFormat::Json) {
            unchanged = text == original.text;
        } else {
            unchanged = edited.dump() == parse_document_json(original.text).dump();
        }

        if (unchanged) {
            return packet.payload;
        }

        const vector<byte> replacement = encode_document(original, field, edited, text);
        check(field.offset <= packet.payload.size() && field.length <= packet.payload.size() - field.offset, "Invalid field byte range.");
        check(packet.payload.size() - field.length + replacement.size() <= detail::MAXIMUM_DOCUMENT_PAYLOAD_BYTES, "Edited packet exceeds the 64 KiB draft limit.");

        vector<byte> payload(packet.payload.begin(), packet.payload.begin() + field.offset);
        payload.insert(payload.end(), replacement.begin(), replacement.end());
        payload.insert(payload.end(), packet.payload.begin() + field.offset + field.length, packet.payload.end());

        const auto checked = decode_packet_structure({packet.identifier, payload}, context, DOCUMENT_LIMITS);
        check(checked.status == StructuredDecodeStatus::Complete, "Document edit makes the packet undecodable; the draft was not changed.");

        return payload;
    } catch (const exception& error) {
        return unexpected(string("Document was not applied: ") + error.what());
    }
}

}
