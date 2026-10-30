// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketDocumentEditor.hpp"

#include "codec/VarInt.hpp"

#include <nlohmann/json.hpp>

#include <bit>
#include <cmath>
#include <exception>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::exception;
using std::expected;
using std::hex;
using std::int32_t;
using std::int64_t;
using std::isfinite;
using std::move;
using std::numeric_limits;
using std::ostringstream;
using std::runtime_error;
using std::setfill;
using std::setw;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::uint32_t;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_FIELD_PATH_CHARACTERS = 1024;
constexpr size_t MAXIMUM_NBT_COLLECTION_ENTRIES = 65536;
constexpr size_t MAXIMUM_NBT_STRING_BYTES = 65535;
constexpr size_t MAXIMUM_NBT_STRING_UNITS = 65535;

constexpr StructuredDecodeLimits DOCUMENT_LIMITS{.nodes = 262144, .depth = 64, .entries = 65536};
constexpr size_t MAXIMUM_PAYLOAD_BYTES = 65536;
constexpr size_t MAXIMUM_DOCUMENT_BYTES = 4194304;
constexpr int MAXIMUM_JSON_DEPTH = 256;
constexpr string_view NBT_TYPES[]{
    "end", "byte", "short", "int", "long", "float", "double", "byte_array", "string", "list", "compound", "int_array", "long_array"};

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

bool is_nbt_tag(const PacketField& field) {
    return field.type.contains("NBT anonymous tag") || field.type.contains("NBT named tag");
}

void locate_field(const vector<PacketField>& fields, string_view requested, const string& prefix, const PacketField*& found) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        if (path == requested) {
            check(!found, "Field path is ambiguous.");
            found = &field;
        }
        locate_field(field.children, requested, path, found);
    }
}

void collect_document_paths(const vector<PacketField>& fields, const string& prefix, vector<string>& paths) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        const bool encoded_string = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");
        if (is_nbt_tag(field) || encoded_string) {
            paths.push_back(path);
        } else {
            collect_document_paths(field.children, path, paths);
        }
    }
}

const PacketField& select_field(const StructuredPacket& decoded, string_view path) {
    check(decoded.status == StructuredDecodeStatus::Complete, "Document editing requires a fully decoded packet layout.");
    check(!path.empty() && path.size() <= MAXIMUM_FIELD_PATH_CHARACTERS, "Use the exact field path shown in inspection.");
    const PacketField* field = nullptr;
    locate_field(decoded.fields, path, {}, field);
    check(field, "Field path does not exist.");
    return *field;
}

uint64_t read_fixed_bytes(const vector<byte>& bytes, size_t offset, size_t count) {
    check(offset <= bytes.size() && count <= bytes.size() - offset && count <= 8, "Invalid field byte range.");
    uint64_t value = 0;
    for (size_t index = 0; index < count; ++index) {
        value = (value << 8) | to_integer<unsigned int>(bytes[offset + index]);
    }
    return value;
}

json read_nbt_text(const vector<byte>& bytes, size_t offset) {
    const uint64_t length = read_fixed_bytes(bytes, offset, 2);
    offset += 2;
    check(length <= bytes.size() - offset, "Truncated NBT string.");
    const size_t end = offset + length;
    vector<uint32_t> units;
    ostringstream escaped;
    escaped << '"';

    while (offset < end) {
        const unsigned int lead = to_integer<unsigned int>(bytes[offset++]);
        size_t continuation_count = 3;
        if (lead < 128) {
            continuation_count = 0;
        } else if ((lead & 0xe0) == 0xc0) {
            continuation_count = 1;
        } else if ((lead & 0xf0) == 0xe0) {
            continuation_count = 2;
        }
        check(continuation_count != 3 && continuation_count <= end - offset, "Invalid modified UTF-8.");
        uint32_t unit = lead;
        if (continuation_count != 0) {
            unit = lead & (continuation_count == 1 ? 31 : 15);
        }
        for (size_t index = 0; index < continuation_count; ++index) {
            const unsigned int next = to_integer<unsigned int>(bytes[offset++]);
            check((next & 0xc0) == 0x80, "Invalid modified UTF-8 continuation.");
            unit = (unit << 6) | (next & 63);
        }
        units.push_back(unit);
        escaped << "\\u" << hex << setfill('0') << setw(4) << unit;
    }
    escaped << '"';

    const auto decoded = json::parse(escaped.str(), nullptr, false);
    if (decoded.is_discarded()) {
        return json{{"utf16", units}};
    }
    return decoded;
}

json read_nbt_value(const PacketField& field, unsigned int type, const vector<byte>& bytes);

