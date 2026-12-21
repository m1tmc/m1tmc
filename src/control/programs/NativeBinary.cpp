// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include "codec/Binary.hpp"
#include "codec/VarInt.hpp"
#include "protocol/NbtDocument.hpp"

#include <algorithm>
#include <bit>

namespace m1tmc::native {

using std::byte;
using std::int64_t;
using std::uint64_t;
using std::vector;

vector<byte> bytes_of(const json& value) {
    vector<byte> data;
    data.reserve(value.size());

    for (const auto& item : value) {
        data.push_back(static_cast<byte>(item.get<unsigned>()));
    }

    return data;
}

json byte_array(std::span<const byte> data) {
    if (data.size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
        throw std::invalid_argument("Result exceeds 4096 bytes.");
    }

    json::array_t result;
    result.reserve(data.size());

    for (const auto item : data) {
        result.emplace_back(std::to_integer<unsigned>(item));
    }

    return result;
}

namespace {

uint64_t field_bits(const json& value, size_t width, bool signed_value) {
    if (value.is_number_float()) {
        const auto number = static_cast<int64_t>(integer_bits(value));
        return checked(parse_integer_bits(std::to_string(number), width, signed_value));
    }

    return checked(parse_integer_bits(value.dump(), width, signed_value));
}

uint64_t mask(size_t width) {
    return ~uint64_t{0} >> (64 - width);
}

int64_t signed_value(uint64_t value, size_t width) {
    return std::bit_cast<int64_t>(sign_extend(value & mask(width), width));
}

}

json bits(string_view name, const json& args) {
    const auto value = integer_bits(args[0]);

    if (name == "bit_not") {
        return ~value;
    }

    if (name == "bit_and") {
        return value & integer_bits(args[1]);
    }

    if (name == "bit_or") {
        return value | integer_bits(args[1]);
    }

    if (name == "bit_xor") {
        return value ^ integer_bits(args[1]);
    }

    if (name == "shift_left") {
        return value << count(args[1], 63);
    }

    if (name == "shift_right") {
        return value >> count(args[1], 63);
    }

    const auto width = count(args[1], 64);

    if (width == 0) {
        throw std::invalid_argument("Bit width must be in 1..64.");
    }

    if (name == "signed_bits") {
        return signed_value(field_bits(args[0], width, false), width);
    }

    return field_bits(args[0], width, true) & mask(width);
}

namespace {

void byte_order(vector<byte>& bytes, const string& order) {
    if (order == "little") {
        std::reverse(bytes.begin(), bytes.end());
    } else if (order != "big") {
        throw std::invalid_argument("Use big or little byte order.");
    }
}

float checked_float(const json& input) {
    const auto value = decimal(input);
    const auto rounded = static_cast<float>(value);

    if ((input.is_number_integer() && rounded != value) || (rounded == 0 && value != 0)) {
        throw std::invalid_argument("The value loses integer precision or underflows in binary32.");
    }

    return rounded;
}

json encode_fixed(const json& args, bool floating) {
    const auto width = count(args[1], 8);
    uint64_t raw = 0;

    if (!floating) {
        raw = field_bits(args[0], width * 8, args[2].get<bool>());
    } else if (width == 8) {
        raw = std::bit_cast<uint64_t>(decimal(args[0]));
    } else if (width == 4) {
        raw = std::bit_cast<std::uint32_t>(checked_float(args[0]));
    } else {
        throw std::invalid_argument("Use 4 or 8 bytes for a floating-point value.");
    }

    vector<byte> data;
    append_fixed_bytes(data, raw, width);
    byte_order(data, text_of(args.back()));

    return byte_array(data);
}

json decode_fixed(vector<byte> data, const json& args, bool floating) {
    if (data.empty() || data.size() > 8) {
        throw std::invalid_argument("Expected 1..8 bytes.");
    }

    byte_order(data, text_of(args.back()));
    const auto value = fixed_bits(data);

    if (!floating) {
        if (args[1].get<bool>()) {
            return signed_value(value, data.size() * 8);
        }

        return value;
    }

    if (data.size() == 4) {
        return std::bit_cast<float>(static_cast<std::uint32_t>(value));
    }

    if (data.size() == 8) {
        return std::bit_cast<double>(value);
    }

    throw std::invalid_argument("Expected 4 or 8 bytes for a floating-point value.");
}

json variable_value(const auto& decoded, std::span<const byte> input, bool prefix) {
    if (!decoded || !*decoded) {
        throw std::invalid_argument("Truncated or overflowing variable integer.");
    }

    const auto& number = **decoded;
    const auto size = number.encoded_byte_count;

    if (size > 1 && input[size - 1] == byte{0}) {
        throw std::invalid_argument("Redundant variable integer encoding.");
    }

    if (prefix) {
        return json{{"value", number.value}, {"size", size}};
    }

    if (size != input.size()) {
        throw std::invalid_argument("Trailing bytes after variable integer.");
    }

    return number.value;
}

json pack_position(const json& args) {
    const auto x = field_bits(args[0], 26, true);
    const auto y = field_bits(args[1], 12, true);
    const auto z = field_bits(args[2], 26, true);

    return (x << 38) | ((z & mask(26)) << 12) | (y & mask(12));
}

json unpack_position(uint64_t packed) {
    return json{
        {"x", signed_value(packed >> 38, 26)},
        {"y", signed_value(packed, 12)},
        {"z", signed_value(packed >> 12, 26)}
    };
}

void check_nbt_numbers(const json& value) {
    if (!value.is_object() || !value.contains("value")) {
        return;
    }

    const auto& data = value.at("value");

    if (data.is_array()) {
        if (data.size() > MAXIMUM_COLLECTION_ENTRIES) {
            throw std::invalid_argument("NBT collections contain at most 1024 entries.");
        }

        for (const auto& child : data) {
            check_nbt_numbers(child);
        }

        return;
    }

    if (data.is_number() && value.contains("type")) {
        if (value.at("type") == "float") {
            checked_float(data);
        } else if (value.at("type") == "double") {
            decimal(data);
        }
    }
}

json decode_nbt(const vector<byte>& data, bool named) {
    const StructuredDecodeLimits limits{MAXIMUM_NATIVE_VALUE_NODES, MAXIMUM_NATIVE_VALUE_DEPTH, MAXIMUM_COLLECTION_ENTRIES, MAXIMUM_NATIVE_BYTE_VALUE_BYTES};
    const auto decoded = decode_nbt_structure(data, limits, named);

    if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed != data.size()) {
        throw std::invalid_argument("Expected one complete NBT tag within the native limits.");
    }

