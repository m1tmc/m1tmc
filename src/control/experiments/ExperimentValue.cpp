// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentValue.hpp"

#include "NativeOperations.hpp"
#include "capture/CaptureReader.hpp"
#include "codec/Binary.hpp"
#include "codec/FloatParsing.hpp"
#include "control/EntityAliases.hpp"
#include "control/ExperimentExpression.hpp"
#include "control/ExperimentScript.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldCapabilities.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_EXPRESSION_DEPTH = 16;
constexpr size_t MAXIMUM_EXPRESSION_NODES = 128;
constexpr size_t MAXIMUM_VARIABLE_NAME_CHARACTERS = 32;
constexpr size_t MAXIMUM_CAPTURE_PAYLOAD_BYTES = 64 * 1024;

bool name_letter(char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_';
}

bool name_character(char value) {
    return name_letter(value) || (value >= '0' && value <= '9');
}

expected<double, string> bounded_value(double value) {
    if (!std::isfinite(value) || std::abs(value) > MAXIMUM_EXACT_DECIMAL) {
        return unexpected("Numeric value must be finite and within +/-9007199254740991.");
    }

    return value;
}

using nlohmann::json;

struct Integer {
    std::uint64_t magnitude;
    bool negative;

    explicit Integer(const json& value) {
        negative = !value.is_number_unsigned() && value.get<std::int64_t>() < 0;
        const auto bits = value.get<std::uint64_t>();
        magnitude = negative ? 0 - bits : bits;
    }

    expected<json, string> result() const {
        if (!negative || !magnitude) {
            return json(magnitude);
        }

        constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
        constexpr auto limit = std::uint64_t{1} << 63;

        if (magnitude > limit) {
            return unexpected("Signed integer overflow.");
        }

        return json(magnitude == limit ? minimum : -static_cast<std::int64_t>(magnitude));
    }
};

expected<json, string> integer_operation(string_view operation, Integer left, Integer right) {
    const bool equal = left.negative == right.negative && left.magnitude == right.magnitude;
    const bool less = left.negative != right.negative ? left.negative :
        left.negative ? left.magnitude > right.magnitude : left.magnitude < right.magnitude;

    if (operation == "equal") {
        return json(equal);
    }
    if (operation == "not_equal") {
        return json(!equal);
    }
    if (operation == "less") {
        return json(less);
    }
    if (operation == "less_equal") {
        return json(less || equal);
    }
    if (operation == "greater") {
        return json(!less && !equal);
    }
    if (operation == "greater_equal") {
        return json(!less);
    }

    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();

    if (operation == "add" || operation == "subtract") {
        if (operation == "subtract") {
            right.negative = !right.negative;
        }

        if (left.magnitude < right.magnitude) {
            std::swap(left, right);
        }

        if (left.negative != right.negative) {
            left.magnitude -= right.magnitude;
        } else if (left.magnitude > maximum - right.magnitude) {
            return unexpected("Integer overflow.");
        } else {
            left.magnitude += right.magnitude;
        }

        return left.result();
    }

    if (operation == "multiply") {
        if (right.magnitude && left.magnitude > maximum / right.magnitude) {
            return unexpected("Integer overflow.");
        }

        left.magnitude *= right.magnitude;
        left.negative = left.negative != right.negative;
        return left.result();
    }

    if (!right.magnitude) {
        return unexpected("Division by zero.");
    }

    if (operation == "remainder") {
        left.magnitude %= right.magnitude;
        return left.result();
    }

    left.negative = left.negative != right.negative;

    if (left.magnitude % right.magnitude == 0) {
        left.magnitude /= right.magnitude;
        return left.result();
    }

    if (left.magnitude > MAXIMUM_EXACT_DECIMAL || right.magnitude > MAXIMUM_EXACT_DECIMAL) {
        return unexpected("Division would lose integer precision.");
    }

    const double quotient = static_cast<double>(left.magnitude) / static_cast<double>(right.magnitude);
    return json(left.negative ? -quotient : quotient);
}

expected<double, string> capture_fixed_number(const MinecraftPacket& packet, const PacketFieldEncoding& encoding) {
    size_t width = 8;

    if (encoding.kind == "f32") {
        width = 4;
    }

    if (encoding.length != width ||
        encoding.offset > packet.payload.size() ||
        width > packet.payload.size() - encoding.offset) {
        return unexpected("Invalid numeric field range.");
    }

    const auto bits = fixed_bits(std::span(packet.payload).subspan(encoding.offset, width));

    if (encoding.kind == "u64") {
        if (bits > static_cast<std::uint64_t>(MAXIMUM_EXACT_DECIMAL)) {
            return unexpected("Integer exceeds the exact script numeric range.");
        }

        return static_cast<double>(bits);
    }

    if (encoding.kind == "f32") {
        const float value = std::bit_cast<float>(static_cast<std::uint32_t>(bits));

        return bounded_value(static_cast<double>(value));
    }

    return bounded_value(std::bit_cast<double>(bits));
}

size_t collection_input_count(string_view operation) {
    if (operation == "empty") {
        return 0;
    }

    if (operation == "length") {
        return 1;
    }

    if (operation == "replace") {
        return 4;
    }

    if (operation == "put" || operation == "slice") {
        return 3;
    }

    return 2;
}

