// SPDX-License-Identifier: MPL-2.0

#include "control/PacketVariation.hpp"

#include "codec/Hex.hpp"
#include "control/PacketHex.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <sstream>

namespace m1tmc {

using nlohmann::json;
using std::as_bytes;
using std::byte;
using std::expected;
using std::from_chars;
using std::istringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t VARIATION_ATTEMPTS_PER_CASE = 64;
constexpr uint64_t SPLITMIX64_STATE_INCREMENT = 0x9e3779b97f4a7c15ULL;
constexpr uint64_t SPLITMIX64_FIRST_MULTIPLIER = 0xbf58476d1ce4e5b9ULL;
constexpr uint64_t SPLITMIX64_SECOND_MULTIPLIER = 0x94d049bb133111ebULL;

string_view trim(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }

    return text;
}

bool printable(string_view text, size_t maximum) {
    if (text.empty() || text.size() > maximum) {
        return false;
    }

    return std::all_of(text.begin(), text.end(), [](unsigned char value) { return value >= 32 && value < 127; });
}

bool parse_unsigned_number(string_view text, uint64_t& value) {
    if (text.empty()) {
        return false;
    }

    const auto parsed = from_chars(text.data(), text.data() + text.size(), value);

    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

expected<PacketVariationSettings, string> parse_field_recipe(istringstream& input) {
    PacketVariationSettings recipe;
    input >> recipe.field;
    string values;
    std::getline(input >> std::ws, values);

    if (!printable(recipe.field, MAXIMUM_VARIATION_FIELD_CHARACTERS) || recipe.field.find('=') != string::npos || values.empty()) {
        return unexpected("Use field <path> boundaries or field <path> <comma-separated values>.");
    }
    if (trim(values) == "boundaries") {
        recipe.mode = PacketVariationMode::FieldBoundaries;
        return recipe;
    }

    string_view remaining = values;

    for (;;) {
        size_t separator = string_view::npos;
        bool quoted = false;
        bool escaped = false;

        for (size_t index = 0; index < remaining.size(); ++index) {
            const char character = remaining[index];

            if (escaped) {
                escaped = false;
            } else if (quoted && character == '\\') {
                escaped = true;
            } else if (character == '"') {
                quoted = !quoted;
            } else if (!quoted && character == ',') {
                separator = index;
                break;
            }
        }

        const auto value = trim(remaining.substr(0, separator));

        if (!printable(value, MAXIMUM_VARIATION_VALUE_CHARACTERS) || recipe.values.size() == MAXIMUM_VARIATION_CASES) {
            return unexpected("Use 1..64 nonempty field values, each at most 128 printable characters. Commas separate values.");
        }

        recipe.values.emplace_back(value);
        if (separator == string_view::npos) {
            break;
        }
        remaining.remove_prefix(separator + 1);
    }

    return recipe;
}

expected<PacketVariationSettings, string> parse_byte_recipe(istringstream& input) {
    PacketVariationSettings recipe;
    recipe.mode = PacketVariationMode::ByteXor;

    string count;
    string seed;
    input >> count >> seed;

    uint64_t count_value = 0;

    if (!parse_unsigned_number(count, count_value) ||
        !count_value ||
        count_value > MAXIMUM_VARIATION_CASES ||
        !parse_unsigned_number(seed, recipe.seed)) {
        return unexpected("Use bytes <1..64 cases> <unsigned 64-bit seed> [payload offset].");
    }

    recipe.count = static_cast<size_t>(count_value);

    string offset;

    if (input >> offset) {
        uint64_t offset_value = 0;

        if (!parse_unsigned_number(offset, offset_value) || offset_value >= MAXIMUM_VARIATION_PAYLOAD) {
            return unexpected("Payload offset must be 0..4095 and lie inside the source payload.");
        }
        recipe.offset = static_cast<size_t>(offset_value);
    }

    string extra;

    if (input >> extra) {
        return unexpected("Unexpected arguments in variation settings.");
    }

    return recipe;
}

template <class Number>
string floating_text(Number value) {
    std::array<char, 64> buffer{};
    const auto encoded = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::general, std::numeric_limits<Number>::max_digits10);

    return string(buffer.data(), encoded.ptr);
}

