// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace m1tmc {

std::span<const NativeOperation> native_library() {
    static const NativeOperation operations[] = {
        {"pi", NativeCategory::Mathematics, "number", {}},
        {"e", NativeCategory::Mathematics, "number", {}},
        {"abs", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"sign", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"floor", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"ceil", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"round", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"trunc", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"sqrt", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"cbrt", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"exp", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"log", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"log2", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"log10", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"pow", NativeCategory::Mathematics, "number", {{"base", "number"}, {"exponent", "number"}}},
        {"sin", NativeCategory::Mathematics, "number", {{"radians", "number"}}},
        {"cos", NativeCategory::Mathematics, "number", {{"radians", "number"}}},
        {"tan", NativeCategory::Mathematics, "number", {{"radians", "number"}}},
        {"asin", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"acos", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"atan", NativeCategory::Mathematics, "number", {{"value", "number"}}},
        {"atan2", NativeCategory::Mathematics, "number", {{"y", "number"}, {"x", "number"}}},
        {"degrees", NativeCategory::Mathematics, "number", {{"radians", "number"}}},
        {"radians", NativeCategory::Mathematics, "number", {{"degrees", "number"}}},
        {"hypot", NativeCategory::Mathematics, "number", {{"x", "number"}, {"y", "number"}}},
        {"distance", NativeCategory::Mathematics, "number", {{"x1", "number"}, {"y1", "number"}, {"z1", "number"}, {"x2", "number"}, {"y2", "number"}, {"z2", "number"}}},
        {"lerp", NativeCategory::Mathematics, "number", {{"start", "number"}, {"end", "number"}, {"fraction", "number"}}},
        {"random", NativeCategory::Mathematics, "number", {{"seed", "number"}, {"index", "number"}}},
        {"random_bits", NativeCategory::Mathematics, "number", {{"seed", "number"}, {"index", "number"}}},

        {"sum", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"minimum", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"maximum", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"mean", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"median", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"mode", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"percentile", NativeCategory::Statistics, "number", {{"items", "list"}, {"percent", "number"}}},
        {"variance", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"stddev", NativeCategory::Statistics, "number", {{"items", "list"}}},
        {"covariance", NativeCategory::Statistics, "number", {{"x", "list"}, {"y", "list"}}},
        {"correlation", NativeCategory::Statistics, "number", {{"x", "list"}, {"y", "list"}}},

        {"lower", NativeCategory::Text, "string", {{"text", "string"}}},
        {"upper", NativeCategory::Text, "string", {{"text", "string"}}},
        {"trim", NativeCategory::Text, "string", {{"text", "string"}}},
        {"starts_with", NativeCategory::Text, "boolean", {{"text", "string"}, {"prefix", "string"}}},
        {"ends_with", NativeCategory::Text, "boolean", {{"text", "string"}, {"suffix", "string"}}},
        {"find", NativeCategory::Text, "number", {{"text", "string"}, {"part", "string"}}},
        {"characters", NativeCategory::Text, "number", {{"text", "string"}}},
        {"substring", NativeCategory::Text, "string", {{"text", "string"}, {"offset", "number"}, {"count", "number"}}},
        {"replace_text", NativeCategory::Text, "string", {{"text", "string"}, {"part", "string"}, {"replacement", "string"}}},
        {"split", NativeCategory::Text, "list", {{"text", "string"}, {"separator", "string"}}},
        {"join", NativeCategory::Text, "string", {{"items", "list"}, {"separator", "string"}}},
        {"fixed", NativeCategory::Text, "string", {{"value", "number"}, {"digits", "number"}}},
        {"codepoints", NativeCategory::Text, "list", {{"text", "string"}}},
        {"from_codepoints", NativeCategory::Text, "string", {{"points", "list"}}},
        {"matches", NativeCategory::Text, "boolean", {{"text", "string"}, {"pattern", "string"}}},

        {"choose", NativeCategory::Collections, "auto", {{"condition", "boolean"}, {"when_true", "auto"}, {"when_false", "auto"}}},
        {"inventory_update", NativeCategory::Collections, "object", {{"previous", "object"}, {"packet", "object"}}},
        {"region_summary", NativeCategory::Collections, "object", {{"region", "object"}, {"items", "object"}}},
        {"region_compare", NativeCategory::Collections, "object", {{"reference", "object"}, {"current", "object"}, {"limit", "number"}}},
        {"record_movement", NativeCategory::Collections, "list", {{"frames", "list"}, {"milliseconds", "number"}, {"position", "list"}}},
        {"movement_at", NativeCategory::Collections, "list", {{"frames", "list"}, {"milliseconds", "number"}}},
        {"combine", NativeCategory::Collections, "list", {{"left", "list"}, {"right", "list"}}},
        {"sublist", NativeCategory::Collections, "list", {{"items", "list"}, {"offset", "number"}, {"count", "number"}}},
        {"reverse", NativeCategory::Collections, "list", {{"items", "list"}}},
        {"sort", NativeCategory::Collections, "list", {{"items", "list"}}},
        {"sort_by", NativeCategory::Collections, "list", {{"records", "list"}, {"key", "string"}}},
        {"unique", NativeCategory::Collections, "list", {{"items", "list"}}},
        {"index_of", NativeCategory::Collections, "number", {{"items", "list"}, {"value", "auto"}}},
        {"remove_at", NativeCategory::Collections, "list", {{"items", "list"}, {"index", "number"}}},
        {"keys", NativeCategory::Collections, "list", {{"record", "object"}}},
        {"values", NativeCategory::Collections, "list", {{"record", "object"}}},
        {"has", NativeCategory::Collections, "boolean", {{"record", "object"}, {"key", "string"}}},
        {"remove_key", NativeCategory::Collections, "object", {{"record", "object"}, {"key", "string"}}},
        {"merge", NativeCategory::Collections, "object", {{"left", "object"}, {"right", "object"}}},
        {"persistent_entity", NativeCategory::Collections, "object", {{"host", "string"}, {"port", "number"}, {"uuid", "string"}}},
        {"is_null", NativeCategory::Collections, "boolean", {{"value", "auto"}}},

        {"bit_and", NativeCategory::Bits, "number", {{"left", "number"}, {"right", "number"}}},
        {"bit_or", NativeCategory::Bits, "number", {{"left", "number"}, {"right", "number"}}},
        {"bit_xor", NativeCategory::Bits, "number", {{"left", "number"}, {"right", "number"}}},
        {"bit_not", NativeCategory::Bits, "number", {{"value", "number"}}},
        {"shift_left", NativeCategory::Bits, "number", {{"value", "number"}, {"count", "number"}}},
        {"shift_right", NativeCategory::Bits, "number", {{"value", "number"}, {"count", "number"}}},
        {"signed_bits", NativeCategory::Bits, "number", {{"value", "number"}, {"width", "number"}}},
        {"unsigned_bits", NativeCategory::Bits, "number", {{"value", "number"}, {"width", "number"}}},

        {"encode_integer", NativeCategory::Binary, "bytes", {{"value", "number"}, {"width", "number"}, {"signed", "boolean"}, {"order", "string"}}},
        {"decode_integer", NativeCategory::Binary, "number", {{"data", "bytes"}, {"signed", "boolean"}, {"order", "string"}}},
        {"encode_float", NativeCategory::Binary, "bytes", {{"value", "number"}, {"width", "number"}, {"order", "string"}}},
        {"decode_float", NativeCategory::Binary, "number", {{"data", "bytes"}, {"order", "string"}}},
        {"encode_varint", NativeCategory::Binary, "bytes", {{"value", "number"}}},
        {"decode_varint", NativeCategory::Binary, "number", {{"data", "bytes"}}},
        {"encode_varlong", NativeCategory::Binary, "bytes", {{"value", "number"}}},
        {"decode_varlong", NativeCategory::Binary, "number", {{"data", "bytes"}}},
        {"varint_at", NativeCategory::Binary, "object", {{"data", "bytes"}, {"offset", "number"}}},
        {"varlong_at", NativeCategory::Binary, "object", {{"data", "bytes"}, {"offset", "number"}}},
        {"pack_position", NativeCategory::Binary, "number", {{"x", "number"}, {"y", "number"}, {"z", "number"}}},
        {"unpack_position", NativeCategory::Binary, "object", {{"packed", "number"}}},
        {"find_bytes", NativeCategory::Binary, "number", {{"data", "bytes"}, {"part", "bytes"}}},
        {"encode_nbt", NativeCategory::Binary, "bytes", {{"tag", "object"}, {"named", "boolean"}}},
        {"decode_nbt", NativeCategory::Binary, "object", {{"data", "bytes"}, {"named", "boolean"}}},

        {"hex", NativeCategory::Encoding, "string", {{"data", "bytes"}}},
        {"unhex", NativeCategory::Encoding, "bytes", {{"text", "string"}}},
        {"base64", NativeCategory::Encoding, "string", {{"data", "bytes"}}},
        {"unbase64", NativeCategory::Encoding, "bytes", {{"text", "string"}}},
        {"utf8", NativeCategory::Encoding, "bytes", {{"text", "string"}}},
        {"from_utf8", NativeCategory::Encoding, "string", {{"data", "bytes"}}},
        {"to_json", NativeCategory::Encoding, "string", {{"value", "auto"}}},
        {"parse_json", NativeCategory::Encoding, "auto", {{"text", "string"}}},
        {"encode_uuid", NativeCategory::Encoding, "bytes", {{"text", "string"}}},
        {"decode_uuid", NativeCategory::Encoding, "string", {{"data", "bytes"}}},
        {"zlib_compress", NativeCategory::Encoding, "bytes", {{"data", "bytes"}}},
        {"zlib_decompress", NativeCategory::Encoding, "bytes", {{"data", "bytes"}}},
        {"crc32", NativeCategory::Encoding, "number", {{"data", "bytes"}}},
        {"sha256", NativeCategory::Encoding, "bytes", {{"data", "bytes"}}},

        {"parse_timestamp", NativeCategory::Time, "number", {{"text", "string"}}},
        {"format_timestamp", NativeCategory::Time, "string", {{"unix_us", "number"}}},
        {"duration_ms", NativeCategory::Time, "number", {{"text", "string"}}},
        {"format_duration", NativeCategory::Time, "string", {{"milliseconds", "number"}}},
        {"elapsed_ms", NativeCategory::Time, "number", {{"start_us", "number"}, {"end_us", "number"}}}
    };

    return operations;
}

