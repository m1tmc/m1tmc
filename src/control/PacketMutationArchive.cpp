#include "control/PacketMutationArchive.hpp"
#include "control/ExperimentScript.hpp"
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
using std::int32_t;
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

constexpr int MAXIMUM_ARCHIVE_JSON_DEPTH = 16;
constexpr size_t MAXIMUM_ARCHIVE_JSON_NODES = 20000;
constexpr size_t MAXIMUM_ARCHIVE_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_MODE_CHARACTERS = 16;

constexpr size_t maximum_archive_bytes = 1024 * 1024;

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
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

json source_json(const PacketMutationSource& source) {
    return {
        {"draft_id", source.draft_id},
        {"source_sequence", source.source_sequence},
        {"protocol", source.context.protocol_version},
        {"state", "play"},
        {"direction", source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
        {"packet_id", source.packet.identifier},
        {"payload_hex", encode_packet_hex(source.packet.payload)}
    };
}

json recipe_json(const PacketMutationRecipe& recipe) {
    string mode = "field";
    if (recipe.mode == PacketMutationMode::ByteXor) {
        mode = "bytes";
    } else if (recipe.mode == PacketMutationMode::FieldBoundaries) {
        mode = "boundaries";
    }
    return {
        {"mode", mode},
        {"field", recipe.field},
        {"values", recipe.values},
        {"count", recipe.count},
        {"seed", recipe.seed},
        {"offset", recipe.offset ? json(*recipe.offset) : json(nullptr)}
    };
}

json case_json(const PacketMutationCase& item, const string& batch_id) {
    json payload = nullptr;
    if (item.packet) {
        payload = encode_packet_hex(item.packet->payload);
    }
    return {
        {"index", item.index},
        {"case_id", batch_id + ":" + to_string(item.index)},
        {"change", item.change},
        {"status", packet_mutation_status_name(item.status)},
        {"reason", item.reason},
        {"payload_hex", move(payload)}
    };
}

json batch_json(const PacketMutationBatch& batch) {
    json cases = json::array();
    for (const auto& item : batch.cases) {
        cases.push_back(case_json(item, batch.id));
    }
    return {
        {"schema_version", 1},
        {"generator", PACKET_MUTATION_GENERATOR},
        {"batch_id", batch.id},
        {"source", source_json(batch.source)},
        {"recipe", recipe_json(batch.recipe)},
        {"cases", move(cases)}
    };
}

PacketMutationSource read_source(const json& saved) {
    PacketMutationSource source;
    source.draft_id = unsigned_number(saved.at("draft_id"));
    source.source_sequence = unsigned_number(saved.at("source_sequence"));
    source.context.protocol_version = static_cast<int32_t>(unsigned_number(saved.at("protocol"), std::numeric_limits<int32_t>::max()));
    check(saved.at("state") == "play", "Mutation source must be a Play packet.");
    source.context.state = ProtocolState::Play;
    const string direction = text_value(saved.at("direction"), 3);
    check(direction == "c2s" || direction == "s2c", "Unknown mutation packet direction.");
    if (direction == "c2s") {
        source.context.direction = PacketDirection::ClientToServer;
    } else {
        source.context.direction = PacketDirection::ServerToClient;
    }
    source.packet.identifier = static_cast<int32_t>(unsigned_number(saved.at("packet_id"), std::numeric_limits<int32_t>::max()));
    const string bytes = text_value(saved.at("payload_hex"), 2 * MAXIMUM_MUTATION_PAYLOAD);
    const auto payload = parse_packet_hex(bytes.empty() ? "-" : bytes);
    check(payload.has_value(), "Source payload contains invalid hexadecimal bytes.");
    source.packet.payload = *payload;
    return source;
}

PacketMutationRecipe read_recipe(const json& saved) {
    PacketMutationRecipe recipe;
    const string mode = text_value(saved.at("mode"), MAXIMUM_MODE_CHARACTERS);
    check(mode == "bytes" || mode == "field" || mode == "boundaries", "Unknown mutation mode.");
    if (mode == "bytes") {
        recipe.mode = PacketMutationMode::ByteXor;
    } else if (mode == "boundaries") {
        recipe.mode = PacketMutationMode::FieldBoundaries;
    } else {
        recipe.mode = PacketMutationMode::FieldValues;
    }
    recipe.field = text_value(saved.at("field"), MAXIMUM_MUTATION_FIELD_CHARACTERS);
    const auto& values = saved.at("values");
    check(values.is_array() && values.size() <= MAXIMUM_MUTATION_CASES, "Mutation recipe exceeds its value limit.");
    for (const auto& value : values) {
        recipe.values.push_back(text_value(value, MAXIMUM_MUTATION_VALUE_CHARACTERS));
    }
    recipe.count = static_cast<size_t>(unsigned_number(saved.at("count"), MAXIMUM_MUTATION_CASES));
    recipe.seed = unsigned_number(saved.at("seed"));
    if (!saved.at("offset").is_null()) {
        recipe.offset = static_cast<size_t>(unsigned_number(saved.at("offset"), MAXIMUM_MUTATION_PAYLOAD - 1));
    }
    return recipe;
}

expected<void, string> save_text(const path& file, string_view text) {
    if (file.empty() || file.native().size() > MAXIMUM_ARCHIVE_PATH_CHARACTERS || file.native().find('\0') != path::string_type::npos) {
        return unexpected("Choose a nonempty file path of at most 4096 characters.");
    }
    std::ofstream output(file, std::ios::binary | std::ios::out | std::ios::noreplace);
    if (!output) {
        return unexpected("Could not create the file. Choose a writable path that does not already exist.");
    }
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
    if (!generated) {
        return unexpected(generated.error());
    }
    if (batch.cases.size() != generated->cases.size()) {
        return unexpected("Mutation batch no longer matches its source and recipe.");
    }
    for (size_t index = 0; index < batch.cases.size(); ++index) {
        const auto& item = batch.cases[index];
        if (item.status != generated->cases[index].status
            || (item.packet && item.packet->identifier != batch.source.packet.identifier)) {
            return unexpected("Mutation batch no longer matches its source and recipe.");
        }
    }
    const json saved = batch_json(batch);
    if (batch_json(*generated) != saved) {
        return unexpected("Mutation batch no longer matches its source and recipe.");
    }
    string text = saved.dump(2) + '\n';
    if (text.size() > maximum_archive_bytes) {
        return unexpected("Mutation archive exceeds 1 MiB.");
    }
    return text;
}

expected<PacketMutationBatch, string> parse_packet_mutations(string_view text) {
    if (text.size() > maximum_archive_bytes) {
        return unexpected("Mutation archive exceeds 1 MiB.");
    }
    try {
        size_t nodes = 0;
        const auto within_parse_limits = [&nodes](int depth, json::parse_event_t, json&) {
            check(depth <= MAXIMUM_ARCHIVE_JSON_DEPTH && ++nodes <= MAXIMUM_ARCHIVE_JSON_NODES, "Mutation archive exceeds its JSON depth or node limit.");
            return true;
        };
        const json document = json::parse(text, within_parse_limits);
        check(document.is_object() && unsigned_number(document.at("schema_version"), 1) == 1
            && document.at("generator") == PACKET_MUTATION_GENERATOR, "Unsupported mutation archive or generator version.");
        const auto source = read_source(document.at("source"));
        const auto recipe = read_recipe(document.at("recipe"));
        const auto generated = generate_packet_mutations(source, recipe);
        if (!generated) {
            throw runtime_error(generated.error());
        }
        check(document == batch_json(*generated), "Saved cases, validation results or batch identity disagree with the source and recipe.");
        return *generated;
    } catch (const std::exception& error) {
        return unexpected("Invalid mutation archive: " + string(error.what()));
    }
}

expected<PacketMutationBatch, string> load_packet_mutations(const path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        return unexpected("Could not open the mutation archive.");
    }
    string text;
    std::array<char, 8192> buffer{};
    while (input) {
        input.read(buffer.data(), buffer.size());
        const size_t count = static_cast<size_t>(input.gcount());
        if (count > maximum_archive_bytes - text.size()) {
            return unexpected("Mutation archive exceeds 1 MiB.");
        }
        text.append(buffer.data(), count);
    }
    if (!input.eof()) {
        return unexpected("Could not read the mutation archive.");
    }
    return parse_packet_mutations(text);
}

