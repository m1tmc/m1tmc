#include "protocol/PacketDocumentEditor.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::expected;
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

constexpr StructuredDecodeLimits DOCUMENT_LIMITS{262144, 64, 65536};
constexpr string_view TYPES[]{"end", "byte", "short", "int", "long", "float", "double", "byte_array", "string", "list", "compound", "int_array", "long_array"};

void check(bool condition, string_view message) {
    if (!condition) throw std::runtime_error(string(message));
}

json parse(string_view text) {
    check(text.size() <= 4194304, "Document exceeds 4 MiB.");
    return json::parse(text, [](int depth, json::parse_event_t, json&) { check(depth <= 256, "JSON nesting exceeds 256 levels."); return true; });
}

void locate(const vector<PacketField>& fields, string_view requested, const string& prefix, const PacketField*& found) {
    for (const auto& field : fields) {
        const auto path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        if (path == requested) { check(!found, "Field path is ambiguous."); found = &field; }
        locate(field.children, requested, path, found);
    }
}

void document_paths(const vector<PacketField>& fields, const string& prefix, vector<string>& paths) {
    for (const auto& field : fields) {
        const auto path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        if (field.type.find("NBT anonymous tag") != string::npos || field.type.find("NBT named tag") != string::npos || (field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string"))) paths.push_back(path);
        else document_paths(field.children, path, paths);
    }
}

const PacketField& select(const StructuredPacket& decoded, string_view path) {
    check(decoded.status == StructuredDecodeStatus::Complete, "Document editing requires a fully decoded packet layout.");
    check(!path.empty() && path.size() <= 1024, "Use the exact field path shown in inspection.");
    const PacketField* field = nullptr;
    locate(decoded.fields, path, {}, field);
    check(field, "Field path does not exist.");
    return *field;
}

uint64_t fixed(const vector<byte>& bytes, size_t offset, size_t count) {
    check(offset <= bytes.size() && count <= bytes.size() - offset && count <= 8, "Invalid field byte range.");
    uint64_t value = 0;
    for (size_t index = 0; index < count; ++index) value = (value << 8) | to_integer<unsigned int>(bytes[offset + index]);
    return value;
}

json nbt_text(const vector<byte>& bytes, size_t offset) {
    const auto length = fixed(bytes, offset, 2);
    offset += 2;
    check(length <= bytes.size() - offset, "Truncated NBT string.");
    const auto end = offset + length;
    vector<uint32_t> units;
    std::ostringstream escaped;
    escaped << '"';
    while (offset < end) {
        const auto lead = to_integer<unsigned int>(bytes[offset++]);
        const size_t extra = lead < 128 ? 0 : (lead & 0xe0) == 0xc0 ? 1 : (lead & 0xf0) == 0xe0 ? 2 : 3;
        check(extra != 3 && extra <= end - offset, "Invalid modified UTF-8.");
        uint32_t unit = extra ? lead & (extra == 1 ? 31 : 15) : lead;
        for (size_t part = 0; part < extra; ++part) {
            const auto next = to_integer<unsigned int>(bytes[offset++]);
            check((next & 0xc0) == 0x80, "Invalid modified UTF-8 continuation.");
            unit = (unit << 6) | (next & 63);
        }
        units.push_back(unit);
        escaped << "\\u" << std::hex << std::setfill('0') << std::setw(4) << unit;
    }
    escaped << '"';
    const auto decoded = json::parse(escaped.str(), nullptr, false);
    return decoded.is_discarded() ? json{{"utf16", units}} : decoded;
}

json nbt_value(const PacketField& field, unsigned type, const vector<byte>& bytes);

json nbt_tag(const PacketField& field, const vector<byte>& bytes) {
    const auto type = static_cast<unsigned>(field.integer.value_or(-1));
    check(type <= 12 && !field.children.empty(), "Invalid NBT tag.");
    json result{{"type", TYPES[type]}, {"value", nbt_value(field.children.back(), type, bytes)}};
    if (field.children.size() == 3) result["name"] = nbt_text(bytes, field.children[1].offset);
    if (type == 9) result["element"] = TYPES[static_cast<unsigned>(field.children.back().children.front().integer.value_or(0))];
    return result;
}

json nbt_value(const PacketField& field, unsigned type, const vector<byte>& bytes) {
    if (type == 0) return nullptr;
    if (type <= 4) {
        const auto raw = fixed(bytes, field.offset, field.length);
        const auto extended = field.length < 8 && (raw & (uint64_t{1} << (field.length * 8 - 1))) ? raw | (~uint64_t{0} << (field.length * 8)) : raw;
        return bit_cast<int64_t>(extended);
    }
    if (type == 5 || type == 6) {
        const auto raw = fixed(bytes, field.offset, type == 5 ? 4 : 8);
        const double value = type == 5 ? static_cast<double>(bit_cast<float>(static_cast<uint32_t>(raw))) : bit_cast<double>(raw);
        if (std::isfinite(value)) return value;
        std::ostringstream bits;
        bits << "bits:0x" << std::hex << std::setfill('0') << std::setw(type == 5 ? 8 : 16) << raw;
        return bits.str();
    }
    if (type == 8) return nbt_text(bytes, field.offset);
    json values = json::array();
    if (type == 10) {
        for (const auto& child : field.children) if (child.integer != 0) values.push_back(nbt_tag(child, bytes));
    } else {
        const size_t start = type == 9 ? 2 : 1;
        const unsigned element = type == 7 ? 1 : type == 11 ? 3 : type == 12 ? 4 : static_cast<unsigned>(field.children.front().integer.value_or(0));
        for (size_t index = start; index < field.children.size(); ++index) {
            if (type == 9) {
                json item{{"type", TYPES[element]}, {"value", nbt_value(field.children[index], element, bytes)}};
                if (element == 9) item["element"] = TYPES[static_cast<unsigned>(field.children[index].children.front().integer.value_or(0))];
                values.push_back(std::move(item));
            } else values.push_back(nbt_value(field.children[index], element, bytes));
        }
    }
    return values;
}

class NbtWriter {
public:
    void tag(const json& node, bool named = false, size_t depth = 0) {
        const auto type = node_type(node);
        check(!named || type != 0, "Compound entries cannot be End tags.");
        put(type, 1);
        if (named) { check(node.contains("name"), "Compound entries require a name."); text(node.at("name")); }
        else check(!node.contains("name"), "Anonymous and list tags cannot have names.");
        value(node, type, depth);
    }

    void text(const json& value) {
        vector<uint32_t> units;
        if (value.is_object()) {
            check(value.size() == 1 && value.contains("utf16") && value.at("utf16").is_array(), "NBT strings require a JSON string or a utf16 unit array.");
            check(value.at("utf16").size() <= 65535, "NBT string is too long.");
            for (const auto& unit : value.at("utf16")) units.push_back(static_cast<uint32_t>(integer(unit, 0, 65535)));
        } else {
            check(value.is_string(), "NBT text requires a JSON string.");
            const auto input = value.get<string>();
            check(input.size() <= 65536, "NBT string is too long.");
            for (size_t index = 0; index < input.size();) {
                const auto lead = static_cast<unsigned char>(input[index++]);
                const size_t extra = lead < 128 ? 0 : lead < 224 ? 1 : lead < 240 ? 2 : 3;
                uint32_t codepoint = extra ? lead & (0x7f >> extra) : lead;
                check(extra <= input.size() - index, "Invalid UTF-8 string.");
                for (size_t part = 0; part < extra; ++part) codepoint = (codepoint << 6) | (static_cast<unsigned char>(input[index++]) & 63);
                if (codepoint <= 0xffff) units.push_back(codepoint);
                else { codepoint -= 0x10000; units.push_back(0xd800 | (codepoint >> 10)); units.push_back(0xdc00 | (codepoint & 1023)); }
            }
        }
        size_t length = 0;
        for (const auto unit : units) length += unit && unit < 128 ? 1 : unit < 2048 ? 2 : 3;
        check(length <= 65535, "NBT string exceeds its unsigned-short byte length.");
        put(length, 2);
        for (const auto unit : units) {
            if (unit && unit < 128) put(unit, 1);
            else if (unit < 2048) { put(0xc0 | (unit >> 6), 1); put(0x80 | (unit & 63), 1); }
            else { put(0xe0 | (unit >> 12), 1); put(0x80 | ((unit >> 6) & 63), 1); put(0x80 | (unit & 63), 1); }
        }
    }

    vector<byte> bytes;

private:
    unsigned node_type(const json& node) {
        check(node.is_object() && node.contains("type") && node.at("type").is_string() && node.contains("value"), "Each NBT tag requires type and value.");
        for (const auto& [key, unused] : node.items()) check(key == "type" || key == "value" || key == "name" || key == "element", "Unknown NBT tag property.");
        const auto name = node.at("type").get<string>();
        for (unsigned type = 0; type <= 12; ++type) if (TYPES[type] == name) return type;
        throw std::runtime_error("Unknown NBT type.");
    }

    int64_t integer(const json& value, int64_t minimum, int64_t maximum) {
        check(value.is_number_integer(), "NBT integers require an integer JSON value.");
        check(!value.is_number_unsigned() || value.get<uint64_t>() <= static_cast<uint64_t>(maximum), "NBT integer is outside its type range.");
        const auto number = value.get<int64_t>();
        check(number >= minimum && number <= maximum, "NBT integer is outside its type range.");
        return number;
    }

    void put(uint64_t value, size_t count) {
        check(bytes.size() + count <= 65536, "NBT value exceeds the 64 KiB draft limit.");
        for (size_t remaining = count; remaining; --remaining) bytes.push_back(static_cast<byte>(value >> ((remaining - 1) * 8)));
    }

    void value(const json& node, unsigned type, size_t depth) {
        check(depth <= 64 && ++nodes <= 131072, "NBT nesting or node limit reached.");
        check(type == 9 || !node.contains("element"), "Only lists have an element type.");
        const auto& data = node.at("value");
        if (type == 0) { check(data.is_null(), "End tags require a null value."); return; }
        if (type <= 4) {
            constexpr size_t widths[]{0, 1, 2, 4, 8};
            const auto bits = widths[type] * 8;
            const int64_t maximum = bits == 64 ? std::numeric_limits<int64_t>::max() : (int64_t{1} << (bits - 1)) - 1;
            put(static_cast<uint64_t>(integer(data, -maximum - 1, maximum)), widths[type]);
        } else if (type == 5 || type == 6) {
            if (data.is_string()) {
                const auto bits = data.get<string>();
                const size_t digits = type == 5 ? 8 : 16;
                check(bits.starts_with("bits:0x") && bits.size() == digits + 7, "Use a numeric float or bits:0x followed by its exact hexadecimal width.");
                uint64_t raw = 0;
                for (const auto character : string_view(bits).substr(7)) {
                    const auto digit = character >= '0' && character <= '9' ? character - '0' : character >= 'a' && character <= 'f' ? character - 'a' + 10 : character >= 'A' && character <= 'F' ? character - 'A' + 10 : -1;
                    check(digit >= 0, "Invalid float bits.");
                    raw = (raw << 4) | static_cast<unsigned>(digit);
                }
                put(raw, type == 5 ? 4 : 8);
            } else {
                check(data.is_number(), "NBT floats require a numeric value.");
                const auto number = data.get<double>();
                check(std::isfinite(number) && (type == 6 || std::isfinite(static_cast<float>(number))), "NBT float is outside its type range.");
                put(type == 5 ? bit_cast<uint32_t>(static_cast<float>(number)) : bit_cast<uint64_t>(number), type == 5 ? 4 : 8);
            }
        } else if (type == 8) text(data);
        else {
            check(data.is_array() && data.size() <= 65536, "NBT compounds, lists and arrays require an array of entries.");
            if (type == 10) { for (const auto& child : data) tag(child, true, depth + 1); put(0, 1); return; }
            const unsigned element = type == 7 ? 1 : type == 11 ? 3 : type == 12 ? 4 : node_type(json{{"type", node.value("element", string{})}, {"value", nullptr}});
            check(element != 0 || data.empty(), "End lists must be empty.");
            if (type == 9) put(element, 1);
            put(data.size(), 4);
            for (const auto& child : data) {
                if (type == 9) { check(node_type(child) == element && !child.contains("name"), "List entries must match their element type and have no name."); value(child, element, depth + 1); }
                else value(json{{"type", TYPES[element]}, {"value", child}}, element, depth + 1);
            }
        }
    }

    size_t nodes = 0;
};

string string_value(const PacketField& field, const vector<byte>& bytes) {
    check(field.encoding && field.encoding->kind == "string", "Field is not an encoded string.");
    auto offset = field.encoding->offset;
    const auto end = offset + field.encoding->length;
    for (unsigned index = 0; index < 5; ++index) if (!(to_integer<unsigned int>(bytes.at(offset++)) & 128)) return string(reinterpret_cast<const char*>(bytes.data() + offset), end - offset);
    throw std::runtime_error("Invalid string length.");
}

PacketDocument document(const PacketField& field, const vector<byte>& bytes) {
    if (field.type.find("NBT anonymous tag") != string::npos || field.type.find("NBT named tag") != string::npos) return {PacketDocumentFormat::Nbt, nbt_tag(field, bytes).dump(2, ' ', true)};
    if (field.encoding && field.encoding->kind == "nbt_string") return {PacketDocumentFormat::NbtString, nbt_text(bytes, field.offset).dump(2, ' ', true)};
    const auto text = string_value(field, bytes);
    json value;
    try { value = parse(text); } catch (const json::exception&) {}
    if (value.is_object() || value.is_array()) return {PacketDocumentFormat::Json, text};
    return {PacketDocumentFormat::String, json(text).dump(2, ' ', true)};
}

}

expected<vector<string>, string> packet_document_paths(const MinecraftPacket& packet, const PacketContext& context) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        check(decoded.status == StructuredDecodeStatus::Complete, "Document editing requires a fully decoded packet layout. " + decoded.message);
        vector<string> paths;
        document_paths(decoded.fields, {}, paths);
        return paths;
    } catch (const std::exception& error) { return unexpected(string("Cannot open document: ") + error.what()); }
}

