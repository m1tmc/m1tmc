// SPDX-License-Identifier: MPL-2.0

#include "control/PacketVariantArchive.hpp"

#include "control/Program.hpp"
#include "control/PacketHex.hpp"
#include "platform/Files.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <limits>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr int MAXIMUM_ARCHIVE_JSON_DEPTH = 16;
constexpr size_t MAXIMUM_ARCHIVE_JSON_NODES = 20000;
constexpr size_t MAXIMUM_ARCHIVE_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_MODE_CHARACTERS = 16;
constexpr size_t MAXIMUM_ARCHIVE_BYTES = 1024 * 1024;

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

uint64_t unsigned_number(const json& value, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    check(value.is_number_integer() && (value.is_number_unsigned() || value.get<int64_t>() >= 0), "Expected a nonnegative integer.");

    const auto result = value.get<uint64_t>();
    check(result <= maximum, "Packet variant archive integer exceeds its limit.");

    return result;
}

const string& text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected a packet variant archive string.");

    const auto& result = value.get_ref<const string&>();
    check(result.size() <= maximum, "Packet variant archive string exceeds its limit.");

    return result;
}

json source_json(const PacketVariationSource& source) {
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

json recipe_json(const PacketVariationSettings& recipe) {
    string mode = "field";

    if (recipe.mode == PacketVariationMode::ByteXor) {
        mode = "bytes";
    } else if (recipe.mode == PacketVariationMode::FieldBoundaries) {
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

json case_json(const PacketVariant& item, const string& batch_id) {
    json payload = nullptr;

    if (item.packet) {
        payload = encode_packet_hex(item.packet->payload);
    }

    return {
        {"index", item.index},
        {"case_id", batch_id + ":" + to_string(item.index)},
        {"change", item.change},
        {"status", packet_variant_status_name(item.status)},
        {"reason", item.reason},
        {"payload_hex", std::move(payload)}
    };
}

json batch_json(const PacketVariantBatch& batch) {
    json cases = json::array();

    for (const auto& item : batch.cases) {
        cases.push_back(case_json(item, batch.id));
    }

    return {
        {"schema_version", 1},
        {"generator", PACKET_VARIATION_GENERATOR},
        {"batch_id", batch.id},
        {"source", source_json(batch.source)},
        {"recipe", recipe_json(batch.recipe)},
        {"cases", std::move(cases)}
    };
}

PacketVariationSource read_source(const json& saved) {
    PacketVariationSource source;
    source.draft_id = unsigned_number(saved.at("draft_id"));
    source.source_sequence = unsigned_number(saved.at("source_sequence"));

    source.context.protocol_version = static_cast<int32_t>(unsigned_number(saved.at("protocol"), std::numeric_limits<int32_t>::max()));
    check(saved.at("state") == "play", "Source packet must be a Play packet.");
    source.context.state = ProtocolState::Play;

    const auto& direction = text_value(saved.at("direction"), 3);
    check(direction == "c2s" || direction == "s2c", "Unknown packet direction.");
    source.context.direction = direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;

    source.packet.identifier = static_cast<int32_t>(unsigned_number(saved.at("packet_id"), std::numeric_limits<int32_t>::max()));
    auto payload = parse_packet_hex(text_value(saved.at("payload_hex"), 2 * MAXIMUM_VARIATION_PAYLOAD));
    check(payload.has_value(), "Source payload contains invalid hexadecimal bytes.");
    source.packet.payload = std::move(*payload);

    return source;
}

PacketVariationSettings read_recipe(const json& saved) {
    PacketVariationSettings recipe;
    const auto& mode = text_value(saved.at("mode"), MAXIMUM_MODE_CHARACTERS);
    check(mode == "bytes" || mode == "field" || mode == "boundaries", "Unknown variation mode.");

    if (mode == "bytes") {
        recipe.mode = PacketVariationMode::ByteXor;
    } else if (mode == "boundaries") {
        recipe.mode = PacketVariationMode::FieldBoundaries;
    } else {
        recipe.mode = PacketVariationMode::FieldValues;
    }

    recipe.field = text_value(saved.at("field"), MAXIMUM_VARIATION_FIELD_CHARACTERS);
    const auto& values = saved.at("values");
    check(values.is_array() && values.size() <= MAXIMUM_VARIATION_CASES, "The variation settings exceed its value limit.");

    for (const auto& value : values) {
        recipe.values.push_back(text_value(value, MAXIMUM_VARIATION_VALUE_CHARACTERS));
    }

    recipe.count = static_cast<size_t>(unsigned_number(saved.at("count"), MAXIMUM_VARIATION_CASES));
    recipe.seed = unsigned_number(saved.at("seed"));
    if (!saved.at("offset").is_null()) {
        recipe.offset = static_cast<size_t>(unsigned_number(saved.at("offset"), MAXIMUM_VARIATION_PAYLOAD - 1));
    }

    return recipe;
}

expected<void, string> save_text(const path& file, string_view text) {
    if (file.empty() || file.native().size() > MAXIMUM_ARCHIVE_PATH_CHARACTERS) {
        return unexpected("Choose a nonempty file path of at most 4096 characters.");
    }

    return save_new_file(file, text);
}

}

expected<string, string> serialize_packet_variants(const PacketVariantBatch& batch) {
    const auto verified = validate_packet_variants(batch);

    if (!verified) {
        return unexpected(verified.error());
    }

    string text = batch_json(batch).dump(2) + '\n';

    if (text.size() > MAXIMUM_ARCHIVE_BYTES) {
        return unexpected("Packet variant archive exceeds 1 MiB.");
    }

    return text;
}

expected<PacketVariantBatch, string> parse_packet_variants(string_view text) {
    if (text.size() > MAXIMUM_ARCHIVE_BYTES) {
        return unexpected("Packet variant archive exceeds 1 MiB.");
    }
    if (text.find('\0') != string_view::npos) {
        return unexpected("Packet variant archive contains a null byte.");
    }

    try {
        size_t nodes = 0;
        std::array<size_t, MAXIMUM_ARCHIVE_JSON_DEPTH + 1> object_keys{};
        json document = json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
            check(depth <= MAXIMUM_ARCHIVE_JSON_DEPTH && ++nodes <= MAXIMUM_ARCHIVE_JSON_NODES, "Packet variant archive exceeds its JSON depth or node limit.");

            if (event == json::parse_event_t::object_start) {
                object_keys[depth] = 0;
            } else if (event == json::parse_event_t::key) {
                ++object_keys[depth - 1];
            } else if (event == json::parse_event_t::object_end) {
                check(value.size() == object_keys[depth], "Duplicate JSON field.");
            }

            return true;
        });

        check(
            document.is_object() &&
            unsigned_number(document.at("schema_version")) == 1 &&
            text_value(document.at("generator"), PACKET_VARIATION_GENERATOR.size()) == PACKET_VARIATION_GENERATOR,
            "Unsupported packet variant archive or generator version."
        );

        const auto source = read_source(document.at("source"));
        const auto recipe = read_recipe(document.at("recipe"));
        auto generated = generate_packet_variants(source, recipe);

        if (!generated) {
            throw runtime_error(generated.error());
        }

        for (auto& item : document.at("cases")) {
            if (item.at("reason") == "Current typed and layout validators passed; Minecraft acceptance is unverified.") {
                item["reason"] = "Current payload and layout validators passed; Minecraft acceptance is unverified.";
            } else if (item.at("reason") == "Typed checks passed; layout is partial or unknown. Semantics are unverified.") {
                item["reason"] = "Payload checks passed; layout is partial or unknown. Semantics are unverified.";
            }
        }

        check(document == batch_json(*generated), "Saved cases, validation results or batch identity disagree with the source and recipe.");

        return generated;
    } catch (const json::exception&) {
        return unexpected("Invalid packet variant archive. Choose a complete archive.");
    } catch (const std::exception& error) {
        return unexpected("Invalid packet variant archive: " + string(error.what()));
    }
}

expected<PacketVariantBatch, string> load_packet_variants(const path& file) {
    const auto text = read_bounded_file(file, MAXIMUM_ARCHIVE_BYTES);

    return text ? parse_packet_variants(*text) : unexpected(text.error());
}

expected<void, string> save_packet_variants(const path& file, const PacketVariantBatch& batch) {
    const auto text = serialize_packet_variants(batch);

    if (!text) {
        return unexpected(text.error());
    }

    return save_text(file, *text);
}

expected<string, string> packet_variant_script(const PacketVariantBatch& batch) {
    const auto verified = validate_packet_variants(batch);

    if (!verified) {
        return unexpected(verified.error());
    }

    const string direction = batch.source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    string text = "protocol " + to_string(batch.source.context.protocol_version) + '\n';
    const auto header_size = text.size();

    for (const auto& item : batch.cases) {
        if (!packet_variant_can_stage(item)) {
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

    if (text.size() == header_size) {
        return unexpected("No non-rejected cases are available for a script.");
    }

    return text;
}

expected<void, string> save_packet_variant_script(const path& file, const PacketVariantBatch& batch) {
    const auto text = packet_variant_script(batch);

    if (!text) {
        return unexpected(text.error());
    }

    return save_text(file, *text);
}

}