expected<nlohmann::json, string> evaluate_unary_operation(string_view operation, const nlohmann::json& operand, const ExperimentEntityReader& entity_reader) {
    using nlohmann::json;

    if (operation == "select_entity") {
        const auto& query = operand.get_ref<const string&>();

        if (query.empty() || query.size() > 256) {
            return unexpected("Provide a tracker filter of 1 to 256 bytes.");
        }

        return json{{"kind", "entity_query"}, {"filter", query}};
    }

    if (operation == "resolve_entity") {
        if (!entity_reader) {
            return unexpected("Entity selection is unavailable in this execution context.");
        }

        const auto kind = operand.value("kind", json{});

        if (kind != "entity_query" && kind != "entity_selector") {
            return unexpected("resolve_entity requires a persistent or dynamic selector.");
        }

        return entity_reader(operand);
    }

    if (operation == "entity_state") {
        if (!experiment_entity_reference(operand)) {
            return unexpected("Read live entity state requires a tracked reference created from World or Entities.");
        }
        if (!entity_reader) {
            return unexpected("Live entity state is unavailable in this execution context.");
        }
        return entity_reader(operand);
    }

    if (operation == "positive") {
        return operand;
    }

    if (operation == "negate") {
        if (operand.is_number_integer() && operand != 0) {
            Integer value(operand);
            value.negative = !value.negative;
            return value.result();
        }

        return json(-operand.get<double>());
    }

    if (operation == "integer") {
        const auto& text = operand.get_ref<const string&>();
        const auto number = json::parse(text, nullptr, false);

        if (!number.is_number_integer() || number.dump() != text) {
            return unexpected("Expected a signed or unsigned 64-bit decimal integer.");
        }

        return number;
    }

    if (operation == "not") {
        return json(!operand.get<bool>());
    }

    if (operation == "to_string") {
        if (operand.is_boolean()) {
            return json(operand.get<bool>() ? "true" : "false");
        }
        return json(experiment_number_text(operand));
    }

    const auto& text = operand.get_ref<const string&>();

    if (operation == "to_boolean") {
        if (text != "true" && text != "false") {
            return unexpected("Boolean conversion requires exactly true or false.");
        }
        return json(text == "true");
    }

    double number = 0;
    const auto parsed = parse_float(text.data(), text.data() + text.size(), number);

    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
        return unexpected("Number conversion requires a complete decimal number without whitespace.");
    }

    const auto checked = bounded_value(number);

    if (!checked) {
        return unexpected(checked.error());
    }

    return json(*checked);
}

expected<nlohmann::json, string> evaluate_binary_operation(string_view operation, string_view type, const nlohmann::json& left, const nlohmann::json& right, bool validate_only) {
    using nlohmann::json;
    if ((type == "number" && !right.is_number()) ||
        (type == "boolean" && !right.is_boolean()) ||
        (type == "string" && !right.is_string()) ||
        (type == "bytes" && !experiment_input_matches(right, "bytes"))) {
        return unexpected("Operation inputs must have the same type.");
    }

    if (type == "number") {
        if (validate_only) {
            const auto output = experiment_operation_type(operation, type);
            return experiment_input_placeholder(*output);
        }

        return experiment_numeric_operation(operation, left, right);
    }

    if (operation == "equal") {
        return json(left == right);
    }

    if (operation == "not_equal") {
        return json(left != right);
    }

    if (operation == "and") {
        return json(left.get<bool>() && right.get<bool>());
    }

    if (operation == "or") {
        return json(left.get<bool>() || right.get<bool>());
    }

    if (operation == "concat" && type == "bytes") {
        if (left.size() + right.size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
            return unexpected("Byte concatenation exceeds 4096 bytes.");
        }

        auto result = left;
        result.insert(result.end(), right.begin(), right.end());

        return result;
    }

    if (operation == "contains" || operation == "concat") {
        const auto& left_text = left.get_ref<const string&>();
        const auto& right_text = right.get_ref<const string&>();

        if (operation == "contains") {
            return json(left_text.find(right_text) != string::npos);
        }

        if (validate_only) {
            return json("");
        }

        if (left_text.size() + right_text.size() > MAXIMUM_NATIVE_STRING_BYTES) {
            return unexpected("String concatenation exceeds the 4096-byte value limit.");
        }

        return json(left_text + right_text);
    }

    return unexpected("Unsupported binary operation.");
}

expected<void, string> validate_native_value(const nlohmann::json& value, bool allow_captured_payloads) {
    std::vector<std::pair<const nlohmann::json*, std::size_t>> pending{{&value, 0}};
    std::size_t nodes = 0;

    while (!pending.empty()) {
        const auto [item, depth] = pending.back();
        pending.pop_back();

        if (allow_captured_payloads && item->size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES && experiment_input_matches(*item, "bytes")) {
            continue;
        }

        const bool bytes = item->is_array() &&
            item->size() <= MAXIMUM_NATIVE_BYTE_VALUE_BYTES &&
            experiment_input_matches(*item, "bytes");
        const auto collection_limit = bytes ? MAXIMUM_NATIVE_BYTE_VALUE_BYTES : MAXIMUM_COLLECTION_ENTRIES;

        if (++nodes > MAXIMUM_NATIVE_VALUE_NODES ||
            depth > MAXIMUM_NATIVE_VALUE_DEPTH ||
            (item->is_structured() && item->size() > collection_limit)) {
            return unexpected("Native value exceeds nesting, node or collection limits.");
        }

        if (item->is_object()) {
            for (const auto& [key, child] : item->items()) {
                if (key.size() > MAXIMUM_NATIVE_STRING_BYTES) {
                    return unexpected("Native object keys exceed 4096 bytes.");
                }

                pending.emplace_back(&child, depth + 1);
            }
        } else if (item->is_array()) {
            for (const auto& child : *item) {
                pending.emplace_back(&child, depth + 1);
            }
        } else if (!item->is_null() && experiment_input_type(*item).empty()) {
            return unexpected("Native value contains an unsupported, oversized or nonfinite scalar.");
        }
    }

    try {
        if (value.dump().size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
            return unexpected("Native value exceeds the 1 MiB input budget.");
        }
    } catch (const nlohmann::json::exception&) {
        return unexpected("Native value contains invalid observation text.");
    }

    return {};
}