expected<PacketDocument, string> read_packet_document(const MinecraftPacket& packet, const PacketContext& context, string_view path) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        const auto result = document(select(decoded, path), packet.payload);
        check(result.text.size() <= 4194304, "Complete document exceeds the editor's 4 MiB limit.");
        return result;
    } catch (const std::exception& error) { return unexpected(string("Cannot open document: ") + error.what()); }
}

expected<vector<byte>, string> edit_packet_document(const MinecraftPacket& packet, const PacketContext& context, string_view path, string_view text) {
    try {
        const auto decoded = decode_packet_structure(packet, context, DOCUMENT_LIMITS);
        const auto& field = select(decoded, path);
        const auto original = document(field, packet.payload);
        const auto edited = parse(text);
        if (original.format == PacketDocumentFormat::Json ? text == original.text : edited.dump() == parse(original.text).dump()) return packet.payload;
        vector<byte> replacement;
        if (original.format == PacketDocumentFormat::Nbt || original.format == PacketDocumentFormat::NbtString) {
            NbtWriter writer;
            if (original.format == PacketDocumentFormat::Nbt) writer.tag(edited, field.type.find("NBT named tag") != string::npos);
            else writer.text(edited);
            replacement = std::move(writer.bytes);
        } else {
            check(original.format == PacketDocumentFormat::Json || edited.is_string(), "String fields require a JSON string.");
            const auto value = original.format == PacketDocumentFormat::Json ? string(text) : edited.get<string>();
            check(value.size() <= 65536, "String value exceeds the draft limit.");
            for (size_t length = value.size();;) {
                replacement.push_back(static_cast<byte>((length & 127) | (length >= 128 ? 128 : 0)));
                length >>= 7;
                if (!length) break;
            }
            for (const unsigned char character : value) replacement.push_back(static_cast<byte>(character));
        }
        check(field.offset <= packet.payload.size() && field.length <= packet.payload.size() - field.offset, "Invalid field byte range.");
        check(packet.payload.size() - field.length + replacement.size() <= 65536, "Edited packet exceeds the 64 KiB draft limit.");
        vector<byte> result(packet.payload.begin(), packet.payload.begin() + field.offset);
        result.insert(result.end(), replacement.begin(), replacement.end());
        result.insert(result.end(), packet.payload.begin() + field.offset + field.length, packet.payload.end());
        const auto checked = decode_packet_structure({packet.identifier, result}, context, DOCUMENT_LIMITS);
        check(checked.status == StructuredDecodeStatus::Complete, "Document edit makes the packet undecodable; the draft was not changed.");
        return result;
    } catch (const std::exception& error) { return unexpected(string("Document was not applied: ") + error.what()); }
}

}
