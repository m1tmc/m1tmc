#include "control/PacketMutationArchive.hpp"
#include "control/PacketHex.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::filesystem::path;
using std::int64_t;
using std::move;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_ARCHIVE_BYTES = 1024 * 1024;

void check(bool condition, string_view message) {
    if (!condition) throw runtime_error(string(message));
}

uint64_t unsigned_number(const json& value, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    check(value.is_number_integer() && (value.is_number_unsigned() || value.get<int64_t>() >= 0), "Expected a nonnegative integer.");
    const auto result = value.get<uint64_t>();
    check(result <= maximum, "Mutation archive integer exceeds its limit.");
    return result;
}

string text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected a mutation archive string.");
    auto result = value.get<string>();
    check(result.size() <= maximum, "Mutation archive string exceeds its limit.");
    return result;
}

json batch_json(const PacketMutationBatch& batch) {
    const auto& source = batch.source;
    const auto& recipe = batch.recipe;
    const string mode = recipe.mode == PacketMutationMode::ByteXor ? "bytes" : recipe.mode == PacketMutationMode::FieldBoundaries ? "boundaries" : "field";
    json cases = json::array();
    for (const auto& item : batch.cases) cases.push_back({{"index", item.index}, {"case_id", batch.id + ":" + to_string(item.index)}, {"change", item.change}, {"status", packet_mutation_status_name(item.status)}, {"reason", item.reason}, {"payload_hex", item.packet ? json(encode_packet_hex(item.packet->payload)) : json(nullptr)}});
    return {{"schema_version", 1}, {"generator", PACKET_MUTATION_GENERATOR}, {"batch_id", batch.id}, {"source", {{"draft_id", source.draft_id}, {"source_sequence", source.source_sequence}, {"protocol", source.context.protocol_version}, {"state", "play"}, {"direction", source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}, {"packet_id", source.packet.identifier}, {"payload_hex", encode_packet_hex(source.packet.payload)}}}, {"recipe", {{"mode", mode}, {"field", recipe.field}, {"values", recipe.values}, {"count", recipe.count}, {"seed", recipe.seed}, {"offset", recipe.offset ? json(*recipe.offset) : json(nullptr)}}}, {"cases", move(cases)}};
}

expected<void, string> save_text(const path& file, string_view text) {
    if (file.empty() || file.native().size() > 4096 || file.native().find('\0') != path::string_type::npos) return unexpected("Choose a nonempty file path of at most 4096 characters.");
    std::ofstream output(file, std::ios::binary | std::ios::out | std::ios::noreplace);
    if (!output) return unexpected("Could not create the file. Choose a writable path that does not already exist.");
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    if (!output) {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        return unexpected("Could not finish writing the file.");
    }
    return {};
}

}

expected<string, string> serialize_packet_mutations(const PacketMutationBatch& batch) {
    const auto generated = generate_packet_mutations(batch.source, batch.recipe);
    if (!generated) return unexpected(generated.error());
    if (batch_json(*generated) != batch_json(batch)) return unexpected("Mutation batch no longer matches its source and recipe.");
    auto text = batch_json(batch).dump(2) + '\n';
    if (text.size() > MAXIMUM_ARCHIVE_BYTES) return unexpected("Mutation archive exceeds 1 MiB.");
    return text;
}