expected<nlohmann::json, string> evaluate_collection_operation(string_view operation, string_view type, string_view value_type, string_view output_type, nlohmann::json values, bool validate_only) {
    using nlohmann::json;

    if (operation == "empty") {
        return *experiment_input_placeholder(type);
    }

    if (!experiment_input_matches(values[0], type)) {
        return unexpected("Collection input differs from its port type.");
    }

    if (operation == "slice" || operation == "replace") {
        for (size_t index = 1; index <= 2; ++index) {
            if (validate_only && values[index].is_null()) {
                continue;
            }

            if (!values[index].is_number() ||
                values[index].get<double>() < 0 ||
                values[index].get<double>() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES ||
                std::floor(values[index].get<double>()) != values[index].get<double>()) {
                return unexpected("Byte offset and length require integers within 0..4096.");
            }
        }

        const bool check_replacement = operation == "replace" && !(validate_only && values[3].is_null());

        if (values[0].size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES ||
            (check_replacement && (!experiment_input_matches(values[3], "bytes") || values[3].size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES))) {
            return unexpected("Byte operations require Bytes inputs within 4096 bytes.");
        }

        if (validate_only) {
            return json::array();
        }

        const auto offset = static_cast<size_t>(values[1].get<double>());
        const auto length = static_cast<size_t>(values[2].get<double>());

        if (offset > values[0].size() || length > values[0].size() - offset) {
            return unexpected("Byte range exceeds the input payload.");
        }

        if (operation == "slice") {
            return json(values[0].begin() + offset, values[0].begin() + offset + length);
        }

        if (values[0].size() - length + values[3].size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
            return unexpected("Byte replacement exceeds 4096 bytes.");
        }

        auto result = std::move(values[0]);
        result.erase(result.begin() + offset, result.begin() + offset + length);
        result.insert(result.begin() + offset, values[3].begin(), values[3].end());

        return result;
    }

    if ((operation == "append" || operation == "put") && !experiment_input_matches(values.back(), value_type)) {
        return unexpected("Collection element differs from its port type.");
    }

    if ((operation == "put" || operation == "lookup") && !(validate_only && values[1].is_null())) {
        if (type == "object") {
            if (!values[1].is_string() || values[1].get_ref<const string&>().size() > MAXIMUM_NATIVE_STRING_BYTES) {
                return unexpected("Object keys require a string of at most 4096 bytes.");
            }
        } else if (!values[1].is_number() ||
            values[1].get<double>() < 0 ||
            std::floor(values[1].get<double>()) != values[1].get<double>() ||
            values[1].get<double>() > 65535) {
            return unexpected("List indices require nonnegative integers within 0..65535.");
        }
    }

    if (validate_only) {
        return *experiment_input_placeholder(output_type);
    }

    json result = std::move(values[0]);

    if (operation == "length") {
        return json(type == "string" ? result.get_ref<const string&>().size() : result.size());
    }

    if (operation == "append") {
        if (result.size() >= MAXIMUM_COLLECTION_ENTRIES) {
            return unexpected("Lists contain at most 1024 elements.");
        }
        result.push_back(std::move(values[1]));
    } else if (operation == "put" || operation == "lookup") {
        json* selected = nullptr;
        if (type == "object") {
            const auto key = values[1].get<string>();

            if (operation == "put") {
                if (!result.contains(key) && result.size() >= MAXIMUM_COLLECTION_ENTRIES) {
                    return unexpected("Objects contain at most 1024 properties.");
                }

                result[key] = std::move(values[2]);
            }

            const auto found = result.find(key);

            if (found != result.end()) {
                selected = &*found;
            }
        } else {
            const auto index = static_cast<size_t>(values[1].get<double>());
            if (index < result.size()) {
                selected = &result[index];

                if (operation == "put") {
                    *selected = std::move(values[2]);
                }
            }
        }

        if (!selected) {
            return unexpected("Collection key or index is missing.");
        }

        if (operation == "lookup") {
            if (value_type != "auto" && !experiment_input_matches(*selected, value_type)) {
                return unexpected("Collection lookup differs from its result port type.");
            }
            return *selected;
        }
    }

    if (const auto valid = validate_native_value(result, true); !valid) {
        return unexpected(valid.error());
    }

    return result;
}

}

expected<json, string> experiment_numeric_operation(string_view operation, const json& left, const json& right) {
    if (!left.is_number() || !right.is_number() || !experiment_operation_type(operation, "number") || experiment_operation_unary(operation)) {
        return unexpected("Expected a binary numeric operation.");
    }

    if (left.is_number_integer() && right.is_number_integer()) {
        return integer_operation(operation, Integer(left), Integer(right));
    }

    if (operation == "remainder") {
        return unexpected("Remainder requires integer operands.");
    }

    if (!bounded_value(left.get<double>()) || !bounded_value(right.get<double>())) {
        return unexpected("Mixed decimal arithmetic would lose integer precision.");
    }

    if (operation == "equal") {
        return json(left == right);
    }

    if (operation == "not_equal") {
        return json(left != right);
    }

    const double left_number = left.get<double>();
    const double right_number = right.get<double>();

    if (operation == "less") {
        return json(left_number < right_number);
    }

    if (operation == "less_equal") {
        return json(left_number <= right_number);
    }

    if (operation == "greater") {
        return json(left_number > right_number);
    }

    if (operation == "greater_equal") {
        return json(left_number >= right_number);
    }

    if (operation == "divide" && right_number == 0) {
        return unexpected("Division by zero.");
    }

    double result = 0;

    if (operation == "add") {
        result = left_number + right_number;
    } else if (operation == "subtract") {
        result = left_number - right_number;
    } else if (operation == "multiply") {
        result = left_number * right_number;
    } else {
        result = left_number / right_number;
    }

    const auto checked = bounded_value(result);

    if (!checked) {
        return unexpected(checked.error());
    }

    return json(*checked);
}

expected<nlohmann::json, string> experiment_packet_field_value(const MinecraftPacket& packet, const PacketField& field) {
    if (field.vector_value) {
        const auto& [x, y, z] = *field.vector_value;
        return nlohmann::json{{"x", x}, {"y", y}, {"z", z}};
    }

    const auto& readable = field.read_encoding ? field.read_encoding : field.encoding;

    if (!readable) {
        return unexpected("Field has no supported value representation.");
    }

    const auto& encoding = *readable;
    const auto& kind = encoding.kind;

    if (kind == "buffer" || kind == "utf8") {
        if (encoding.offset > packet.payload.size() || encoding.length > packet.payload.size() - encoding.offset) {
            return unexpected("Invalid decoded value range.");
        }

        const auto data = std::span(packet.payload).subspan(encoding.offset, encoding.length);

        if (kind == "utf8") {
            return nlohmann::json(data.empty() ? string{} : string(reinterpret_cast<const char*>(data.data()), data.size()));
        }

        auto value = nlohmann::json::array();
        auto& bytes = value.get_ref<nlohmann::json::array_t&>();
        bytes.reserve(data.size());

        for (const auto byte : data) {
            bytes.emplace_back(std::to_integer<unsigned>(byte));
        }

        return value;
    }

    if (kind == "UUID") {
        return nlohmann::json(field.value);
    }

    if (kind == "string" || kind == "nbt_string") {
        if (field.encoding) {
            return read_packet_text_value(field, packet.payload);
        }

        PacketField text;
        text.encoding = encoding;
        return read_packet_text_value(text, packet.payload);
    }

    if ((kind == "bool" || kind == "bit") &&
        field.integer &&
        (*field.integer == 0 || *field.integer == 1)) {
        return nlohmann::json(*field.integer == 1);
    }

    if (kind == "f32" ||
        kind == "f64" ||
        kind == "u64") {
        const auto value = capture_fixed_number(packet, encoding);

        if (!value) {
            return unexpected(value.error());
        }
        return nlohmann::json(*value);
    }

    if (!field.integer ||
        kind == "bool" ||
        kind == "bit") {
        return unexpected("Capture supports numeric fields only.");
    }

    if (kind == "packed_u" && *field.integer < 0) {
        return unexpected("Unsigned integer exceeds the exact script numeric range.");
    }

    if (*field.integer < -MAXIMUM_EXACT_DECIMAL || *field.integer > MAXIMUM_EXACT_DECIMAL) {
        return unexpected("Integer exceeds the exact script numeric range.");
    }

    return nlohmann::json(static_cast<double>(*field.integer));
}