expected<vector<string>, string> integer_boundaries(const PacketField& field) {
    const auto& encoding = *field.encoding;
    const string& kind = encoding.kind;
    size_t bits = encoding.bits;

    if (!bits) {
        if (kind == "varint") {
            bits = 32;
        } else if (kind == "varlong") {
            bits = 64;
        } else {
            bits = encoding.length * 8;
        }
    }

    if (!bits || bits > 64) {
        return unexpected("Unsupported numeric field width.");
    }

    vector<string> values{"0", "1", "-1"};
    const bool signed_value = kind == "varint" || kind == "varlong" || kind == "packed_i" || kind.starts_with('i');

    if (signed_value) {
        const uint64_t magnitude = uint64_t{1} << (bits - 1);
        values.push_back("-" + to_string(magnitude));
        values.push_back(to_string(magnitude - 1));
        values.push_back(to_string(magnitude));
        values.push_back("-" + to_string(magnitude + 1));
    } else {
        uint64_t maximum = std::numeric_limits<uint64_t>::max();
        if (bits < 64) {
            maximum = (uint64_t{1} << bits) - 1;
        }

        values.push_back(to_string(maximum));
        if (bits == 64) {
            values.push_back("18446744073709551616");
        } else {
            values.push_back(to_string(maximum + 1));
        }
    }

    if (field.integer) {
        values.push_back(to_string(*field.integer));
        if (*field.integer > std::numeric_limits<std::int64_t>::min()) {
            values.push_back(to_string(*field.integer - 1));
        }
        if (*field.integer < std::numeric_limits<std::int64_t>::max()) {
            values.push_back(to_string(*field.integer + 1));
        }
    }

    return values;
}

expected<vector<string>, string> boundary_values(const PacketField& field) {
    const auto& encoding = *field.encoding;
    const string& kind = encoding.kind;
    vector<string> values;

    if (kind == "bool" || kind == "bit") {
        values = {"false", "true"};
    } else if (kind == "f32") {
        values = {
            "0",
            "1",
            "-1",
            floating_text(std::numeric_limits<float>::lowest()),
            floating_text(std::numeric_limits<float>::max()),
            floating_text(std::numeric_limits<float>::min()),
            floating_text(std::numeric_limits<float>::denorm_min()),
            floating_text(std::numeric_limits<float>::epsilon())
        };
    } else if (kind == "f64") {
        values = {
            "0",
            "1",
            "-1",
            floating_text(std::numeric_limits<double>::lowest()),
            floating_text(std::numeric_limits<double>::max()),
            floating_text(std::numeric_limits<double>::min()),
            floating_text(std::numeric_limits<double>::denorm_min()),
            floating_text(std::numeric_limits<double>::epsilon())
        };
    } else if (kind == "varint" ||
               kind == "varlong" ||
               kind == "packed_i" ||
               kind == "packed_u" ||
               kind.starts_with('i') ||
               kind.starts_with('u')) {
        const auto generated = integer_boundaries(field);

        if (!generated) {
            return unexpected(generated.error());
        }

        values = *generated;
    } else {
        return unexpected("Automatic boundaries require an editable numeric or boolean field. Use explicit field values for other fields.");
    }

    for (const auto& [value, label] : encoding.choices) {
        if (values.size() == MAXIMUM_VARIATION_CASES) {
            break;
        }
        values.push_back(value);
    }

    vector<string> unique;

    for (const auto& value : values) {
        if (std::find(unique.begin(), unique.end(), value) == unique.end()) {
            unique.push_back(value);
        }
    }

    return unique;
}

uint64_t next_random(uint64_t& state) {
    state += SPLITMIX64_STATE_INCREMENT;
    uint64_t value = state;
    value = (value ^ (value >> 30)) * SPLITMIX64_FIRST_MULTIPLIER;
    value = (value ^ (value >> 27)) * SPLITMIX64_SECOND_MULTIPLIER;

    return value ^ (value >> 31);
}