expected<PacketMutationBatch, string> parse_packet_mutations(string_view text) {
    if (text.size() > MAXIMUM_ARCHIVE_BYTES) return unexpected("Mutation archive exceeds 1 MiB.");
    try {
        size_t nodes = 0;
        const auto document = json::parse(text, [&](int depth, json::parse_event_t, json&) { check(depth <= 16 && ++nodes <= 20000, "Mutation archive exceeds its JSON depth or node limit."); return true; });
        check(document.is_object() && unsigned_number(document.at("schema_version"), 1) == 1 && document.at("generator") == PACKET_MUTATION_GENERATOR, "Unsupported mutation archive or generator version.");
        const auto& saved_source = document.at("source");
        PacketMutationSource source;
        source.draft_id = unsigned_number(saved_source.at("draft_id"));
        source.source_sequence = unsigned_number(saved_source.at("source_sequence"));
        source.context.protocol_version = static_cast<std::int32_t>(unsigned_number(saved_source.at("protocol"), std::numeric_limits<std::int32_t>::max()));
        check(saved_source.at("state") == "play", "Mutation source must be a Play packet.");
        source.context.state = ProtocolState::Play;
        const auto direction = text_value(saved_source.at("direction"), 3);
        check(direction == "c2s" || direction == "s2c", "Unknown mutation packet direction.");
        source.context.direction = direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
        source.packet.identifier = static_cast<std::int32_t>(unsigned_number(saved_source.at("packet_id"), std::numeric_limits<std::int32_t>::max()));
        const auto bytes = text_value(saved_source.at("payload_hex"), 2 * MAXIMUM_MUTATION_PAYLOAD);
        const auto payload = parse_packet_hex(bytes.empty() ? "-" : bytes);
        check(payload.has_value(), "Source payload contains invalid hexadecimal bytes.");
        source.packet.payload = *payload;
        const auto& saved_recipe = document.at("recipe");
        PacketMutationRecipe recipe;
        const auto mode = text_value(saved_recipe.at("mode"), 16);
        check(mode == "bytes" || mode == "field" || mode == "boundaries", "Unknown mutation mode.");
        recipe.mode = mode == "bytes" ? PacketMutationMode::ByteXor : mode == "boundaries" ? PacketMutationMode::FieldBoundaries : PacketMutationMode::FieldValues;
        recipe.field = text_value(saved_recipe.at("field"), 256);
        const auto& values = saved_recipe.at("values");
        check(values.is_array() && values.size() <= MAXIMUM_MUTATION_CASES, "Mutation recipe exceeds its value limit.");
        for (const auto& value : values) recipe.values.push_back(text_value(value, 128));
        recipe.count = static_cast<size_t>(unsigned_number(saved_recipe.at("count"), MAXIMUM_MUTATION_CASES));
        recipe.seed = unsigned_number(saved_recipe.at("seed"));
        if (!saved_recipe.at("offset").is_null()) recipe.offset = static_cast<size_t>(unsigned_number(saved_recipe.at("offset"), MAXIMUM_MUTATION_PAYLOAD - 1));
        const auto generated = generate_packet_mutations(source, recipe);
        check(generated.has_value(), generated ? "" : generated.error());
        check(document == batch_json(*generated), "Saved cases, validation results or batch identity disagree with the source and recipe.");
        return *generated;
    } catch (const std::exception& error) { return unexpected("Invalid mutation archive: " + string(error.what())); }
}

expected<PacketMutationBatch, string> load_packet_mutations(const path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return unexpected("Could not open the mutation archive.");
    string text;
    std::array<char, 8192> buffer{};
    while (input) {
        input.read(buffer.data(), buffer.size());
        const auto count = static_cast<size_t>(input.gcount());
        if (count > MAXIMUM_ARCHIVE_BYTES - text.size()) return unexpected("Mutation archive exceeds 1 MiB.");
        text.append(buffer.data(), count);
    }
    if (!input.eof()) return unexpected("Could not read the mutation archive.");
    return parse_packet_mutations(text);
}

expected<void, string> save_packet_mutations(const path& file, const PacketMutationBatch& batch) {
    const auto text = serialize_packet_mutations(batch);
    return text ? save_text(file, *text) : expected<void, string>(unexpected(text.error()));
}

expected<string, string> packet_mutation_script(const PacketMutationBatch& batch) {
    const auto verified = serialize_packet_mutations(batch);
    if (!verified) return unexpected(verified.error());
    string text;
    for (const auto& item : batch.cases) if (packet_mutation_can_stage(item)) {
        text += "send " + string(batch.source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + to_string(item.packet->identifier) + " " + (item.packet->payload.empty() ? "-" : encode_packet_hex(item.packet->payload)) + '\n';
        if (text.size() > 65536) return unexpected("Cases exceed the script's 64 KiB limit. Generate fewer cases or choose a smaller packet.");
    }
    if (text.empty()) return unexpected("No non-rejected cases are available for a script.");
    return text;
}

expected<void, string> save_packet_mutation_script(const path& file, const PacketMutationBatch& batch) {
    const auto text = packet_mutation_script(batch);
    return text ? save_text(file, *text) : expected<void, string>(unexpected(text.error()));
}

}