string experiment_input_type(const nlohmann::json& value) {
    if (value.is_boolean()) {
        return "boolean";
    }

    if (value.is_number_integer() || (value.is_number_float() && bounded_value(value.get<double>()))) {
        return "number";
    }

    if (value.is_string() && value.get_ref<const string&>().size() <= MAXIMUM_NATIVE_STRING_BYTES) {
        return "string";
    }

    if (value.is_object()) {
        return "object";
    }

    if (value.is_array() &&
        value.size() <= MAXIMUM_CAPTURE_PAYLOAD_BYTES &&
        std::all_of(value.begin(), value.end(), [](const auto& byte) { return byte.is_number_integer() && byte.template get<std::uint64_t>() <= 255; })) {
        return "bytes";
    }

    if (value.is_array() && value.size() <= MAXIMUM_COLLECTION_ENTRIES) {
        return "list";
    }

    return {};
}

bool experiment_list_literal(const nlohmann::json& value) {
    return value.is_array() && value.size() <= MAXIMUM_COLLECTION_ENTRIES && std::all_of(value.begin(), value.end(), [](const auto& item) {
        const auto type = experiment_input_type(item);
        return type == "number" || type == "boolean" || type == "string";
    });
}

bool experiment_input_matches(const nlohmann::json& value, string_view type) {
    return !type.empty() && (type == "list" ? value.is_array() && value.size() <= MAXIMUM_COLLECTION_ENTRIES : experiment_input_type(value) == type);
}

expected<void, string> validate_experiment_native_value(const nlohmann::json& value) {
    return validate_native_value(value, false);
}

expected<string, string> experiment_collection_type(string_view operation, string_view input_type, string_view value_type) {
    if (!experiment_input_placeholder(value_type)) {
        return unexpected("Unsupported collection element type.");
    }

    if ((operation == "slice" || operation == "replace") && input_type == "bytes") {
        return "bytes";
    }

    if (operation == "empty" && (input_type == "list" || input_type == "object")) {
        return string(input_type);
    }

    if (operation == "length" && (input_type == "list" || input_type == "object" || input_type == "bytes" || input_type == "string")) {
        return "number";
    }

    if ((operation == "append" && input_type == "list") || (operation == "put" && (input_type == "list" || input_type == "object"))) {
        return string(input_type);
    }

    if (operation == "lookup" && (input_type == "list" || input_type == "object" || (input_type == "bytes" && value_type == "number"))) {
        return string(value_type);
    }

    return unexpected("Unsupported collection operation or input type.");
}

expected<nlohmann::json, string> experiment_input_placeholder(string_view type) {
    if (type == "number") {
        return nlohmann::json(0.0);
    }
    if (type == "boolean") {
        return nlohmann::json(false);
    }
    if (type == "string") {
        return nlohmann::json("");
    }
    if (type == "object") {
        return nlohmann::json::object();
    }
    if (type == "bytes" || type == "list") {
        return nlohmann::json::array();
    }
    return unexpected("Unsupported input value type.");
}