expected<string, string> batch_identity(const PacketVariationSource& source, const PacketVariationSettings& recipe) {
    const json canonical = {
        {"generator", PACKET_VARIATION_GENERATOR},
        {"protocol", source.context.protocol_version},
        {"direction", source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
        {"state", "play"},
        {"packet_id", source.packet.identifier},
        {"payload", encode_packet_hex(source.packet.payload)},
        {"mode", static_cast<int>(recipe.mode)},
        {"field", recipe.field},
        {"values", recipe.values},
        {"count", recipe.count},
        {"seed", recipe.seed},
        {"offset", recipe.offset ? json(*recipe.offset) : json(nullptr)}
    };
    const string text = canonical.dump();
    const auto digest = sha256_digest(as_bytes(span(text.data(), text.size())));

    if (!digest) {
        return unexpected("Could not calculate the variant set identifier.");
    }

    string result;
    append_hex(result, *digest);

    return result;
}

void validate_case(PacketVariant& item, const PacketVariationSource& source) {
    if (!item.packet) {
        return;
    }

    if (item.packet->payload.size() > MAXIMUM_VARIATION_PAYLOAD) {
        item.status = PacketVariantStatus::Rejected;
        item.reason = "Payload exceeds the 4 KiB variant size limit; variant bytes were not retained.";
        item.packet.reset();
        return;
    }
    if (!validate_play_packet(*item.packet, source.context)) {
        item.status = PacketVariantStatus::Rejected;
        item.reason = "Known packet payload failed validation.";
        return;
    }

    const auto layout = decode_packet_structure(*item.packet, source.context);

    if (layout.status == StructuredDecodeStatus::Malformed) {
        item.status = PacketVariantStatus::Rejected;
        item.reason = "Malformed packet layout: " + layout.message;
        return;
    }

    if (item.packet->payload == source.packet.payload) {
        item.status = PacketVariantStatus::Unchanged;
        item.reason = "Original payload; baseline control case.";
    } else if (layout.status == StructuredDecodeStatus::Complete) {
        item.status = PacketVariantStatus::Validated;
        item.reason = "Current payload and layout validators passed; Minecraft acceptance is unverified.";
    } else {
        item.status = PacketVariantStatus::Opaque;
        item.reason = "Payload checks passed; layout is partial or unknown. Semantics are unverified.";
    }
}

expected<void, string> generate_field_cases(PacketVariantBatch& batch, const StructuredPacket& layout) {
    const auto& source = batch.source;
    const auto& recipe = batch.recipe;

    if (!printable(recipe.field, MAXIMUM_VARIATION_FIELD_CHARACTERS) ||
        recipe.field.find('=') != string::npos ||
        recipe.count ||
        recipe.seed ||
        recipe.offset) {
        return unexpected("Invalid field variation settings.");
    }
    if (layout.status != StructuredDecodeStatus::Complete) {
        return unexpected("Field variations require a fully decoded source layout. Byte previews also support opaque packets.");
    }

    const auto found = find_packet_field(layout.fields, recipe.field);

    if (!found || !(*found)->encoding) {
        return unexpected("Select an exact, editable field path from packet inspection.");
    }

    const auto* field = *found;
    vector<string> values;

    if (recipe.mode == PacketVariationMode::FieldBoundaries) {
        if (!recipe.values.empty()) {
            return unexpected("Boundary recipes cannot also specify values.");
        }

        const auto generated = boundary_values(*field);

        if (!generated) {
            return unexpected(generated.error());
        }

        values = *generated;
    } else {
        values = recipe.values;
    }

    if (values.empty() || values.size() > MAXIMUM_VARIATION_CASES) {
        return unexpected("A set of packet variants requires 1..64 cases.");
    }

    for (const auto& value : values) {
        if (!printable(value, MAXIMUM_VARIATION_VALUE_CHARACTERS)) {
            return unexpected("Field value exceeds its printable 128-character limit.");
        }

        PacketVariant item{};
        item.index = batch.cases.size() + 1;
        item.change = recipe.field + "=" + value;

        const auto edited = edit_packet_field(source.packet, source.context, item.change);

        if (edited) {
            item.packet = MinecraftPacket{source.packet.identifier, *edited};
        } else {
            item.reason = edited.error();
        }

        validate_case(item, source);
        batch.cases.push_back(std::move(item));
    }

    return {};
}

expected<void, string> generate_byte_cases(PacketVariantBatch& batch) {
    const auto& source = batch.source;
    const auto& recipe = batch.recipe;

    if (!recipe.field.empty() ||
        !recipe.values.empty() ||
        !recipe.count ||
        recipe.count > MAXIMUM_VARIATION_CASES ||
        source.packet.payload.empty() ||
        (recipe.offset && *recipe.offset >= source.packet.payload.size())) {
        return unexpected("Byte variations require 1..64 cases, a nonempty source payload and an offset inside that payload.");
    }

    uint64_t random_state = recipe.seed;
    std::set<std::pair<size_t, unsigned int>> seen;
    const size_t maximum_attempts = recipe.count * VARIATION_ATTEMPTS_PER_CASE;

    for (size_t attempt = 0; batch.cases.size() < recipe.count && attempt < maximum_attempts; ++attempt) {
        size_t offset = 0;
        if (recipe.offset) {
            offset = *recipe.offset;
        } else {
            offset = static_cast<size_t>(next_random(random_state) % source.packet.payload.size());
        }

        const auto mask = static_cast<unsigned int>(1 + next_random(random_state) % 255);

        if (!seen.emplace(offset, mask).second) {
            continue;
        }

        auto packet = source.packet;
        packet.payload[offset] ^= static_cast<byte>(mask);

        PacketVariant item{};
        item.index = batch.cases.size() + 1;
        item.change = "payload[" + to_string(offset) + "] xor " + to_string(mask);
        item.packet = std::move(packet);
        validate_case(item, source);
        batch.cases.push_back(std::move(item));
    }

    if (batch.cases.size() != recipe.count) {
        return unexpected("Could not generate the requested number of distinct byte cases within the work limit.");
    }

    return {};
}

}

