#include "control/PacketMutation.hpp"
#include "control/PacketHex.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <sstream>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::from_chars;
using std::istringstream;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

string_view trim(string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

bool printable(string_view text, size_t maximum) {
    return !text.empty() && text.size() <= maximum && std::all_of(text.begin(), text.end(), [](unsigned char value) { return value >= 32 && value < 127; });
}

bool number(string_view text, uint64_t& value) {
    const auto parsed = from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

void locate(const vector<PacketField>& fields, string_view requested, const string& prefix, const PacketField*& found, bool& ambiguous) {
    for (const auto& field : fields) {
        const string path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        if (path == requested) { if (found) ambiguous = true; found = &field; }
        locate(field.children, requested, path, found, ambiguous);
    }
}

template<class Number> string floating_text(Number value) {
    std::array<char, 64> buffer{};
    const auto encoded = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::general, std::numeric_limits<Number>::max_digits10);
    return string(buffer.data(), encoded.ptr);
}

expected<vector<string>, string> boundary_values(const PacketField& field) {
    const auto& encoding = *field.encoding;
    const auto& kind = encoding.kind;
    vector<string> values;
    if (kind == "bool" || kind == "bit") values = {"false", "true"};
    else if (kind == "f32") values = {"0", "1", "-1", floating_text(std::numeric_limits<float>::lowest()), floating_text(std::numeric_limits<float>::max()), floating_text(std::numeric_limits<float>::min()), floating_text(std::numeric_limits<float>::denorm_min()), floating_text(std::numeric_limits<float>::epsilon())};
    else if (kind == "f64") values = {"0", "1", "-1", floating_text(std::numeric_limits<double>::lowest()), floating_text(std::numeric_limits<double>::max()), floating_text(std::numeric_limits<double>::min()), floating_text(std::numeric_limits<double>::denorm_min()), floating_text(std::numeric_limits<double>::epsilon())};
    else if (kind == "varint" || kind == "varlong" || kind == "packed_i" || kind == "packed_u" || kind.starts_with('i') || kind.starts_with('u')) {
        const size_t bits = encoding.bits ? encoding.bits : kind == "varint" ? 32 : kind == "varlong" ? 64 : encoding.length * 8;
        if (!bits || bits > 64) return unexpected("Unsupported numeric field width.");
        const bool signed_value = kind == "varint" || kind == "varlong" || kind == "packed_i" || kind.starts_with('i');
        values = {"0", "1", "-1"};
        if (signed_value) {
            const auto magnitude = uint64_t{1} << (bits - 1);
            values.push_back("-" + to_string(magnitude));
            values.push_back(to_string(magnitude - 1));
            values.push_back(to_string(magnitude));
            values.push_back("-" + to_string(magnitude + 1));
        } else {
            const auto maximum = bits == 64 ? std::numeric_limits<uint64_t>::max() : (uint64_t{1} << bits) - 1;
            values.push_back(to_string(maximum));
            values.push_back(bits == 64 ? "18446744073709551616" : to_string(maximum + 1));
        }
        if (field.integer) {
            values.push_back(to_string(*field.integer));
            if (*field.integer > std::numeric_limits<std::int64_t>::min()) values.push_back(to_string(*field.integer - 1));
            if (*field.integer < std::numeric_limits<std::int64_t>::max()) values.push_back(to_string(*field.integer + 1));
        }
    } else return unexpected("Automatic boundaries require an editable numeric or boolean field. Use explicit field values for other fields.");
    for (const auto& [value, label] : encoding.choices) {
        static_cast<void>(label);
        if (values.size() == MAXIMUM_MUTATION_CASES) break;
        values.push_back(value);
    }
    vector<string> unique;
    for (const auto& value : values) if (std::find(unique.begin(), unique.end(), value) == unique.end()) unique.push_back(value);
    return unique;
}

uint64_t next_random(uint64_t& state) {
    auto value = (state += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

expected<string, string> identity(const PacketMutationSource& source, const PacketMutationRecipe& recipe) {
    const json canonical = {{"generator", PACKET_MUTATION_GENERATOR}, {"protocol", source.context.protocol_version}, {"direction", source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}, {"state", "play"}, {"packet_id", source.packet.identifier}, {"payload", encode_packet_hex(source.packet.payload)}, {"mode", static_cast<int>(recipe.mode)}, {"field", recipe.field}, {"values", recipe.values}, {"count", recipe.count}, {"seed", recipe.seed}, {"offset", recipe.offset ? json(*recipe.offset) : json(nullptr)}};
    const auto text = canonical.dump();
    std::array<unsigned char, 32> digest{};
    unsigned int length = 0;
    if (EVP_Digest(text.data(), text.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 || length != digest.size()) return unexpected("Could not calculate the mutation batch identity.");
    string result;
    constexpr string_view digits = "0123456789abcdef";
    for (const auto value : digest) { result += digits[value >> 4]; result += digits[value & 15]; }
    return result;
}

void validate_case(PacketMutationCase& item, const PacketMutationSource& source) {
    if (!item.packet) return;
    if (item.packet->payload.size() > MAXIMUM_MUTATION_PAYLOAD) { item.status = PacketMutationStatus::Rejected; item.reason = "Payload exceeds the 4 KiB mutation limit; candidate bytes were not retained."; item.packet.reset(); return; }
    if (!decode_typed_play_packet(*item.packet, source.context)) { item.status = PacketMutationStatus::Rejected; item.reason = "Known packet payload failed validation."; return; }
    const auto layout = decode_packet_structure(*item.packet, source.context);
    if (layout.status == StructuredDecodeStatus::Malformed) { item.status = PacketMutationStatus::Rejected; item.reason = "Malformed packet layout: " + layout.message; return; }
    if (item.packet->payload == source.packet.payload) { item.status = PacketMutationStatus::Unchanged; item.reason = "Original payload; baseline control case."; }
    else if (layout.status == StructuredDecodeStatus::Complete) { item.status = PacketMutationStatus::Validated; item.reason = "Current typed and layout validators passed; Minecraft acceptance is unverified."; }
    else { item.status = PacketMutationStatus::Opaque; item.reason = "Typed checks passed; layout is partial or unknown. Semantics are unverified."; }
}

}

expected<PacketMutationRecipe, string> parse_packet_mutation_recipe(string_view text) {
    if (text.size() > 8192) return unexpected("Mutation recipe exceeds 8192 characters.");
    if (std::any_of(text.begin(), text.end(), [](unsigned char value) { return (value < 32 && value != '\t') || value >= 127; })) return unexpected("Mutation recipes require one line of printable ASCII text.");
    istringstream input{string(text)};
    string mode, extra;
    input >> mode;
    PacketMutationRecipe recipe;
    if (mode == "field") {
        input >> recipe.field;
        string values;
        std::getline(input >> std::ws, values);
        if (!printable(recipe.field, 256) || recipe.field.find('=') != string::npos || values.empty()) return unexpected("Use field <path> boundaries or field <path> <comma-separated values>.");
        if (trim(values) == "boundaries") recipe.mode = PacketMutationMode::FieldBoundaries;
        else {
            string_view remaining = values;
            do {
                const auto separator = remaining.find(',');
                const auto value = trim(remaining.substr(0, separator));
                if (!printable(value, 128) || recipe.values.size() == MAXIMUM_MUTATION_CASES) return unexpected("Use 1..64 nonempty field values, each at most 128 printable characters. Commas separate values.");
                recipe.values.emplace_back(value);
                if (separator == string_view::npos) break;
                remaining.remove_prefix(separator + 1);
            } while (true);
        }
    } else if (mode == "bytes") {
        recipe.mode = PacketMutationMode::ByteXor;
        string count, seed, offset;
        uint64_t count_value = 0, offset_value = 0;
        input >> count >> seed;
        if (!number(count, count_value) || !count_value || count_value > MAXIMUM_MUTATION_CASES || !number(seed, recipe.seed)) return unexpected("Use bytes <1..64 cases> <unsigned 64-bit seed> [payload offset].");
        recipe.count = static_cast<size_t>(count_value);
        if (input >> offset) {
            if (!number(offset, offset_value) || offset_value >= MAXIMUM_MUTATION_PAYLOAD) return unexpected("Payload offset must be 0..4095 and lie inside the source payload.");
            recipe.offset = static_cast<size_t>(offset_value);
        }
        if (input >> extra) return unexpected("Unexpected mutation recipe arguments.");
    } else return unexpected("Use field <path> boundaries, field <path> <value,value,...> or bytes <count> <seed> [offset].");
    return recipe;
}

expected<PacketMutationBatch, string> generate_packet_mutations(const PacketMutationSource& source, const PacketMutationRecipe& recipe) {
    if (source.context.protocol_version != 772 || source.context.state != ProtocolState::Play || (source.context.direction != PacketDirection::ClientToServer && source.context.direction != PacketDirection::ServerToClient) || source.packet.identifier < 0) return unexpected("Mutation previews require a protocol-772 Play packet with a valid direction and ID.");
    if (source.packet.payload.size() > MAXIMUM_MUTATION_PAYLOAD) return unexpected("Mutation source exceeds 4 KiB. Choose a smaller draft.");
    if (!decode_typed_play_packet(source.packet, source.context)) return unexpected("Source packet failed its current typed validator.");
    const auto layout = decode_packet_structure(source.packet, source.context);
    if (layout.status == StructuredDecodeStatus::Malformed) return unexpected("Source packet layout is malformed.");
    PacketMutationBatch batch{{}, source, recipe, {}};
    if (recipe.mode == PacketMutationMode::FieldValues || recipe.mode == PacketMutationMode::FieldBoundaries) {
        if (!printable(recipe.field, 256) || recipe.field.find('=') != string::npos || recipe.count || recipe.seed || recipe.offset) return unexpected("Invalid field mutation recipe.");
        if (layout.status != StructuredDecodeStatus::Complete) return unexpected("Field mutations require a fully decoded source layout. Byte previews also support opaque packets.");
        const PacketField* field = nullptr;
        bool ambiguous = false;
        locate(layout.fields, recipe.field, {}, field, ambiguous);
        if (!field || ambiguous || !field->encoding) return unexpected("Select an exact, editable field path from packet inspection.");
        vector<string> values;
        if (recipe.mode == PacketMutationMode::FieldBoundaries) {
            if (!recipe.values.empty()) return unexpected("Boundary recipes cannot also specify values.");
            const auto generated = boundary_values(*field);
            if (!generated) return unexpected(generated.error());
            values = *generated;
        } else values = recipe.values;
        if (values.empty() || values.size() > MAXIMUM_MUTATION_CASES) return unexpected("A mutation batch requires 1..64 cases.");
        for (const auto& value : values) {
            if (!printable(value, 128)) return unexpected("Field value exceeds its printable 128-character limit.");
            PacketMutationCase item{batch.cases.size() + 1, recipe.field + "=" + value, PacketMutationStatus::Rejected, {}, {}};
            const auto edited = edit_packet_field(source.packet, source.context, item.change);
            if (edited) item.packet = MinecraftPacket{source.packet.identifier, *edited};
            else item.reason = edited.error();
            validate_case(item, source);
            batch.cases.push_back(move(item));
        }
    } else if (recipe.mode == PacketMutationMode::ByteXor) {
        if (!recipe.field.empty() || !recipe.values.empty() || !recipe.count || recipe.count > MAXIMUM_MUTATION_CASES || source.packet.payload.empty() || (recipe.offset && *recipe.offset >= source.packet.payload.size())) return unexpected("Byte mutations require 1..64 cases, a nonempty source payload and an offset inside that payload.");
        uint64_t state = recipe.seed;
        std::set<std::pair<size_t, unsigned int>> seen;
        for (size_t attempt = 0; batch.cases.size() < recipe.count && attempt < recipe.count * 64; ++attempt) {
            const auto offset = recipe.offset ? *recipe.offset : static_cast<size_t>(next_random(state) % source.packet.payload.size());
            const auto mask = static_cast<unsigned int>(1 + next_random(state) % 255);
            if (!seen.emplace(offset, mask).second) continue;
            auto packet = source.packet;
            packet.payload[offset] ^= static_cast<byte>(mask);
            PacketMutationCase item{batch.cases.size() + 1, "payload[" + to_string(offset) + "] xor " + to_string(mask), PacketMutationStatus::Rejected, move(packet), {}};
            validate_case(item, source);
            batch.cases.push_back(move(item));
        }
        if (batch.cases.size() != recipe.count) return unexpected("Could not generate the requested number of distinct byte cases within the work limit.");
    } else return unexpected("Unknown mutation recipe mode.");
    const auto id = identity(source, recipe);
    if (!id) return unexpected(id.error());
    batch.id = *id;
    return batch;
}

string_view packet_mutation_status_name(PacketMutationStatus status) {
    if (status == PacketMutationStatus::Validated) return "validated";
    if (status == PacketMutationStatus::Opaque) return "opaque";
    if (status == PacketMutationStatus::Unchanged) return "unchanged";
    return "rejected";
}

string packet_mutation_recipe_text(const PacketMutationRecipe& recipe) {
    if (recipe.mode == PacketMutationMode::ByteXor) return "bytes " + to_string(recipe.count) + " " + to_string(recipe.seed) + (recipe.offset ? " " + to_string(*recipe.offset) : "");
    string result = "field " + recipe.field + " ";
    if (recipe.mode == PacketMutationMode::FieldBoundaries) return result + "boundaries";
    for (size_t index = 0; index < recipe.values.size(); ++index) result += (index ? "," : "") + recipe.values[index];
    return result;
}

bool packet_mutation_can_stage(const PacketMutationCase& item) {
    return item.packet && item.status != PacketMutationStatus::Rejected;
}

}