    auto result = detail::read_nbt_tag(decoded.fields.at(0), data);

    if (detail::encode_nbt_tag(result, named) != data) {
        throw std::invalid_argument("NBT tag cannot round-trip exactly.");
    }

    return result;
}

}

json binary(string_view name, const json& args, ProgramWork& work) {
    if (name == "pack_position") {
        return pack_position(args);
    }

    if (name == "unpack_position") {
        return unpack_position(integer_bits(args[0]));
    }

    if (name == "encode_integer" || name == "encode_float") {
        return encode_fixed(args, name == "encode_float");
    }

    if (name == "encode_varint") {
        const auto value = field_bits(args[0], 32, true);

        return byte_array(encode_varint(static_cast<std::int32_t>(value)));
    }

    if (name == "encode_varlong") {
        const auto value = field_bits(args[0], 64, true);

        return byte_array(encode_varlong(std::bit_cast<int64_t>(value)));
    }

    if (name == "encode_nbt") {
        check_nbt_numbers(args[0]);
        const auto data = detail::encode_nbt_tag(args[0], args[1].get<bool>());

        return byte_array(data);
    }

    auto data = bytes_of(args[0]);

    if (name == "decode_integer" || name == "decode_float") {
        return decode_fixed(std::move(data), args, name == "decode_float");
    }

    if (name == "decode_nbt") {
        work.charge(data.size() * 8);
        return decode_nbt(data, args[1].get<bool>());
    }

    if (name == "find_bytes") {
        const auto part = bytes_of(args[1]);

        if (part.empty()) {
            return 0;
        }

        const auto found = std::search(data.begin(), data.end(), part.begin(), part.end(), [&](byte left, byte right) {
            work.charge(1);
            return left == right;
        });

        return found == data.end() ? -1 : found - data.begin();
    }

    const bool prefix = args.size() == 2;
    const auto start = prefix ? count(args[1], data.size()) : 0;
    const auto input = std::span(data).subspan(start);

    if (name == "decode_varint" || name == "varint_at") {
        return variable_value(decode_varint(input), input, prefix);
    }

    return variable_value(decode_varlong(input), input, prefix);
}

}