const NativeOperation* native_library_operation(std::string_view name) {
    const auto operations = native_library();
    const auto found = std::ranges::find(operations, name, &NativeOperation::name);

    return found == operations.end() ? nullptr : &*found;
}

void ProgramWork::charge(std::size_t units) {
    if (permission && !permission->load()) {
        throw std::invalid_argument("Execution was cancelled.");
    }

    if (units > remaining) {
        throw std::invalid_argument("Native operation work budget exhausted.");
    }

    remaining -= units;
}

namespace native {

const string& text_of(const json& value) {
    return value.get_ref<const string&>();
}

double decimal(const json& value) {
    if (!value.is_number() || std::abs(value.get<double>()) > MAXIMUM_EXACT_DECIMAL || !std::isfinite(value.get<double>())) {
        throw std::invalid_argument("Expected a finite number within the exact decimal range.");
    }

    return value.get<double>();
}

std::uint64_t integer_bits(const json& value) {
    if (value.is_number_integer()) {
        return value.get<std::uint64_t>();
    }

    const auto number = decimal(value);

    if (std::trunc(number) != number) {
        throw std::invalid_argument("Expected an integer.");
    }

    return static_cast<std::int64_t>(number);
}

size_t count(const json& value, size_t maximum) {
    const auto amount = integer_bits(value);

    if (amount > maximum) {
        throw std::invalid_argument("Expected an integer in 0.." + std::to_string(maximum) + ".");
    }

    return static_cast<size_t>(amount);
}

size_t offset(const json& start, const json& length, size_t size) {
    const auto index = count(start, size);
    count(length, size - index);

    return index;
}

json arithmetic(string_view operation, const json& left, const json& right) {
    return checked(program_numeric_operation(operation, left, right));
}

bool less(const json& left, const json& right) {
    if (left.is_number()) {
        return arithmetic("less", left, right).get<bool>();
    }

    return left < right;
}

void charge_value(ProgramWork& work, const json& value, size_t factor, size_t depth) {
    if (depth > MAXIMUM_NATIVE_VALUE_DEPTH) {
        throw std::invalid_argument("Native value is nested too deeply.");
    }

    work.charge(factor);

    if (value.is_string()) {
        work.charge(text_of(value).size() * factor);
    } else if (value.is_structured()) {
        for (auto item = value.begin(); item != value.end(); ++item) {
            if (value.is_object()) {
                work.charge(item.key().size() * factor);
            }

            charge_value(work, *item, factor, depth + 1);
        }
    }
}

namespace {

json execute(const NativeOperation& operation, json& args, ProgramWork& work) {
    const auto name = operation.name;

    switch (operation.category) {
        case NativeCategory::Mathematics:
            return mathematics(name, args);
        case NativeCategory::Statistics:
            return statistics(name, args);
        case NativeCategory::Text:
            return text(name, args, work);
        case NativeCategory::Collections:
            if (name == "choose") {
                return std::move(args[args[0].get<bool>() ? 1 : 2]);
            }
            if (name == "inventory_update") {
                return inventory_update(args[0], args[1], work);
            }
            if (name == "region_summary") {
                return region_summary(args[0], args[1], work);
            }
            if (name == "region_compare") {
                return region_compare(args[0], args[1], count(args[2], 256), work);
            }
            return collections(name, args);
        case NativeCategory::Bits:
            return bits(name, args);
        case NativeCategory::Binary:
            return binary(name, args, work);
        case NativeCategory::Encoding:
            return encoding(name, args, work);
        case NativeCategory::Time:
            return time_value(name, args);
    }

    throw std::invalid_argument("Unsupported operation.");
}

}

std::expected<json, string> evaluate(const NativeOperation& operation, json arguments, bool validate_only, ProgramWork& work) {
    const auto name = string(operation.name);

    try {
        for (size_t index = 0; index < arguments.size(); ++index) {
            const auto& argument = arguments[index];
            const auto& parameter = operation.parameters[index];

            if (validate_only && argument.is_null()) {
                continue;
            }

            if (parameter.type != "auto" && !program_input_matches(argument, parameter.type)) {
                return std::unexpected(name + " expects " + string(parameter.type) + " for " + string(parameter.name) + ".");
            }

            if (parameter.type == "bytes" && argument.size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
                return std::unexpected(name + " requires at most 4096 bytes.");
            }
        }

        if (validate_only) {
            if (operation.result == "auto") {
                return json(nullptr);
            }

            return program_input_placeholder(operation.result);
        }

        work.charge(32);

        const bool orders = name == "sort" || name == "sort_by" || name == "unique" ||
            name == "mode" || name == "median" || name == "percentile";

        for (const auto& argument : arguments) {
            charge_value(work, argument, orders ? 1 + std::bit_width(argument.size()) : 1);
        }

        auto result = execute(operation, arguments, work);
        charge_value(work, result, 1);

        if (operation.result != "auto" && !program_input_matches(result, operation.result)) {
            return std::unexpected(name + " result exceeds its type or size limit.");
        }

        if (result.is_structured()) {
            if (const auto valid = validate_program_native_value(result); !valid) {
                return std::unexpected(name + " failed. " + valid.error());
            }
        }

        work.charge(0);
        return result;
    } catch (const std::exception& error) {
        return std::unexpected(name + " failed. " + error.what());
    }
}

}
}