expected<PacketVariationSettings, string> parse_packet_variation_settings(string_view text) {
    if (text.size() > MAXIMUM_VARIATION_RECIPE_CHARACTERS) {
        return unexpected("The variation settings exceed 8192 characters.");
    }

    const bool invalid_character = std::any_of(text.begin(), text.end(), [](unsigned char value) {
        return (value < 32 && value != '\t') || value >= 127;
    });

    if (invalid_character) {
        return unexpected("Variation settings require one line of printable ASCII text.");
    }

    istringstream input{string(text)};
    string mode;
    input >> mode;

    if (mode == "field") {
        return parse_field_recipe(input);
    }
    if (mode == "bytes") {
        return parse_byte_recipe(input);
    }

    return unexpected("Use field <path> boundaries, field <path> <value,value,...> or bytes <count> <seed> [offset].");
}

string packet_variation_settings_text(const PacketVariationSettings& recipe) {
    if (recipe.mode == PacketVariationMode::ByteXor) {
        string result = "bytes " + to_string(recipe.count) + " " + to_string(recipe.seed);

        if (recipe.offset) {
            result += " " + to_string(*recipe.offset);
        }

        return result;
    }

    string result = "field " + recipe.field + " ";

    if (recipe.mode == PacketVariationMode::FieldBoundaries) {
        return result + "boundaries";
    }

    for (size_t index = 0; index < recipe.values.size(); ++index) {
        if (index != 0) {
            result += ',';
        }
        result += recipe.values[index];
    }

    return result;
}

expected<PacketVariantBatch, string> generate_packet_variants(const PacketVariationSource& source, const PacketVariationSettings& recipe) {
    if (!is_supported_interception_protocol(source.context.protocol_version) ||
        source.context.state != ProtocolState::Play ||
        (source.context.direction != PacketDirection::ClientToServer && source.context.direction != PacketDirection::ServerToClient) ||
        source.packet.identifier < 0) {
        return unexpected("Variant previews require a supported Play packet with a valid direction and ID.");
    }
    if (source.packet.payload.size() > MAXIMUM_VARIATION_PAYLOAD) {
        return unexpected("Source packet exceeds 4 KiB. Choose a smaller draft.");
    }
    if (!validate_play_packet(source.packet, source.context)) {
        return unexpected("Source packet failed its current payload validator.");
    }

    const auto layout = decode_packet_structure(source.packet, source.context);

    if (layout.status == StructuredDecodeStatus::Malformed) {
        return unexpected("Source packet layout is malformed.");
    }

    PacketVariantBatch batch{{}, source, recipe, {}};
    expected<void, string> generated;

    switch (recipe.mode) {
        case PacketVariationMode::FieldValues:
        case PacketVariationMode::FieldBoundaries:
            generated = generate_field_cases(batch, layout);
            break;
        case PacketVariationMode::ByteXor:
            generated = generate_byte_cases(batch);
            break;
        default:
            return unexpected("Unknown variation settings mode.");
    }

    if (!generated) {
        return unexpected(generated.error());
    }

    const auto id = batch_identity(source, recipe);

    if (!id) {
        return unexpected(id.error());
    }

    batch.id = *id;

    return batch;
}

expected<void, string> validate_packet_variants(const PacketVariantBatch& batch) {
    const auto generated = generate_packet_variants(batch.source, batch.recipe);

    if (!generated) {
        return unexpected(generated.error());
    }
    if (batch.id != generated->id || batch.cases.size() != generated->cases.size()) {
        return unexpected("Packet variants no longer match their source and variation settings.");
    }

    for (size_t index = 0; index < batch.cases.size(); ++index) {
        const auto& actual = batch.cases[index];
        const auto& canonical = generated->cases[index];

        if (actual.index != canonical.index ||
            actual.status != canonical.status ||
            actual.change != canonical.change ||
            actual.reason != canonical.reason ||
            actual.packet.has_value() != canonical.packet.has_value()) {
            return unexpected("Packet variants no longer match their source and variation settings.");
        }
        if (actual.packet &&
            (actual.packet->identifier != canonical.packet->identifier ||
             actual.packet->payload != canonical.packet->payload)) {
            return unexpected("Packet variants no longer match their source and variation settings.");
        }
    }

    return {};
}

string_view packet_variant_status_name(PacketVariantStatus status) {
    switch (status) {
        case PacketVariantStatus::Validated:
            return "validated";
        case PacketVariantStatus::Opaque:
            return "opaque";
        case PacketVariantStatus::Unchanged:
            return "unchanged";
        case PacketVariantStatus::Rejected:
            return "rejected";
    }

    return "rejected";
}

bool packet_variant_can_stage(const PacketVariant& item) {
    if (!item.packet) {
        return false;
    }

    switch (item.status) {
        case PacketVariantStatus::Validated:
        case PacketVariantStatus::Opaque:
        case PacketVariantStatus::Unchanged:
            return true;
        case PacketVariantStatus::Rejected:
            return false;
    }

    return false;
}

}