json read_nbt_tag(const PacketField& field, const vector<byte>& bytes) {
    const unsigned int type = static_cast<unsigned int>(field.integer.value_or(-1));
    check(type <= NBT_TAG_LONG_ARRAY && !field.children.empty(), "Invalid NBT tag.");
    json value{{"type", NBT_TYPES[type]}, {"value", read_nbt_value(field.children.back(), type, bytes)}};
    if (field.children.size() == 3) {
        value["name"] = read_nbt_text(bytes, field.children[1].offset);
    }
    if (type == NBT_TAG_LIST) {
        const unsigned int element = static_cast<unsigned int>(field.children.back().children.front().integer.value_or(0));
        value["element"] = NBT_TYPES[element];
    }
    return value;
}

json read_nbt_float(const PacketField& field, unsigned int type, const vector<byte>& bytes) {
    const size_t width = type == NBT_TAG_FLOAT ? 4 : 8;
    const uint64_t raw = read_fixed_bytes(bytes, field.offset, width);
    double value;
    if (type == NBT_TAG_FLOAT) {
        value = static_cast<double>(bit_cast<float>(static_cast<uint32_t>(raw)));
    } else {
        value = bit_cast<double>(raw);
    }
    if (isfinite(value)) {
        return value;
    }
    ostringstream bits;
    bits << "bits:0x" << hex << setfill('0') << setw(type == NBT_TAG_FLOAT ? 8 : 16) << raw;
    return bits.str();
}

json read_nbt_value(const PacketField& field, unsigned int type, const vector<byte>& bytes) {
    if (type == NBT_TAG_END) {
        return nullptr;
    }
    if (type <= NBT_TAG_LONG) {
        uint64_t value = read_fixed_bytes(bytes, field.offset, field.length);
        if (field.length < 8 && (value & (uint64_t{1} << (field.length * 8 - 1)))) {
            value |= ~uint64_t{0} << (field.length * 8);
        }
        return bit_cast<int64_t>(value);
    }
    if (type == NBT_TAG_FLOAT || type == NBT_TAG_DOUBLE) {
        return read_nbt_float(field, type, bytes);
    }
    if (type == NBT_TAG_STRING) {
        return read_nbt_text(bytes, field.offset);
    }

    auto values = json::array();
    if (type == NBT_TAG_COMPOUND) {
        for (const auto& child : field.children) {
            if (child.integer != NBT_TAG_END) {
                values.push_back(read_nbt_tag(child, bytes));
            }
        }
        return values;
    }

    size_t start = 1;
    unsigned int element = NBT_TAG_LONG;
    if (type == NBT_TAG_BYTE_ARRAY) {
        element = NBT_TAG_BYTE;
    } else if (type == NBT_TAG_INT_ARRAY) {
        element = NBT_TAG_INT;
    } else if (type == NBT_TAG_LIST) {
        start = 2;
        element = static_cast<unsigned int>(field.children.front().integer.value_or(0));
    }
    for (size_t index = start; index < field.children.size(); ++index) {
        const auto& child = field.children[index];
        if (type == NBT_TAG_LIST) {
            json item{{"type", NBT_TYPES[element]}, {"value", read_nbt_value(child, element, bytes)}};
            if (element == NBT_TAG_LIST) {
                const unsigned int nested_element = static_cast<unsigned int>(child.children.front().integer.value_or(0));
                item["element"] = NBT_TYPES[nested_element];
            }
            values.push_back(move(item));
        } else {
            values.push_back(read_nbt_value(child, element, bytes));
        }
    }
    return values;
}

class NbtWriter {
public:
    void write_tag(const json& node, bool named = false, size_t depth = 0) {
        const unsigned int type = node_type(node);
        check(!named || type != NBT_TAG_END, "Compound entries cannot be End tags.");
        put(type, 1);
        if (named) {
            check(node.contains("name"), "Compound entries require a name.");
            write_text(node.at("name"));
        } else {
            check(!node.contains("name"), "Anonymous and list tags cannot have names.");
        }
        write_value(node, type, depth);
    }

    void write_text(const json& value) {
        const vector<uint32_t> units = text_units(value);
        size_t length = 0;
        for (uint32_t unit : units) {
            if (unit != 0 && unit < 128) {
                ++length;
            } else if (unit < 2048) {
                length += 2;
            } else {
                length += 3;
            }
        }
        check(length <= MAXIMUM_NBT_STRING_BYTES, "NBT string exceeds its unsigned-short byte length.");
        put(length, 2);
        for (uint32_t unit : units) {
            write_text_unit(unit);
        }
    }