expected<nlohmann::json, string> experiment_packet_value(const PlayPacketEvent& event) {
    using nlohmann::json;
    if (event.original.payload.size() > MAXIMUM_CAPTURE_PAYLOAD_BYTES || event.session_id.size() > 512) {
        return unexpected("Packet input exceeds its 64 KiB payload or session identity limit.");
    }

    const auto& original = event.original;
    const MinecraftPacket packet{original.identifier, original.payload};

    const auto decoded = decode_packet_structure(packet, original.context);
    string status = "unknown";

    if (event.decode_error || decoded.status == StructuredDecodeStatus::Malformed) {
        status = "malformed";
    } else if (decoded.status == StructuredDecodeStatus::Complete) {
        status = "complete";
    } else if (decoded.status == StructuredDecodeStatus::Partial) {
        status = "partial";
    }

    string state = "unknown";

    switch (original.context.state) {
        case ProtocolState::Handshake:
            state = "handshake";
            break;
        case ProtocolState::Status:
            state = "status";
            break;
        case ProtocolState::Login:
            state = "login";
            break;
        case ProtocolState::Configuration:
            state = "configuration";
            break;
        case ProtocolState::Play:
            state = "play";
            break;
    }

    json result{
        {"id", original.identifier},
        {"name", original.name ? json(*original.name) : json(nullptr)},
        {"direction", original.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
        {"state", state},
        {"protocolVersion", original.context.protocol_version},
        {"sessionId", event.session_id},
        {"sequence", std::to_string(event.sequence)},
        {"protocolGeneration", event.protocol_generation ? json(std::to_string(*event.protocol_generation)) : json(nullptr)},
        {"timestampUnixUs", std::to_string(event.timestamp_unix_us)},
        {"elapsedUs", std::to_string(event.elapsed_us)},
        {"droppedEventsBefore", std::to_string(event.dropped_events_before)},
        {"origin", event.origin == PlayPacketOrigin::Received ? "received" : event.origin == PlayPacketOrigin::Injected ? "injected" : "synthetic"},
        {"payloadSize", original.payload.size()},
        {"payload", json::array()},
        {"decodeStatus", status},
        {"decodeMessage", decoded.message},
        {"fields", json::object()},
        {"exactFields", json::object()},
        {"unavailableFields", json::object()}
    };

    auto& payload = result["payload"].get_ref<json::array_t&>();
    payload.reserve(original.payload.size());

    for (const auto byte : original.payload) {
        payload.emplace_back(std::to_integer<unsigned>(byte));
    }

    if (status == "complete") {
        std::set<string> seen;

        const auto collect = [&](const auto& self, const std::vector<PacketField>& fields, const string& prefix) -> void {
            for (const auto& field : fields) {
                const auto path = packet_field_path(prefix, field.name);

                if (!seen.insert(path).second) {
                    result["fields"].erase(path);
                    result["exactFields"].erase(path);
                    result["unavailableFields"][path] = "Ambiguous field path.";
                } else {
                    if (auto exact = packet_exact_integer_text(field)) {
                        result["exactFields"][path] = *exact;
                    }

                    const auto value = experiment_packet_field_value(packet, field);

                    if (value && !experiment_input_type(*value).empty()) {
                        result["fields"][path] = *value;
                    } else {
                        result["unavailableFields"][path] = value ? "Field exceeds supported value limits." : value.error();
                    }
                }

                self(self, field.children, path);
            }
        };

        collect(collect, decoded.fields, {});
    }

    return result;
}

expected<nlohmann::json, string> experiment_packet_value(const CaptureRecord& record) {
    if (record.event != "play_packet_processed" || !record.original) {
        return unexpected("Offline inputs require original processed packet observations, not injection or delivery records.");
    }

    if (!record.original->payload) {
        return unexpected(record.context.state == ProtocolState::Login ? "Login payload unavailable: sensitive bytes were excluded from this capture." : "Original payload unavailable in this capture; missing bytes cannot be replayed.");
    }

    if (record.original->payload->size() > MAXIMUM_CAPTURE_PAYLOAD_BYTES ||
        record.original->payload_size != record.original->payload->size() ||
        record.session.empty() ||
        record.sequence == 0) {
        return unexpected("Recorded packet has an invalid identity or exceeds its 64 KiB payload limit.");
    }

    PlayPacketEvent event;
    event.session_id = record.session;
    event.sequence = record.sequence;
    event.original = {record.context, record.original->identifier, {}, *record.original->payload};

    const auto original = record.fields.find("original");

    if (original != record.fields.end() &&
        original->contains("name") &&
        (*original)["name"].is_string()) {
        if ((*original)["name"].get_ref<const string&>().size() > 256) {
            return unexpected("Recorded packet name exceeds the 256-byte observation limit.");
        }

        event.original.name = (*original)["name"].get_ref<const string&>();
    }

    auto result = experiment_packet_value(event);

    if (!result) {
        return result;
    }

    result->erase("origin");
    result->erase("protocolGeneration");

    const std::pair<const char*, const char*> metadata[] = {
        {"timestamp_unix_us", "timestampUnixUs"},
        {"elapsed_us", "elapsedUs"},
        {"dropped_events_before", "droppedEventsBefore"},
        {"protocol_generation", "protocolGeneration"}
    };

    for (const auto& [saved, input] : metadata) {
        const auto value = record.fields.find(saved);

        if (value != record.fields.end() &&
            value->is_number_integer() &&
            (value->is_number_unsigned() || value->get<std::int64_t>() >= 0)) {
            (*result)[input] = std::to_string(value->get<std::uint64_t>());
        } else if (value != record.fields.end()) {
            return unexpected("Recorded packet has invalid numeric metadata.");
        } else {
            result->erase(input);
        }
    }

    if (record.fields.contains("decode_error") && !record.fields["decode_error"].is_null()) {
        (*result)["decodeStatus"] = "malformed";
        (*result)["fields"] = nlohmann::json::object();
    }

    return result;
}

bool experiment_input_requires_live_state(const nlohmann::json& expression) {
    if (!expression.is_object() || expression.contains("object")) {
        return false;
    }

    if (expression.contains("operation") && expression["operation"].is_string() && ExperimentExpression::requires_live_state(expression["operation"].get_ref<const string&>())) {
        return true;
    }

    for (const auto* key : {"input", "access"}) {
        if (expression.contains(key) && experiment_input_requires_live_state(expression[key])) {
            return true;
        }
    }

    for (const auto* key : {"fields", "list"}) {
        if (expression.contains(key) && std::ranges::any_of(expression[key], experiment_input_requires_live_state)) {
            return true;
        }
    }

    if (expression.contains("inputs") && expression["inputs"].is_array()) {
        for (const auto& input : expression["inputs"]) {
            if (experiment_input_requires_live_state(input)) {
                return true;
            }
        }
    }

    return false;
}

bool experiment_operation_unary(string_view operation) {
    return operation == "positive" ||
        operation == "negate" ||
        operation == "integer" ||
        operation == "select_entity" ||
        ExperimentExpression::requires_live_state(operation) ||
        operation == "not" ||
        operation == "to_number" ||
        operation == "to_string" ||
        operation == "to_boolean";
}

expected<string, string> experiment_operation_type(string_view operation, string_view input_type) {
    if (operation == "integer" && input_type == "string") {
        return "number";
    }

    if (operation == "select_entity" && input_type == "string") {
        return "object";
    }

    if (ExperimentExpression::requires_live_state(operation) && input_type == "object") {
        return "object";
    }

    if ((operation == "add" || operation == "subtract" || operation == "multiply" || operation == "divide" || operation == "remainder" || operation == "positive" || operation == "negate") && input_type == "number") {
        return "number";
    }

    if ((operation == "less" || operation == "less_equal" || operation == "greater" || operation == "greater_equal") && input_type == "number") {
        return "boolean";
    }

    if ((operation == "equal" || operation == "not_equal") && (input_type == "number" || input_type == "string" || input_type == "boolean")) {
        return "boolean";
    }

    if ((operation == "and" || operation == "or" || operation == "not") && input_type == "boolean") {
        return "boolean";
    }

    if (operation == "concat" && input_type == "bytes") {
        return "bytes";
    }

    if ((operation == "concat" && input_type == "string") || (operation == "to_string" && (input_type == "number" || input_type == "boolean"))) {
        return "string";
    }

    if ((operation == "contains" || operation == "to_boolean") && input_type == "string") {
        return "boolean";
    }

    if (operation == "to_number" && input_type == "string") {
        return "number";
    }
    return unexpected("Unsupported operation or operand type.");
}

expected<nlohmann::json, string> evaluate_experiment_input(const nlohmann::json& expression, const ExperimentVariables& variables, bool validate_only, const ExperimentInputs& inputs, const ExperimentInputObserver& observer, const ExperimentEntityReader& entity_reader, const ExperimentFunctionCall& invoke, ExperimentEvaluation* progress, ExperimentWork* work) {
    using nlohmann::json;

    ExperimentWork local_work;

    if (!work) {
        work = &local_work;
    }

    size_t nodes = 0;

    const auto packet_input = [&](const json& value) -> expected<const json*, string> {
        const auto& name = value["packet"].get_ref<const string&>();

        if (!experiment_name(name) && !name.starts_with("@")) {
            return unexpected("Invalid packet input name.");
        }

        const auto found = inputs.find(name);

        if (found == inputs.end()) {
            return unexpected("Packet input has not been observed on this execution path.");
        }

        return &found->second;
    };

    const auto evaluate_value = [&](const auto& self, const json& value, unsigned depth, const string& path, size_t first) -> expected<json, string> {
        if (++nodes > MAXIMUM_EXPRESSION_NODES || depth > MAXIMUM_EXPRESSION_DEPTH) {
            return unexpected("Input exceeds its nesting or operation limit.");
        }

        if (value.is_boolean()) {
            return value;
        }

        if (value.is_string() && value.get_ref<const string&>().size() <= MAXIMUM_NATIVE_STRING_BYTES) {
            return value;
        }

        if (value.is_number_integer()) {
            return value;
        }

        if (value.is_number()) {
            const auto checked = bounded_value(value.get<double>());

            if (!checked) {
                return unexpected(checked.error());
            }

            return json(*checked);
        }

        if (value.is_array()) {
            if (!experiment_list_literal(value)) {
                return unexpected("List literals require at most 1024 finite numbers, booleans or strings of at most 4096 bytes.");
            }

            return value;
        }

        if (!value.is_object()) {
            return unexpected("Input requires a scalar, list literal, numeric variable, or native operation.");
        }

        if (value.size() == 1 && value.contains("literal") && value["literal"].is_null()) {
            return json(nullptr);
        }

        if (value.size() == 2 && value.contains("access") && value.contains("input")) {
            auto parent = self(self, value["input"], depth + 1, path + "/input");

            if (!parent) {
                return unexpected(parent.error());
            }

            auto key = self(self, value["access"], depth + 1, path + "/access");

            if (!key) {
                return unexpected(key.error());
            }

            if (validate_only && parent->is_null()) {
                return json(nullptr);
            }

            if (parent->is_object() && key->is_string()) {
                const auto found = parent->find(key->template get_ref<const string&>());

                if (found != parent->end()) {
                    return *found;
                }
            } else if (parent->is_array() && key->is_number()) {
                const auto index = key->template get<double>();

                if (index >= 0 && index < parent->size() && std::floor(index) == index) {
                    return parent->at(static_cast<size_t>(index));
                }
            } else if (!validate_only || !key->is_null()) {
                return unexpected("Use a string key for an object or an integer index for a list or bytes.");
            }

            if (validate_only) {
                return json(nullptr);
            }

            return unexpected("Missing property or invalid index " + key->dump() + ".");
        }

        const bool fields = value.contains("fields") && value["fields"].is_object() &&
            (value.size() == 1 || (value.size() == 2 && value.contains("order")));
        const bool list = value.size() == 1 && value.contains("list") && value["list"].is_array();
        const bool call = value.size() == 2 && value.contains("invoke") && value["invoke"].is_string() &&
            value.contains("inputs") && value["inputs"].is_array();

        if (fields || list || call) {
            const string key = fields ? "fields" : list ? "list" : "inputs";
            json result = fields ? json::object() : json::array();
            size_t bytes = 0;

            const auto& children = value[key];
            const bool ordered = fields && value.contains("order");

            if (ordered && (!value["order"].is_array() || value["order"].size() != children.size())) {
                return unexpected("Invalid object field order.");
            }

            for (auto it = children.begin(); it != children.end(); ++it) {
                string name = fields ? it.key() : std::to_string(result.size());

                if (ordered) {
                    const auto& field = value["order"][result.size()];

                    if (!field.is_string() || !children.contains(field.get_ref<const string&>()) || result.contains(field.get_ref<const string&>())) {
                        return unexpected("Invalid object field order.");
                    }

                    name = field.get<string>();
                }

                const auto& child = ordered ? children.at(name) : *it;
                auto item = self(self, child, depth + 1, path + "/" + key + "/" + name);

                if (!item) {
                    return unexpected(item.error());
                }

                bytes += item->dump().size() + name.size();

                if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
                    return unexpected("Expression values exceed 1 MiB.");
                }

                if (fields) {
                    result[name] = std::move(*item);
                } else {
                    result.push_back(std::move(*item));
                }
            }

            if (call) {
                if (progress) {
                    progress->completed.resize(first);
                    throw ExperimentEvaluation::Call{&value, std::move(result)};
                }

                if (!invoke) {
                    return unexpected("Native function is unavailable here.");
                }

                return invoke(value["invoke"].get<string>(), std::move(result));
            }

            if (const auto valid = validate_experiment_native_value(result); !valid) {
                return unexpected(valid.error());
            }

            return result;
        }

        if (value.size() == 1 &&
            value.contains("object") &&
            value["object"].is_object()) {
            const auto& object = value["object"];

            const auto checked = validate_experiment_native_value(object);

            if (!checked) {
                return unexpected(checked.error());
            }

            return object;
        }

        if (value.size() == 1 && value.contains("bytes")) {
            const auto& bytes = value["bytes"];

            if (!experiment_input_matches(bytes, "bytes") || bytes.size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
                return unexpected("Byte literals require at most 4096 integer bytes in 0..255.");
            }

            return bytes;
        }

        if (value.size() == 1 &&
            value.contains("input") &&
            value["input"].is_string()) {
            const auto name = value["input"].get<string>();

            const auto found = inputs.find(name);

            if ((!experiment_name(name) && !name.starts_with("call:")) || found == inputs.end()) {
                return unexpected("Named Script input is not bound: " + name);
            }

            return found->second;
        }

        if (value.size() == 1 &&
            value.contains("packet") &&
            value["packet"].is_string()) {
            const auto packet = packet_input(value);

            if (!packet) {
                return unexpected(packet.error());
            }

            return **packet;
        }

        if (value.size() == 3 &&
            value.contains("get") &&
            value["get"].is_string() &&
            value.contains("input") &&
            value.contains("type") &&
            value["type"].is_string()) {
            const auto field_path = value["get"].get<string>();
            const auto type = value["type"].get<string>();
            const auto placeholder = experiment_input_placeholder(type);
            if (!placeholder ||
                field_path.size() > 1024 ||
                field_path.empty() ||
                field_path.front() != '/') {
                return unexpected("Read value requires a supported type and a JSON pointer of 1..1024 bytes.");
            }

            const auto& source = value["input"];
            json evaluated;
            const json* input = nullptr;

            if (source.is_object() &&
                source.size() == 1 &&
                source.contains("packet") &&
                source["packet"].is_string()) {
                if (++nodes > MAXIMUM_EXPRESSION_NODES || depth + 1 > MAXIMUM_EXPRESSION_DEPTH) {
                    return unexpected("Input exceeds its nesting or operation limit.");
                }

                const auto packet = packet_input(source);

                if (!packet) {
                    return unexpected(packet.error());
                }

                input = *packet;
            } else {
                auto result = self(self, source, depth + 1, observer ? path + "/input" : path);

                if (!result) {
                    return unexpected(result.error());
                }

                evaluated = std::move(*result);
                input = &evaluated;
            }

            try {
                const json::json_pointer pointer(field_path);

                if (validate_only) {
                    return *placeholder;
                }

                const auto& selected = input->at(pointer);

                if (!experiment_input_matches(selected, type)) {
                    return unexpected("Value type differs from the selected port type at " + field_path + ".");
                }

                return selected;
            } catch (const json::exception&) {
                return unexpected("Value path is missing or invalid: " + field_path);
            }
        }

        if (value.size() == 3 &&
            value.contains("iteration") &&
            value["iteration"].is_string() &&
            value.contains("output") &&
            value["output"].is_string() &&
            value.contains("type") &&
            value["type"].is_string()) {
            const auto name = value["iteration"].get<string>();
            const auto port = value["output"].get<string>();
            const auto type = value["type"].get<string>();

            const auto found = inputs.find("loop:" + name);

            if ((!experiment_name(name) && !name.starts_with("@")) ||
                found == inputs.end() ||
                (port != "item" && port != "index")) {
                return unexpected("Iteration values are available only inside their For each body.");
            }
            if (!found->second.is_object() ||
                !found->second.contains("type") ||
                !found->second.contains(port) ||
                (port == "item" && found->second.at("type") != type) ||
                (port == "index" && type != "number") ||
                (type != "auto" && !experiment_input_matches(found->second.at(port), type))) {
                return unexpected("Iteration output differs from its selected port type.");
            }

            return found->second.at(port);
        }

        if (value.size() == 2 &&
            value.contains("state") &&
            value["state"].is_string() &&
            value.contains("type") &&
            value["type"].is_string()) {
            const auto name = value["state"].get<string>();

            const auto found = inputs.find("state:" + name);

            if ((!experiment_name(name) && !name.starts_with("@")) || found == inputs.end()) {
                return unexpected("Run variable has not been initialized: " + name);
            }
            if (!found->second.is_object() ||
                !found->second.contains("type") ||
                !found->second.contains("value") ||
                found->second.at("type") != value["type"] ||
                (value["type"] != "auto" && !experiment_input_matches(found->second.at("value"), value["type"].get<string>()))) {
                return unexpected("Run variable type differs from its declared type: " + name);
            }

            return found->second.at("value");
        }

        if (value.size() == 4 &&
            value.contains("collection") &&
            value["collection"].is_string() &&
            value.contains("type") &&
            value["type"].is_string() &&
            value.contains("valueType") &&
            value["valueType"].is_string() &&
            value.contains("inputs") &&
            value["inputs"].is_array()) {
            const auto operation = value["collection"].get<string>();
            auto type = value["type"].get<string>();
            auto value_type = value["valueType"].get<string>();

            const auto& arguments = value["inputs"];
            const size_t count = collection_input_count(operation);

            if (arguments.size() != count) {
                return unexpected("Incorrect collection input count.");
            }

            json values = json::array();

            for (const auto& argument : arguments) {
                auto result = self(self, argument, depth + 1, observer ? path + "/inputs/" + std::to_string(values.size()) : path);

                if (!result) {
                    return unexpected(result.error());
                }

                values.push_back(std::move(*result));
            }

            if (!validate_only) {
                for (const auto& operand : values) {
                    native::charge_value(*work, operand);
                }
            }

            if (type == "bytes" && operation == "lookup" && value_type == "auto") {
                value_type = "number";
            }

            if (type == "auto" && !values.empty()) {
                type = experiment_input_type(values.front());

                if (values.front().is_array() && (operation == "append" || operation == "put" || (operation == "lookup" && values.front().size() <= MAXIMUM_COLLECTION_ENTRIES))) {
                    type = "list";
                }

                if (validate_only && values.front().is_null()) {
                    return json(nullptr);
                }
            }

            const bool inferred = value_type == "auto";

            if (inferred && values.empty()) {
                return unexpected("Missing collection operand.");
            }

            if (inferred) {
                value_type = operation == "append" || operation == "put" ? experiment_input_type(values.back()) : "number";

                if (validate_only && value_type.empty()) {
                    return experiment_input_placeholder(type);
                }
            }

            const auto output_type = experiment_collection_type(operation, type, value_type);

            if (!output_type) {
                return unexpected(output_type.error());
            }

            const bool dynamic_lookup = inferred && operation == "lookup";
            auto result = evaluate_collection_operation(operation, type, dynamic_lookup ? "auto" : value_type, *output_type, std::move(values), validate_only);

            if (validate_only && dynamic_lookup && result) {
                return json(nullptr);
            }

            return result;
        }

        if (value.size() == 1 && value.contains("numeric") && value["numeric"].is_string()) {
            const auto number = evaluate_experiment_value(value["numeric"].get_ref<const string&>(), variables, validate_only, work);

            if (!number) {
                return unexpected(number.error());
            }

            return json(*number);
        }

        if (value.size() == 2 &&
            value.contains("call") &&
            value["call"].is_string() &&
            value.contains("output") &&
            value["output"].is_string()) {
            const auto& name = value["call"].get_ref<const string&>();
            const auto& port = value["output"].get_ref<const string&>();
            const auto call = inputs.find("call:" + name);

            if (!experiment_name(name) || call == inputs.end() || !call->second.contains(port)) {
                return unexpected("Unknown JavaScript output: " + name + "." + port);
            }

            return call->second.at(port);
        }

        if (value.size() == 1 &&
            value.contains("variable") &&
            value["variable"].is_string()) {
            const auto found = variables.find(value["variable"].get<string>());

            if (found == variables.end()) {
                return unexpected("Unknown input variable.");
            }
            return json(found->second);
        }

        if (value.size() != 2 ||
            !value.contains("operation") ||
            !value["operation"].is_string() ||
            !value.contains("inputs") ||
            !value["inputs"].is_array()) {
            return unexpected("Invalid native input expression.");
        }

        const auto operation = value["operation"].get<string>();
        const auto& inputs = value["inputs"];

        const auto* library = experiment_library_operation(operation);

        if (library || (operation == "persistent_entity" && inputs.size() == 3)) {
            if (library && inputs.size() != library->parameters.size()) {
                return unexpected("Wrong number of arguments for " + operation + ".");
            }

            json args = json::array();

            for (const auto& input : inputs) {
                auto arg = self(self, input, depth + 1, path + "/inputs/" + std::to_string(args.size()));

                if (!arg) {
                    return unexpected(arg.error());
                }

                args.push_back(std::move(*arg));
            }

            if (library) {
                return native::evaluate(*library, std::move(args), validate_only, *work);
            }

            if (!args[0].is_string() || !args[1].is_number() || !args[2].is_string()) {
                return unexpected("persistent_entity requires a host, port and UUID.");
            }

            if (validate_only) {
                return json::object();
            }

            if (!args[1].is_number_integer() || args[1].get<std::uint64_t>() > 65535) {
                return unexpected("Invalid server port.");
            }

            const auto server = entity_alias_server_key({args[0].get<string>(), args[1].get<std::uint16_t>()});
            const auto uuid = canonical_entity_uuid(args[2].get<string>());

            if (!server || !uuid) {
                return unexpected("A persistent selector needs a valid server and nonzero UUID.");
            }

            return json{{"kind", "entity_selector"}, {"server", *server}, {"uuid", *uuid}};
        }

        if (inputs.size() != (experiment_operation_unary(operation) ? 1 : 2)) {
            return unexpected("Incorrect operation input count.");
        }

        const expected<json, string> left = self(self, inputs[0], depth + 1, observer ? path + "/inputs/0" : path);

        if (!left) {
            return unexpected(left.error());
        }

        if (validate_only && left->is_null()) {
            if (inputs.size() == 2) {
                const auto right = self(self, inputs[1], depth + 1, path + "/inputs/1");

                if (!right) {
                    return unexpected(right.error());
                }
            }

            return json(nullptr);
        }

        const string type = experiment_input_type(*left);
        const auto output_type = experiment_operation_type(operation, type);

        if (!output_type) {
            return unexpected(output_type.error());
        }

        if (experiment_operation_unary(operation)) {
            if (validate_only) {
                return *experiment_input_placeholder(*output_type);
            }
            return evaluate_unary_operation(operation, *left, entity_reader);
        }

        if (!validate_only && ((operation == "and" && *left == false) || (operation == "or" && *left == true))) {
            return left;
        }

        const expected<json, string> right = self(self, inputs[1], depth + 1, observer ? path + "/inputs/1" : path);

        if (!right) {
            return unexpected(right.error());
        }

        if (validate_only && right->is_null()) {
            return experiment_input_placeholder(*output_type);
        }

        if (!validate_only && (type == "string" || type == "bytes")) {
            native::charge_value(*work, *left);
            native::charge_value(*work, *right);
        }

        return evaluate_binary_operation(operation, type, *left, *right, validate_only);
    };

    const auto evaluate = [&](const auto& self, const json& value, unsigned depth, const string& path) -> expected<json, string> {
        const auto first = progress ? progress->cursor : 0;

        if (progress && first < progress->completed.size() && progress->completed[first].expression == &value) {
            auto& operand = progress->completed[progress->cursor++];

            if (observer && operand.returned) {
                observer(path, value, operand.result);
                operand.returned = false;
            }

            return operand.result;
        }

        auto result = evaluate_value(self, value, depth, path, first);

        if (progress) {
            progress->completed.resize(first);
            progress->completed.push_back({&value, result});
            progress->cursor = first + 1;
        }

        if (observer && !validate_only) {
            observer(path, value, result);
        }

        return result;
    };

    try {
        return evaluate(evaluate, expression, 0, {});
    } catch (const std::invalid_argument& error) {
        return unexpected(error.what());
    }
}

