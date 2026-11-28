// SPDX-License-Identifier: MPL-2.0

#include "protocol/NbtDocument.hpp"

#include <bit>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace m1tmc::detail {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::hex;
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
using std::vector;

namespace {

constexpr size_t MAXIMUM_NBT_COLLECTION_ENTRIES = 65536;
constexpr size_t MAXIMUM_NBT_STRING_BYTES = 65535;
constexpr size_t MAXIMUM_NBT_STRING_UNITS = 65535;

constexpr string_view NBT_TYPES[]{
    "end",
    "byte",
    "short",
    "int",
    "long",
    "float",
    "double",
    "byte_array",
    "string",
    "list",
    "compound",
    "int_array",
    "long_array"
};

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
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
    static constexpr size_t MAXIMUM_NBT_DEPTH = 64;
    static constexpr size_t MAXIMUM_NBT_NODES = 131072;

    unsigned int node_type(const json& node) {
        check(
            node.is_object() &&
            node.contains("type") &&
            node.at("type").is_string() &&
            node.contains("value"),
            "Each NBT tag requires type and value."
        );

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
            check(
                value.size() == 1 &&
                value.contains("utf16") &&
                value.at("utf16").is_array(),
                "NBT strings require a JSON string or a utf16 unit array."
            );
            check(value.at("utf16").size() <= MAXIMUM_NBT_STRING_UNITS, "NBT string is too long.");

            for (const auto& unit : value.at("utf16")) {
                units.push_back(static_cast<uint32_t>(integer_value(unit, 0, 65535)));
            }

            return units;
        }

        check(value.is_string(), "NBT text requires a JSON string.");
        const string input = value.get<string>();
        check(input.size() <= MAXIMUM_DOCUMENT_PAYLOAD_BYTES, "NBT string is too long.");

        return nbt_utf16_units(input);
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
        check(bytes.size() + count <= MAXIMUM_DOCUMENT_PAYLOAD_BYTES, "NBT value exceeds the 64 KiB draft limit.");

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

    size_t nodes = 0;
};

uint64_t read_fixed_bytes(const vector<byte>& bytes, size_t offset, size_t count) {
    check(offset <= bytes.size() && count <= bytes.size() - offset && count <= 8, "Invalid field byte range.");
    uint64_t value = 0;

    for (size_t index = 0; index < count; ++index) {
        value = (value << 8) | to_integer<unsigned int>(bytes[offset + index]);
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

}

vector<uint32_t> nbt_utf16_units(string_view input) {
    vector<uint32_t> units;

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

vector<byte> encode_nbt_tag(const json& value, bool named) {
    NbtWriter writer;
    writer.write_tag(value, named);

    return move(writer.bytes);
}

vector<byte> encode_nbt_text(const json& value) {
    NbtWriter writer;
    writer.write_text(value);

    return move(writer.bytes);
}

}
