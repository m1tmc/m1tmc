#include "control/ExperimentValue.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;

namespace {

constexpr double maximum_value = 9007199254740991.0;

bool letter(char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_';
}

expected<double, string> bounded(double value) {
    if (!std::isfinite(value) || std::abs(value) > maximum_value) return unexpected("Numeric value must be finite and within +/-9007199254740991.");
    return value;
}

struct Expression {
    string_view text;
    const ExperimentVariables& variables;
    bool validate_only;
    std::size_t offset = 0;
    std::size_t nodes = 0;

    void space() { while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t')) ++offset; }

    expected<double, string> primary(unsigned depth) {
        space();
        if (depth > 16 || ++nodes > 128) return unexpected("Expression exceeds its nesting or operation limit.");
        if (offset == text.size()) return unexpected("Expected a number, variable or parenthesized expression.");
        const char first = text[offset];
        if (first == '+' || first == '-') {
            ++offset;
            auto value = primary(depth + 1);
            if (!value) return value;
            return first == '-' ? -*value : *value;
        }
        if (first == '(') {
            ++offset;
            auto value = sum(depth + 1);
            if (!value) return value;
            space();
            if (offset == text.size() || text[offset++] != ')') return unexpected("Missing closing parenthesis.");
            return value;
        }
        if (letter(first)) {
            const auto start = offset++;
            while (offset < text.size() && (letter(text[offset]) || (text[offset] >= '0' && text[offset] <= '9'))) ++offset;
            const auto name = string(text.substr(start, offset - start));
            const auto found = variables.find(name);
            if (found == variables.end()) return unexpected("Unknown variable: " + name);
            return found->second;
        }
        double value = 0;
        const auto parsed = std::from_chars(text.data() + offset, text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr == text.data() + offset) return unexpected("Invalid numeric literal.");
        offset = parsed.ptr - text.data();
        return bounded(value);
    }

    expected<double, string> product(unsigned depth) {
        auto left = primary(depth);
        if (!left) return left;
        for (;;) {
            space();
            if (offset == text.size() || (text[offset] != '*' && text[offset] != '/')) return left;
            const auto operation = text[offset++];
            auto right = primary(depth);
            if (!right) return right;
            if (validate_only) { left = 0; continue; }
            if (operation == '/' && *right == 0) return unexpected("Division by zero.");
            left = bounded(operation == '*' ? *left * *right : *left / *right);
            if (!left) return left;
        }
    }

    expected<double, string> sum(unsigned depth) {
        auto left = product(depth);
        if (!left) return left;
        for (;;) {
            space();
            if (offset == text.size() || (text[offset] != '+' && text[offset] != '-')) return left;
            const auto operation = text[offset++];
            auto right = product(depth);
            if (!right) return right;
            left = validate_only ? expected<double, string>(0) : bounded(operation == '+' ? *left + *right : *left - *right);
            if (!left) return left;
        }
    }
};

void locate(const std::vector<PacketField>& fields, string_view path, const string& prefix, const PacketField*& result, bool& ambiguous) {
    for (const auto& field : fields) {
        const auto current = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        if (current == path) { if (result) ambiguous = true; result = &field; }
        locate(field.children, path, current, result, ambiguous);
    }
}

}

bool experiment_name(string_view name) {
    return !name.empty() && name.size() <= 32 && letter(name.front()) && std::all_of(name.begin(), name.end(), [](char value) { return letter(value) || (value >= '0' && value <= '9'); });
}

expected<double, string> evaluate_experiment_value(string_view expression, const ExperimentVariables& variables, bool validate_only) {
    if (expression.size() > 512) return unexpected("Expression exceeds 512 characters.");
    Expression parser{expression, variables, validate_only};
    auto result = parser.sum(0);
    parser.space();
    if (result && parser.offset != expression.size()) return unexpected("Unexpected expression token.");
    return result;
}

expected<double, string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, string_view path) {
    if (packet.payload.size() > 65536) return unexpected("Capture requires a packet of at most 64 KiB.");
    const auto decoded = decode_packet_structure(packet, context);
    if (decoded.status != StructuredDecodeStatus::Complete) return unexpected("Capture requires a fully decoded packet.");
    const PacketField* field = nullptr;
    bool ambiguous = false;
    locate(decoded.fields, path, {}, field, ambiguous);
    if (!field || ambiguous || !field->encoding) return unexpected("Capture requires an unambiguous numeric field path.");
    const auto& encoding = *field->encoding;
    const auto& kind = encoding.kind;
    if (kind == "f32" || kind == "f64" || kind == "u64") {
        const auto width = kind == "f32" ? 4u : 8u;
        if (encoding.length != width || encoding.offset > packet.payload.size() || width > packet.payload.size() - encoding.offset) return unexpected("Invalid numeric field range.");
        std::uint64_t bits = 0;
        for (std::size_t index = 0; index < width; ++index) bits = (bits << 8) | std::to_integer<unsigned int>(packet.payload[encoding.offset + index]);
        if (kind == "u64") {
            if (bits > 9007199254740991ULL) return unexpected("Integer exceeds the exact script numeric range.");
            return static_cast<double>(bits);
        }
        return bounded(kind == "f32" ? static_cast<double>(std::bit_cast<float>(static_cast<std::uint32_t>(bits))) : std::bit_cast<double>(bits));
    }
    if (!field->integer || kind == "bool" || kind == "bit") return unexpected("Capture supports numeric fields only.");
    if (kind == "packed_u" && *field->integer < 0) return unexpected("Unsigned integer exceeds the exact script numeric range.");
    if (*field->integer < -9007199254740991LL || *field->integer > 9007199254740991LL) return unexpected("Integer exceeds the exact script numeric range.");
    return static_cast<double>(*field->integer);
}

string format_experiment_value(double value) {
    char buffer[128];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
    if (result.ec == std::errc{}) return string(buffer, result.ptr);
    const auto fallback = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, std::numeric_limits<double>::max_digits10);
    return string(buffer, fallback.ptr);
}

}