    vector<byte> bytes;

private:
    unsigned int node_type(const json& node) {
        check(node.is_object() && node.contains("type") && node.at("type").is_string() && node.contains("value"), "Each NBT tag requires type and value.");
        for (const auto& [key, unused] : node.items()) {
            check(key == "type" || key == "value" || key == "name" || key == "element", "Unknown NBT tag property.");
        }
        const string name = node.at("type").get<string>();
        for (unsigned int type = NBT_TAG_END; type <= NBT_TAG_LONG_ARRAY; ++type) {
            if (NBT_TYPES[type] == name) {
                return type;
            }
        }
        throw runtime_error("Unknown NBT type.");
    }

    int64_t integer_value(const json& value, int64_t minimum, int64_t maximum) {
        check(value.is_number_integer(), "NBT integers require an integer JSON value.");
        check(!value.is_number_unsigned() || value.get<uint64_t>() <= static_cast<uint64_t>(maximum), "NBT integer is outside its type range.");
        const int64_t number = value.get<int64_t>();
        check(number >= minimum && number <= maximum, "NBT integer is outside its type range.");
        return number;
    }

    vector<uint32_t> text_units(const json& value) {
        vector<uint32_t> units;
        if (value.is_object()) {
            check(value.size() == 1 && value.contains("utf16") && value.at("utf16").is_array(), "NBT strings require a JSON string or a utf16 unit array.");
            check(value.at("utf16").size() <= MAXIMUM_NBT_STRING_UNITS, "NBT string is too long.");
            for (const auto& unit : value.at("utf16")) {
                units.push_back(static_cast<uint32_t>(integer_value(unit, 0, 65535)));
            }
            return units;
        }

        check(value.is_string(), "NBT text requires a JSON string.");
        const string input = value.get<string>();
        check(input.size() <= MAXIMUM_PAYLOAD_BYTES, "NBT string is too long.");
        for (size_t position = 0; position < input.size();) {
            const unsigned char lead = static_cast<unsigned char>(input[position++]);
            size_t continuation_count = 0;
            if (lead >= 240) {
                continuation_count = 3;
            } else if (lead >= 224) {
                continuation_count = 2;
            } else if (lead >= 128) {
                continuation_count = 1;
            }
            uint32_t codepoint = lead;
            if (continuation_count != 0) {
                codepoint &= 0x7f >> continuation_count;
            }
            check(continuation_count <= input.size() - position, "Invalid UTF-8 string.");
            for (size_t index = 0; index < continuation_count; ++index) {
                const unsigned char next = static_cast<unsigned char>(input[position++]);
                codepoint = (codepoint << 6) | (next & 63);
            }
            if (codepoint <= 0xffff) {
                units.push_back(codepoint);
            } else {
                codepoint -= 0x10000;
                units.push_back(0xd800 | (codepoint >> 10));
                units.push_back(0xdc00 | (codepoint & 1023));
            }
        }
        return units;
    }

    void write_text_unit(uint32_t unit) {
        if (unit != 0 && unit < 128) {
            put(unit, 1);
        } else if (unit < 2048) {
            put(0xc0 | (unit >> 6), 1);
            put(0x80 | (unit & 63), 1);
        } else {
            put(0xe0 | (unit >> 12), 1);
            put(0x80 | ((unit >> 6) & 63), 1);
            put(0x80 | (unit & 63), 1);
        }
    }

    void put(uint64_t value, size_t count) {
        check(bytes.size() + count <= MAXIMUM_PAYLOAD_BYTES, "NBT value exceeds the 64 KiB draft limit.");
        for (size_t remaining = count; remaining > 0; --remaining) {
            bytes.push_back(static_cast<byte>(value >> ((remaining - 1) * 8)));
        }
    }

    void write_float(const json& value, unsigned int type) {
        const size_t width = type == NBT_TAG_FLOAT ? 4 : 8;
        if (value.is_string()) {
            const string bits = value.get<string>();
            const size_t digits = type == NBT_TAG_FLOAT ? 8 : 16;
            check(bits.starts_with("bits:0x") && bits.size() == digits + 7, "Use a numeric float or bits:0x followed by its exact hexadecimal width.");
            uint64_t raw = 0;
            for (char character : string_view(bits).substr(7)) {
                int digit = -1;
                if (character >= '0' && character <= '9') {
                    digit = character - '0';
                } else if (character >= 'a' && character <= 'f') {
                    digit = character - 'a' + 10;
                } else if (character >= 'A' && character <= 'F') {
                    digit = character - 'A' + 10;
                }
                check(digit >= 0, "Invalid float bits.");
                raw = (raw << 4) | static_cast<unsigned int>(digit);
            }
            put(raw, width);
            return;
        }

        check(value.is_number(), "NBT floats require a numeric value.");
        const double number = value.get<double>();
        check(isfinite(number) && (type == NBT_TAG_DOUBLE || isfinite(static_cast<float>(number))), "NBT float is outside its type range.");
        if (type == NBT_TAG_FLOAT) {
            put(bit_cast<uint32_t>(static_cast<float>(number)), width);
        } else {
            put(bit_cast<uint64_t>(number), width);
        }
    }

