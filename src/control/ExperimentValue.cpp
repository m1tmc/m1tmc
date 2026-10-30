// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentValue.hpp"

#include "capture/CaptureReader.hpp"
#include "control/ExperimentScript.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/EntityTracker.hpp"
#include "research/EntityGeometry.hpp"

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
constexpr size_t MAXIMUM_EXPRESSION_CHARACTERS = 512;
constexpr size_t MAXIMUM_CAPTURE_PAYLOAD_BYTES = 64 * 1024;

constexpr double maximum_value = 9007199254740991.0;
constexpr std::int64_t maximum_integer = 9007199254740991LL;

bool name_letter(char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_';
}

bool name_character(char value) {
    return name_letter(value) || (value >= '0' && value <= '9');
}

expected<double, string> bounded_value(double value) {
    if (!std::isfinite(value) || std::abs(value) > maximum_value) {
        return unexpected("Numeric value must be finite and within +/-9007199254740991.");
    }
    return value;
}

class ExpressionParser {
public:
    ExpressionParser(string_view text, const ExperimentVariables& variables, bool validate_only)
        : text(text), variables(variables), validate_only(validate_only) {}

    expected<double, string> parse() {
        auto result = read_sum(0);
        skip_spaces();
        if (result && offset != text.size()) {
            return unexpected("Unexpected expression token.");
        }
        return result;
    }

private:
    void skip_spaces() {
        while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t')) {
            ++offset;
        }
    }

    expected<double, string> read_primary(unsigned depth) {
        skip_spaces();
        if (depth > MAXIMUM_EXPRESSION_DEPTH || ++nodes > MAXIMUM_EXPRESSION_NODES) {
            return unexpected("Expression exceeds its nesting or operation limit.");
        }
        if (offset == text.size()) {
            return unexpected("Expected a number, variable or parenthesized expression.");
        }
        const char first = text[offset];
        if (first == '+' || first == '-') {
            ++offset;
            auto value = read_primary(depth + 1);
            if (!value) {
                return value;
            }
            if (first == '-') {
                return -*value;
            }
            return value;
        }
        if (first == '(') {
            ++offset;
            auto value = read_sum(depth + 1);
            if (!value) {
                return value;
            }
            skip_spaces();
            if (offset == text.size() || text[offset] != ')') {
                return unexpected("Missing closing parenthesis.");
            }
            ++offset;
            return value;
        }
        if (name_letter(first)) {
            const size_t start = offset;
            ++offset;
            while (offset < text.size() && name_character(text[offset])) {
                ++offset;
            }
            const string name(text.substr(start, offset - start));
            const auto found = variables.find(name);
            if (found == variables.end()) {
                return unexpected("Unknown variable: " + name);
            }
            return found->second;
        }

        double value = 0;
        const auto parsed = std::from_chars(text.data() + offset, text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr == text.data() + offset) {
            return unexpected("Invalid numeric literal.");
        }
        offset = static_cast<size_t>(parsed.ptr - text.data());
        return bounded_value(value);
    }

    expected<double, string> read_product(unsigned depth) {
        auto left = read_primary(depth);
        if (!left) {
            return left;
        }
        for (;;) {
            skip_spaces();
            if (offset == text.size() || (text[offset] != '*' && text[offset] != '/')) {
                return left;
            }
            const char operation = text[offset];
            ++offset;
            auto right = read_primary(depth);
            if (!right) {
                return right;
            }
            if (validate_only) {
                left = 0;
                continue;
            }
            if (operation == '/' && *right == 0) {
                return unexpected("Division by zero.");
            }
            if (operation == '*') {
                left = bounded_value(*left * *right);
            } else {
                left = bounded_value(*left / *right);
            }
            if (!left) {
                return left;
            }
        }
    }

    expected<double, string> read_sum(unsigned depth) {
        auto left = read_product(depth);
        if (!left) {
            return left;
        }
        for (;;) {
            skip_spaces();
            if (offset == text.size() || (text[offset] != '+' && text[offset] != '-')) {
                return left;
            }
            const char operation = text[offset];
            ++offset;
            auto right = read_product(depth);
            if (!right) {
                return right;
            }
            if (validate_only) {
                left = 0;
                continue;
            }
            if (operation == '+') {
                left = bounded_value(*left + *right);
            } else {
                left = bounded_value(*left - *right);
            }
            if (!left) {
                return left;
            }
        }
    }

    string_view text;
    const ExperimentVariables& variables;
    bool validate_only;
    size_t offset = 0;
    size_t nodes = 0;
};