expected<void, string> save_packet_mutations(const path& file, const PacketMutationBatch& batch) {
    const auto text = serialize_packet_mutations(batch);
    if (!text) {
        return unexpected(text.error());
    }
    return save_text(file, *text);
}

expected<string, string> packet_mutation_script(const PacketMutationBatch& batch) {
    const auto verified = serialize_packet_mutations(batch);
    if (!verified) {
        return unexpected(verified.error());
    }
    const string direction = batch.source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    string text;
    for (const auto& item : batch.cases) {
        if (!packet_mutation_can_stage(item)) {
            continue;
        }
        string payload = "-";
        if (!item.packet->payload.empty()) {
            payload = encode_packet_hex(item.packet->payload);
        }
        text += "send " + direction + " " + to_string(item.packet->identifier) + " " + payload + '\n';
        if (text.size() > MAXIMUM_SCRIPT_BYTES) {
            return unexpected("Cases exceed the script's 64 KiB limit. Generate fewer cases or choose a smaller packet.");
        }
    }
    if (text.empty()) {
        return unexpected("No non-rejected cases are available for a script.");
    }
    return text;
}

expected<void, string> save_packet_mutation_script(const path& file, const PacketMutationBatch& batch) {
    const auto text = packet_mutation_script(batch);
    if (!text) {
        return unexpected(text.error());
    }
    return save_text(file, *text);
}

}