bool experiment_name(string_view name) {
    if (name.empty() ||
        name.size() > MAXIMUM_VARIABLE_NAME_CHARACTERS ||
        !name_letter(name.front())) {
        return false;
    }

    return std::all_of(name.begin(), name.end(), name_character);
}

expected<double, string> evaluate_experiment_value(string_view expression, const ExperimentVariables& variables, bool validate_only, ExperimentWork* work) {
    const auto result = evaluate_experiment_expression(expression, variables, validate_only, work);

    if (!result || !result->is_number()) {
        return unexpected(result ? "Expected a numeric expression." : result.error());
    }

    return bounded_value(result->get<double>());
}

string experiment_number_text(const json& number) {
    return number.is_number_integer() ? number.dump() : format_experiment_value(number.get<double>());
}

bool experiment_javascript_safe(const json& value) {
    if (value.is_number()) {
        return bounded_value(value.get<double>()).has_value();
    }

    return !value.is_structured() || std::ranges::all_of(value, experiment_javascript_safe);
}

expected<double, string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, string_view path) {
    if (packet.payload.size() > MAXIMUM_CAPTURE_PAYLOAD_BYTES) {
        return unexpected("Capture requires a packet of at most 64 KiB.");
    }

    const auto decoded = decode_packet_structure(packet, context);

    if (decoded.status != StructuredDecodeStatus::Complete) {
        return unexpected("Capture requires a fully decoded packet.");
    }

    const auto found = find_packet_field(decoded.fields, path);

    if (!found) {
        return unexpected("Capture requires an unambiguous numeric field path.");
    }

    const auto* field = *found;
    const auto value = experiment_packet_field_value(packet, *field);

    if (!value || !value->is_number()) {
        return unexpected(value ? "Capture supports numeric fields only." : value.error());
    }

    return value->get<double>();
}

string format_experiment_value(double value) {
    char buffer[128];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);

    if (result.ec == std::errc{}) {
        return string(buffer, result.ptr);
    }

    const auto fallback = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, std::numeric_limits<double>::max_digits10);
    return string(buffer, fallback.ptr);
}

}