void locate_field(const std::vector<PacketField>& fields, string_view path, const string& prefix, const PacketField*& result, bool& ambiguous) {
    for (const auto& field : fields) {
        const string current = packet_field_path(prefix, field.name);
        if (current == path) {
            if (result) {
                ambiguous = true;
            }
            result = &field;
        }
        locate_field(field.children, path, current, result, ambiguous);
    }
}

expected<double, string> capture_fixed_number(const MinecraftPacket& packet, const PacketFieldEncoding& encoding) {
    size_t width = 8;
    if (encoding.kind == "f32") {
        width = 4;
    }
    if (encoding.length != width || encoding.offset > packet.payload.size() || width > packet.payload.size() - encoding.offset) {
        return unexpected("Invalid numeric field range.");
    }
    std::uint64_t bits = 0;
    for (size_t index = 0; index < width; ++index) {
        bits = (bits << 8) | std::to_integer<unsigned int>(packet.payload[encoding.offset + index]);
    }
    if (encoding.kind == "u64") {
        if (bits > static_cast<std::uint64_t>(maximum_integer)) {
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
    if (operation == "entity_state") {
        if (!experiment_entity_reference(operand)) {
            return unexpected("Read live entity state requires a tracked reference created from World or Entities.");
        }
        if (!entity_reader) {
            return unexpected("Live entity state is unavailable in this execution context.");
        }
        return entity_reader(operand);
    }
    if (operation == "not") {
        return json(!operand.get<bool>());
    }
    if (operation == "to_string") {
        if (operand.is_boolean()) {
            return json(operand.get<bool>() ? "true" : "false");
        }
        return json(format_experiment_value(operand.get<double>()));
    }
    const auto& text = operand.get_ref<const string&>();
    if (operation == "to_boolean") {
        if (text != "true" && text != "false") {
            return unexpected("Boolean conversion requires exactly true or false.");
        }
        return json(text == "true");
    }
    double number = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
        return unexpected("Number conversion requires a complete decimal number without whitespace.");
    }
    const auto checked = bounded_value(number);
    if (!checked) {
        return unexpected(checked.error());
    }
    return json(*checked);
}

expected<nlohmann::json, string> evaluate_binary_operation(
    string_view operation, string_view type, const nlohmann::json& left, const nlohmann::json& right, bool validate_only) {
    using nlohmann::json;
    if ((type == "number" && !right.is_number()) || (type == "boolean" && !right.is_boolean()) || (type == "string" && !right.is_string()) ||
        (type == "bytes" && !experiment_input_matches(right, "bytes"))) {
        return unexpected("Operation inputs must have the same type.");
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
        if (left_text.size() + right_text.size() > 4096) {
            return unexpected("String concatenation exceeds the 4096-byte value limit.");
        }
        return json(left_text + right_text);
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
    if (validate_only) {
        return json(0.0);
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

expected<nlohmann::json, string> evaluate_collection_operation(
    string_view operation, string_view type, string_view value_type, string_view output_type, nlohmann::json values, bool validate_only) {
    using nlohmann::json;
    if (operation == "empty") {
        return *experiment_input_placeholder(type);
    }
    if (!experiment_input_matches(values[0], type)) {
        return unexpected("Collection input differs from its port type.");
    }
    if (operation == "slice" || operation == "replace") {
        for (size_t index = 1; index <= 2; ++index) {
            if (!values[index].is_number() || values[index].get<double>() < 0 || values[index].get<double>() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES ||
                std::floor(values[index].get<double>()) != values[index].get<double>()) {
                return unexpected("Byte offset and length require integers within 0..4096.");
            }
        }
        if (values[0].size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES ||
            (operation == "replace" && (!experiment_input_matches(values[3], "bytes") || values[3].size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES))) {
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
    if (operation == "put" || operation == "lookup") {
        if (type == "object") {
            if (!values[1].is_string() || values[1].get_ref<const string&>().size() > 4096) {
                return unexpected("Object keys require a string of at most 4096 bytes.");
            }
        } else if (!values[1].is_number() || values[1].get<double>() < 0 || std::floor(values[1].get<double>()) != values[1].get<double>() ||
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
            if (!experiment_input_matches(*selected, value_type)) {
                return unexpected("Collection lookup differs from its result port type.");
            }
            return *selected;
        }
    }
    if (result.dump().size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
        return unexpected("Collection exceeds the 1 MiB value budget.");
    }
    return result;
}

}

expected<nlohmann::json, string> experiment_packet_field_value(const MinecraftPacket& packet, const PacketField& field) {
    if (field.type == "buffer" && field.children.empty()) {
        if (field.offset > packet.payload.size() || field.length > packet.payload.size() - field.offset) {
            return unexpected("Invalid byte field range.");
        }
        auto value = nlohmann::json::array();
        for (size_t index = field.offset; index < field.offset + field.length; ++index) {
            value.push_back(std::to_integer<unsigned>(packet.payload[index]));
        }
        return value;
    }
    if (!field.encoding) {
        return unexpected("Field has no supported scalar encoding.");
    }
    const string& kind = field.encoding->kind;
    if (kind == "string" || kind == "nbt_string") {
        return read_packet_text_value(field, packet.payload);
    }
    if ((kind == "bool" || kind == "bit") && field.integer && (*field.integer == 0 || *field.integer == 1)) {
        return nlohmann::json(*field.integer == 1);
    }
    if (kind == "f32" || kind == "f64" || kind == "u64") {
        const auto value = capture_fixed_number(packet, *field.encoding);
        if (!value) {
            return unexpected(value.error());
        }
        return nlohmann::json(*value);
    }
    if (!field.integer || kind == "bool" || kind == "bit") {
        return unexpected("Capture supports numeric fields only.");
    }
    if (kind == "packed_u" && *field.integer < 0) {
        return unexpected("Unsigned integer exceeds the exact script numeric range.");
    }
    if (*field.integer < -maximum_integer || *field.integer > maximum_integer) {
        return unexpected("Integer exceeds the exact script numeric range.");
    }
    return nlohmann::json(static_cast<double>(*field.integer));
}

string experiment_input_type(const nlohmann::json& value) {
    if (value.is_boolean()) {
        return "boolean";
    }
    if (value.is_number() && bounded_value(value.get<double>())) {
        return "number";
    }
    if (value.is_string() && value.get_ref<const string&>().size() <= 4096) {
        return "string";
    }
    if (value.is_object()) {
        return "object";
    }
    if (value.is_array() && value.size() <= MAXIMUM_CAPTURE_PAYLOAD_BYTES &&
        std::all_of(value.begin(), value.end(), [](const auto& byte) { return byte.is_number_integer() && byte >= 0 && byte <= 255; })) {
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
    std::vector<std::pair<const nlohmann::json*, std::size_t>> pending{{&value, 0}};
    std::size_t nodes = 0;
    while (!pending.empty()) {
        const auto [item, depth] = pending.back();
        pending.pop_back();
        const bool bytes = item->is_array() && item->size() <= MAXIMUM_NATIVE_BYTE_VALUE_BYTES && experiment_input_matches(*item, "bytes");
        const auto collection_limit = bytes ? MAXIMUM_NATIVE_BYTE_VALUE_BYTES : MAXIMUM_COLLECTION_ENTRIES;
        if (++nodes > MAXIMUM_NATIVE_VALUE_NODES || depth > MAXIMUM_NATIVE_VALUE_DEPTH ||
            (item->is_structured() && item->size() > collection_limit)) {
            return unexpected("Native value exceeds nesting, node or collection limits.");
        }
        if (item->is_object()) {
            for (const auto& [key, child] : item->items()) {
                if (key.size() > 4096) {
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
    const string status = event.decode_error || decoded.status == StructuredDecodeStatus::Malformed ? "malformed"
        : decoded.status == StructuredDecodeStatus::Complete                                        ? "complete"
        : decoded.status == StructuredDecodeStatus::Partial                                         ? "partial"
                                                                                                    : "unknown";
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
    json result{{"id", original.identifier}, {"name", original.name ? json(*original.name) : json(nullptr)},
        {"direction", original.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}, {"state", state},
        {"protocolVersion", original.context.protocol_version}, {"sessionId", event.session_id}, {"sequence", std::to_string(event.sequence)},
        {"protocolGeneration", event.protocol_generation ? json(std::to_string(*event.protocol_generation)) : json(nullptr)},
        {"timestampUnixUs", std::to_string(event.timestamp_unix_us)}, {"elapsedUs", std::to_string(event.elapsed_us)},
        {"droppedEventsBefore", std::to_string(event.dropped_events_before)},
        {"origin",
            event.origin == PlayPacketOrigin::Received       ? "received"
                : event.origin == PlayPacketOrigin::Injected ? "injected"
                                                             : "synthetic"},
        {"payloadSize", original.payload.size()}, {"payload", json::array()}, {"decodeStatus", status}, {"decodeMessage", decoded.message},
        {"fields", json::object()}, {"unavailableFields", json::object()}};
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
                    result["unavailableFields"][path] = "Ambiguous field path.";
                } else {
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
        return unexpected(record.context.state == ProtocolState::Login ? "Login payload unavailable: sensitive bytes were excluded from this capture."
                                                                       : "Original payload unavailable in this capture; missing bytes cannot be replayed.");
    }
    if (record.original->payload->size() > MAXIMUM_CAPTURE_PAYLOAD_BYTES || record.original->payload_size != record.original->payload->size() ||
        record.session.empty() || record.sequence == 0) {
        return unexpected("Recorded packet has an invalid identity or exceeds its 64 KiB payload limit.");
    }
    PlayPacketEvent event;
    event.session_id = record.session;
    event.sequence = record.sequence;
    event.original = {record.context, record.original->identifier, {}, *record.original->payload};
    const auto original = record.fields.find("original");
    if (original != record.fields.end() && original->contains("name") && (*original)["name"].is_string()) {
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
    const std::pair<const char*, const char*> metadata[]{{"timestamp_unix_us", "timestampUnixUs"}, {"elapsed_us", "elapsedUs"},
        {"dropped_events_before", "droppedEventsBefore"}, {"protocol_generation", "protocolGeneration"}};
    for (const auto& [saved, input] : metadata) {
        const auto value = record.fields.find(saved);
        if (value != record.fields.end() && value->is_number_integer() && (value->is_number_unsigned() || value->get<std::int64_t>() >= 0)) {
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
    if (expression.contains("operation") && expression["operation"] == "entity_state") {
        return true;
    }
    if (expression.contains("input") && experiment_input_requires_live_state(expression["input"])) {
        return true;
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

bool experiment_entity_reference(const nlohmann::json& value) {
    if (!value.is_object() || value.size() != 7 || value.value("kind", nlohmann::json{}) != "entity_reference" || !value.contains("entityId") ||
        !value["entityId"].is_number_integer() || value["entityId"] < std::numeric_limits<std::int32_t>::min() ||
        value["entityId"] > std::numeric_limits<std::int32_t>::max() || !value.contains("localPlayer") || !value["localPlayer"].is_boolean() ||
        !value.contains("session") || !value["session"].is_string() || value["session"].get_ref<const string&>().empty() ||
        value["session"].get_ref<const string&>().size() > 512) {
        return false;
    }
    for (const auto* key : {"world", "lifetime", "protocolGeneration"}) {
        if (!value.contains(key) || !value[key].is_string()) {
            return false;
        }
        const auto& text = value[key].get_ref<const string&>();
        std::uint64_t number = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || std::to_string(number) != text ||
            (string_view(key) == "lifetime" && !number)) {
            return false;
        }
    }
    return true;
}

expected<nlohmann::json, string> experiment_entity_value(const EntityRecord& entity) {
    using nlohmann::json;
    if (entity.state != EntityState::Spawned && entity.state != EntityState::ReferenceOnly) {
        return unexpected("The referenced entity is no longer active. Select a current entity in World.");
    }
    json result{{"entityId", entity.id}, {"lifetime", std::to_string(entity.generation)}, {"world", std::to_string(entity.world)},
        {"localPlayer", entity.local_player}, {"protocolVersion", entity.protocol}, {"sequence", std::to_string(entity.last_sequence)}, {"firstSequence", std::to_string(entity.first_sequence)},
        {"source", "latest tracked observation"}, {"observations", json::object()}, {"observationsAreSummaries", true},
        {"omittedObservations", entity.omitted_observations}};
    if (entity.uuid) {
        result["uuid"] = *entity.uuid;
    }
    if (entity.name) {
        result["name"] = *entity.name;
    }
    if (entity.type_id) {
        result["typeId"] = *entity.type_id;
    }
    if (entity.type_name) {
        result["typeName"] = *entity.type_name;
    }
    result["serverReportedLatency"] = {{"available", entity.player_latency && !entity.player_latency->stale}, {"source", "server player_info"}};
    if (entity.player_latency) {
        auto& latency = result["serverReportedLatency"];
        latency["stale"] = entity.player_latency->stale;
        latency["sequence"] = std::to_string(entity.player_latency->sequence);
        latency["elapsedUs"] = std::to_string(entity.player_latency->elapsed_us);
        if (!entity.player_latency->stale) {
            latency["milliseconds"] = entity.player_latency->milliseconds;
        }
    }
    const auto& position = entity.position;
    const bool available = position && entity.position_issue.empty() && std::isfinite(position->x) && std::isfinite(position->y) && std::isfinite(position->z);
    result["positionAvailable"] = available;
    if (available) {
        result["positionIssue"] = "";
    } else if (entity.position_issue.empty()) {
        result["positionIssue"] = "Position has not been observed.";
    } else {
        result["positionIssue"] = entity.position_issue;
    }
    if (available) {
        result["position"] = {position->x, position->y, position->z};
        result["positionObservation"] = {{"sequence", std::to_string(position->sequence)}, {"anchorSequence", std::to_string(position->anchor_sequence)},
            {"elapsedUs", std::to_string(position->elapsed_us)}, {"packet", position->packet_name},
            {"direction", position->direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}, {"accumulated", position->relative}};
    }
    if (const auto geometry = observed_entity_geometry(entity)) {
        result["dimensions"] = {{"width", geometry->width}, {"height", geometry->height}, {"adjusted", geometry->adjusted}, {"evidence", geometry->evidence}};
        if (geometry->scale) {
            result["dimensions"]["scale"] = *geometry->scale;
        }
    }
    if (entity.pose) {
        result["pose"] = {{"available", !entity.pose->stale}, {"stale", entity.pose->stale}, {"sequence", std::to_string(entity.pose->sequence)}};
        if (!entity.pose->stale) {
            result["pose"]["value"] = entity.pose->value;
        }
    }
    const auto& rotation = entity.rotation;
    if (rotation.body_yaw) {
        result["bodyYaw"] = *rotation.body_yaw;
    }
    if (rotation.pitch) {
        result["pitch"] = *rotation.pitch;
    }
    if (rotation.head_yaw && !rotation.head_stale) {
        result["headYaw"] = *rotation.head_yaw;
    }
    for (const auto& [key, observation] : entity.observations) {
        json item{{"available", !observation.stale}, {"stale", observation.stale}, {"sequence", std::to_string(observation.sequence)},
            {"elapsedUs", std::to_string(observation.elapsed_us)}, {"packet", observation.packet_name}};
        if (!observation.stale) {
            item["value"] = observation.value;
        }
        result["observations"][key] = std::move(item);
    }
    try {
        if (result.dump().size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
            return unexpected("Entity state exceeds the native value budget.");
        }
    } catch (const json::exception&) {
        return unexpected("Entity state contains invalid observation text and is unavailable.");
    }
    return result;
}

bool experiment_operation_unary(string_view operation) {
    return operation == "entity_state" || operation == "not" || operation == "to_number" || operation == "to_string" || operation == "to_boolean";
}

expected<string, string> experiment_operation_type(string_view operation, string_view input_type) {
    if (operation == "entity_state" && input_type == "object") {
        return "object";
    }
    if ((operation == "add" || operation == "subtract" || operation == "multiply" || operation == "divide") && input_type == "number") {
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

expected<nlohmann::json, string> evaluate_experiment_input(const nlohmann::json& expression, const ExperimentVariables& variables, bool validate_only,
    const ExperimentInputs& inputs, const ExperimentInputObserver& observer, const ExperimentEntityReader& entity_reader) {
    using nlohmann::json;
    size_t nodes = 0;
    const auto packet_input = [&](const json& value) -> expected<const json*, string> {
        const auto& name = value["packet"].get_ref<const string&>();
        if (!experiment_name(name)) {
            return unexpected("Invalid packet input name.");
        }
        const auto found = inputs.find(name);
        if (found == inputs.end()) {
            return unexpected("Packet input has not been observed on this execution path.");
        }
        return &found->second;
    };
    const auto evaluate_value = [&](const auto& self, const json& value, unsigned depth, const string& path) -> expected<json, string> {
        if (++nodes > MAXIMUM_EXPRESSION_NODES || depth > MAXIMUM_EXPRESSION_DEPTH) {
            return unexpected("Input exceeds its nesting or operation limit.");
        }
        if (value.is_boolean()) {
            return value;
        }
        if (value.is_string() && value.get_ref<const string&>().size() <= 4096) {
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
        if (value.size() == 1 && value.contains("object") && value["object"].is_object()) {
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
        if (value.size() == 1 && value.contains("input") && value["input"].is_string()) {
            const auto name = value["input"].get<string>();
            const auto found = inputs.find(name);
            if (!experiment_name(name) || found == inputs.end()) {
                return unexpected("Named Script input is not bound: " + name);
            }
            return found->second;
        }
        if (value.size() == 1 && value.contains("packet") && value["packet"].is_string()) {
            const auto packet = packet_input(value);
            if (!packet) {
                return unexpected(packet.error());
            }
            return **packet;
        }
        if (value.size() == 3 && value.contains("get") && value["get"].is_string() && value.contains("input") && value.contains("type") &&
            value["type"].is_string()) {
            const auto field_path = value["get"].get<string>();
            const auto type = value["type"].get<string>();
            const auto placeholder = experiment_input_placeholder(type);
            if (!placeholder || field_path.size() > 1024 || field_path.empty() || field_path.front() != '/') {
                return unexpected("Read value requires a supported type and a JSON pointer of 1..1024 bytes.");
            }
            const auto& source = value["input"];
            json evaluated;
            const json* input = nullptr;
            if (source.is_object() && source.size() == 1 && source.contains("packet") && source["packet"].is_string()) {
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
        if (value.size() == 3 && value.contains("iteration") && value["iteration"].is_string() && value.contains("output") && value["output"].is_string() &&
            value.contains("type") && value["type"].is_string()) {
            const auto name = value["iteration"].get<string>();
            const auto port = value["output"].get<string>();
            const auto type = value["type"].get<string>();
            const auto found = inputs.find("loop:" + name);
            if (!experiment_name(name) || found == inputs.end() || (port != "item" && port != "index")) {
                return unexpected("Iteration values are available only inside their For each body.");
            }
            if (!found->second.is_object() || !found->second.contains("type") || !found->second.contains(port) ||
                (port == "item" && found->second.at("type") != type) || (port == "index" && type != "number") ||
                !experiment_input_matches(found->second.at(port), type)) {
                return unexpected("Iteration output differs from its selected port type.");
            }
            return found->second.at(port);
        }
        if (value.size() == 2 && value.contains("state") && value["state"].is_string() && value.contains("type") && value["type"].is_string()) {
            const auto name = value["state"].get<string>();
            const auto found = inputs.find("state:" + name);
            if (!experiment_name(name) || found == inputs.end()) {
                return unexpected("Run variable has not been initialized: " + name);
            }
            if (!found->second.is_object() || !found->second.contains("type") || !found->second.contains("value") ||
                found->second.at("type") != value["type"] || !experiment_input_matches(found->second.at("value"), value["type"].get<string>())) {
                return unexpected("Run variable type differs from its declared type: " + name);
            }
            return found->second.at("value");
        }
        if (value.size() == 4 && value.contains("collection") && value["collection"].is_string() && value.contains("type") && value["type"].is_string() &&
            value.contains("valueType") && value["valueType"].is_string() && value.contains("inputs") && value["inputs"].is_array()) {
            const auto operation = value["collection"].get<string>();
            const auto type = value["type"].get<string>();
            const auto value_type = value["valueType"].get<string>();
            const auto output_type = experiment_collection_type(operation, type, value_type);
            if (!output_type) {
                return unexpected(output_type.error());
            }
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
            return evaluate_collection_operation(operation, type, value_type, *output_type, std::move(values), validate_only);
        }
        if (value.size() == 1 && value.contains("variable") && value["variable"].is_string()) {
            const auto found = variables.find(value["variable"].get<string>());
            if (found == variables.end()) {
                return unexpected("Unknown input variable.");
            }
            return json(found->second);
        }
        if (value.size() != 2 || !value.contains("operation") || !value["operation"].is_string() || !value.contains("inputs") || !value["inputs"].is_array()) {
            return unexpected("Invalid native input expression.");
        }
        const auto operation = value["operation"].get<string>();
        const auto& inputs = value["inputs"];
        if (inputs.size() != (experiment_operation_unary(operation) ? 1 : 2)) {
            return unexpected("Incorrect operation input count.");
        }
        const expected<json, string> left = self(self, inputs[0], depth + 1, observer ? path + "/inputs/0" : path);
        if (!left) {
            return unexpected(left.error());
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
        const expected<json, string> right = self(self, inputs[1], depth + 1, observer ? path + "/inputs/1" : path);
        if (!right) {
            return unexpected(right.error());
        }
        return evaluate_binary_operation(operation, type, *left, *right, validate_only);
    };
    const auto evaluate = [&](const auto& self, const json& value, unsigned depth, const string& path) -> expected<json, string> {
        auto result = evaluate_value(self, value, depth, path);
        if (observer && !validate_only) {
            observer(path, value, result);
        }
        return result;
    };
    return evaluate(evaluate, expression, 0, {});
}

bool experiment_name(string_view name) {
    if (name.empty() || name.size() > MAXIMUM_VARIABLE_NAME_CHARACTERS || !name_letter(name.front())) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), name_character);
}

expected<double, string> evaluate_experiment_value(string_view expression, const ExperimentVariables& variables, bool validate_only) {
    if (expression.size() > MAXIMUM_EXPRESSION_CHARACTERS) {
        return unexpected("Expression exceeds 512 characters.");
    }
    ExpressionParser parser(expression, variables, validate_only);
    return parser.parse();
}

expected<double, string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, string_view path) {
    if (packet.payload.size() > MAXIMUM_CAPTURE_PAYLOAD_BYTES) {
        return unexpected("Capture requires a packet of at most 64 KiB.");
    }
    const auto decoded = decode_packet_structure(packet, context);
    if (decoded.status != StructuredDecodeStatus::Complete) {
        return unexpected("Capture requires a fully decoded packet.");
    }
    const PacketField* field = nullptr;
    bool ambiguous = false;
    locate_field(decoded.fields, path, {}, field, ambiguous);
    if (!field || ambiguous || !field->encoding) {
        return unexpected("Capture requires an unambiguous numeric field path.");
    }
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