    void write_collection(const json& node, unsigned int type, size_t depth) {
        const auto& data = node.at("value");
        check(data.is_array() && data.size() <= MAXIMUM_NBT_COLLECTION_ENTRIES, "NBT compounds, lists and arrays require an array of entries.");
        if (type == NBT_TAG_COMPOUND) {
            for (const auto& child : data) {
                write_tag(child, true, depth + 1);
            }
            put(NBT_TAG_END, 1);
            return;
        }

        unsigned int element = NBT_TAG_LONG;
        if (type == NBT_TAG_BYTE_ARRAY) {
            element = NBT_TAG_BYTE;
        } else if (type == NBT_TAG_INT_ARRAY) {
            element = NBT_TAG_INT;
        } else if (type == NBT_TAG_LIST) {
            const json element_node{{"type", node.value("element", string{})}, {"value", nullptr}};
            element = node_type(element_node);
        }
        check(element != NBT_TAG_END || data.empty(), "End lists must be empty.");
        if (type == NBT_TAG_LIST) {
            put(element, 1);
        }
        put(data.size(), 4);
        for (const auto& child : data) {
            if (type == NBT_TAG_LIST) {
                check(node_type(child) == element && !child.contains("name"), "List entries must match their element type and have no name.");
                write_value(child, element, depth + 1);
            } else {
                const json element_node{{"type", NBT_TYPES[element]}, {"value", child}};
                write_value(element_node, element, depth + 1);
            }
        }
    }

    void write_value(const json& node, unsigned int type, size_t depth) {
        check(depth <= MAXIMUM_NBT_DEPTH, "NBT nesting or node limit reached.");
        ++nodes;
        check(nodes <= MAXIMUM_NBT_NODES, "NBT nesting or node limit reached.");
        check(type == NBT_TAG_LIST || !node.contains("element"), "Only lists have an element type.");
        const auto& data = node.at("value");
        if (type == NBT_TAG_END) {
            check(data.is_null(), "End tags require a null value.");
            return;
        }
        if (type <= NBT_TAG_LONG) {
            constexpr size_t widths[]{0, 1, 2, 4, 8};
            const size_t bits = widths[type] * 8;
            const int64_t maximum = bits == 64 ? numeric_limits<int64_t>::max() : (int64_t{1} << (bits - 1)) - 1;
            const int64_t number = integer_value(data, -maximum - 1, maximum);
            put(static_cast<uint64_t>(number), widths[type]);
        } else if (type == NBT_TAG_FLOAT || type == NBT_TAG_DOUBLE) {
            write_float(data, type);
        } else if (type == NBT_TAG_STRING) {
            write_text(data);
        } else {
            write_collection(node, type, depth);
        }
    }

    static constexpr size_t MAXIMUM_NBT_DEPTH = 64;
    static constexpr size_t MAXIMUM_NBT_NODES = 131072;
    size_t nodes = 0;
};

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
    if (original.format == PacketDocumentFormat::Nbt || original.format == PacketDocumentFormat::NbtString) {
        NbtWriter writer;
        if (original.format == PacketDocumentFormat::Nbt) {
            writer.write_tag(edited, field.type.contains("NBT named tag"));
        } else {
            writer.write_text(edited);
        }
        return move(writer.bytes);
    }

    check(original.format == PacketDocumentFormat::Json || edited.is_string(), "String fields require a JSON string.");
    const string value = original.format == PacketDocumentFormat::Json ? string(text) : edited.get<string>();
    check(value.size() <= MAXIMUM_PAYLOAD_BYTES, "String value exceeds the draft limit.");
    vector<byte> replacement = encode_varint(static_cast<int32_t>(value.size()));
    for (unsigned char character : value) {
        replacement.push_back(static_cast<byte>(character));
    }
    return replacement;
}

}

expected<json, string> read_packet_text_value(const PacketField& field, const vector<byte>& payload) {
    try {
        check(field.encoding && field.encoding->offset <= payload.size() && field.encoding->length <= payload.size() - field.encoding->offset,
            "Invalid text field range.");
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
        check(packet.payload.size() - field.length + replacement.size() <= MAXIMUM_PAYLOAD_BYTES, "Edited packet exceeds the 64 KiB draft limit.");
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
