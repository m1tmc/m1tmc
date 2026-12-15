// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketFieldCapabilities.hpp"

#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/PacketDecoderLayout.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/WorldPacketReader.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <tuple>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::map;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace packet_decoder_layout {

DecoderType decoder_type(const json& definition) {
    if (definition.is_string()) {
        return {&definition.get_ref<const string&>(), nullptr};
    }

    if (definition.is_array() && definition.size() == 2 && definition[0].is_string()) {
        return {&definition[0].get_ref<const string&>(), &definition[1]};
    }

    return {};
}

size_t fixed_field_width(string_view kind) {
    if (kind == "bool" || kind == "i8" || kind == "u8") {
        return 1;
    }

    if (kind == "i16" || kind == "u16") {
        return 2;
    }

    if (kind == "i32" || kind == "u32" || kind == "f32") {
        return 4;
    }

    if (kind == "i64" || kind == "u64" || kind == "f64") {
        return 8;
    }

    return 0;
}

bool has_scalar_encoding(string_view kind) {
    return kind == "varint" || kind == "varlong" || kind == "UUID" || fixed_field_width(kind) != 0;
}

void substitute_parameters(json& definition, const json& parameters) {
    if (definition.is_string()) {
        const auto& value = definition.get_ref<const string&>();

        if (value.starts_with('$') && parameters.is_object() && parameters.contains(value.substr(1))) {
            definition = parameters.at(value.substr(1));
        }
    } else if (definition.is_array() || definition.is_object()) {
        for (auto& child : definition) {
            substitute_parameters(child, parameters);
        }
    }
}

const json* decoder_alias(const string& name, const json& direction_types, const json& common_types) {
    const auto specific = direction_types.find(name);

    if (specific != direction_types.end()) {
        return &*specific;
    }

    const auto common = common_types.find(name);
    return common == common_types.end() ? nullptr : &*common;
}

const json* custom_payload_length_parameters(const json& definition, const json& direction_types, const json& common_types) {
    const auto* layout = &definition;

    if (definition.is_string()) {
        layout = decoder_alias(definition.get<string>(), direction_types, common_types);
    }

    if (!layout || !layout->is_array() || (*layout)[0] != "container" || (*layout)[1].size() != 2) {
        return nullptr;
    }

    const auto& data = (*layout)[1][1].at("type");
    return data.is_array() && data[0] == "buffer" ? &data[1] : nullptr;
}

json entity_delta_branch(std::optional<size_t> steps) {
    static const auto coordinates = json::array({
        {{"name", "dX"}, {"type", "i16"}},
        {{"name", "dY"}, {"type", "i16"}},
        {{"name", "dZ"}, {"type", "i16"}}
    });

    if (steps == 0) {
        return json::array({"container", coordinates});
    }

    auto entries = coordinates;
    const json ticks{{"name", "ticks"}, {"type", "varint"}};
    entries.insert(entries.begin(), ticks);
    const auto count = steps ? json(*steps) : json("step count");

    return json::array({"array", {{"count", count}, {"type", json::array({"container", entries})}}});
}

DecoderLayout find_packet_decoder_layout(int32_t identifier, const PacketContext& context) {
    static const json empty = json::object();
    const json* types = &empty;
    const json* common_types = &empty;
    const json* layout = nullptr;
    string name;

    if (context.state == ProtocolState::Play) {
        const auto schema = play_schema(context.protocol_version);

        if (supports_play_context(context) && schema) {
            const char* direction = context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
            const auto names = get_play_packet_names(context);

            if (identifier >= 0 && static_cast<size_t>(identifier) < names.size()) {
                name = names[identifier];
                const auto& packets = schema->at("packets").at(direction);
                const auto found = packets.find(name);

                if (found != packets.end()) {
                    layout = &*found;
                    types = &schema->at("directions").at(direction);
                    common_types = &schema->at("types");
                }
            }
        }
    } else if (get_configuration_custom_payload_identifier(context) == identifier) {
        static const auto custom_payload = json::parse(R"(["container",[
            {"name":"channel","type":["pstring",{"countType":"varint"}]},
            {"name":"data","type":["buffer",{"rest":true}]}]])");
        layout = &custom_payload;
    } else if (get_protocol_definition(context.protocol_version) &&
        (context.direction == PacketDirection::ClientToServer || context.direction == PacketDirection::ServerToClient)) {
        static const auto handshake = json::parse(R"(["container",[
            {"name":"protocol_version","type":"varint"},
            {"name":"server_address","type":["pstring",{"countType":"varint"}]},
            {"name":"server_port","type":"u16"},
            {"name":"next_state","type":"varint"}]])");
        static const auto response = json::parse(R"(["container",[
            {"name":"response_json","type":["pstring",{"countType":"varint"}]}]])");
        static const auto ping = json::parse(R"(["container",[{"name":"payload","type":"i64"}]])");
        static const auto compression = json::parse(R"(["container",[{"name":"threshold","type":"varint"}]])");
        static const auto request = json::parse(R"(["container",[]])");
        EarlyPacket kind = EarlyPacket::None;

        if (
            context.state == ProtocolState::Handshake &&
            context.direction == PacketDirection::ClientToServer &&
            identifier == HANDSHAKE_PACKET_IDENTIFIER
        ) {
            layout = &handshake;
            kind = EarlyPacket::Handshake;
        } else if (context.state == ProtocolState::Status && identifier == STATUS_PING_PACKET_IDENTIFIER) {
            layout = &ping;
            kind = EarlyPacket::Ping;
        } else if (context.state == ProtocolState::Status && identifier == STATUS_INFORMATION_PACKET_IDENTIFIER) {
            if (context.direction == PacketDirection::ClientToServer) {
                layout = &request;
                kind = EarlyPacket::Request;
            } else {
                layout = &response;
                kind = EarlyPacket::Response;
            }
        } else if (context.state == ProtocolState::Login && context.direction == PacketDirection::ServerToClient) {
            const auto identifiers = get_login_packet_identifiers(context);

            if (identifiers && identifiers->set_compression == identifier) {
                layout = &compression;
                kind = EarlyPacket::Compression;
            }
        }

        return {layout, *types, *common_types, false, kind};
    }

    return {layout, *types, *common_types, name == "custom_payload", EarlyPacket::None};
}

}

namespace {

using namespace packet_decoder_layout;

constexpr StructuredDecodeLimits inspection_limits;

class FieldCapabilityLayout {
public:
    FieldCapabilityLayout(PacketFieldCapabilities& result, const json& direction_types, const json& common_types)
        : result(result), direction_types(direction_types), common_types(common_types) {}

    bool read(const json& definition, vector<PacketFieldPathPart>& path, bool conditional = false, std::size_t depth = 0) {
        const auto start = result.fields.size();
        const bool decodable = read_layout(definition, path, conditional, depth);

        if (!decodable) {
            result.fields.resize(start);
        }

        return decodable;
    }

    void read_channel(const json& envelope, const json& definition, string_view channel) {
        vector<PacketFieldPathPart> path{{"channel"}};
        availability.push_back("channel = " + string(channel));
        const auto start = result.fields.size();
        read("string", path, true, 1);
        clear_member_editing(start, path.size());

        if (const auto* length = custom_payload_length_parameters(envelope, direction_types, common_types)) {
            path.back().name = "data_length";
            read_length(*length, path, true, 1);
        }

        path.back().name = "data";
        read(definition, path, true, 1);
        availability.pop_back();
        result.unavailable_encodings.insert("Complete decoding requires a supported custom payload channel");
    }

    void merge_fields() {
        std::map<string, std::size_t> required;
        std::map<std::tuple<string, string, bool>, std::size_t> choices;
        auto fields = std::exchange(result.fields, {});

        for (const auto& field : fields) {
            if (!field.conditional) {
                if (!field.exact_integer) {
                    ++required[pattern(field.parts)];
                }
            }
        }

        for (auto& field : fields) {
            const auto path = pattern(field.parts);

            if (required[path] > 1) {
                result.unavailable_encodings.insert("Ambiguous decoded paths");
                continue;
            }

            const auto [found, inserted] = choices.emplace(std::tuple{path, field.type, field.exact_integer}, result.fields.size());

            if (inserted) {
                result.fields.push_back(std::move(field));
            } else {
                auto& prior = result.fields[found->second];
                prior.conditional &= field.conditional;
                for (auto& alternative : field.availability) {
                    if (std::ranges::find(prior.availability, alternative) == prior.availability.end()) {
                        prior.availability.push_back(std::move(alternative));
                    }
                }

                if (prior.editing && (!field.editing || prior.editing->kind != field.editing->kind ||
                    prior.editing->choices != field.editing->choices || prior.editing->bits != field.editing->bits)) {
                    prior.editing.reset();
                }

                if (prior.byte_count && field.byte_count) {
                    prior.byte_count = std::max(*prior.byte_count, *field.byte_count);
                } else {
                    prior.byte_count.reset();
                }

                if (field.parts.size() == prior.parts.size()) {
                    for (std::size_t index = 0; index < field.parts.size(); ++index) {
                        prior.parts[index].index_count = std::max(prior.parts[index].index_count, field.parts[index].index_count);
                    }
                }
            }
        }
    }

private:
    bool read_layout(const json& definition, vector<PacketFieldPathPart>& path, bool conditional, std::size_t depth) {
        if (depth > inspection_limits.depth) {
            result.unavailable_encodings.insert("Schema nesting beyond inspection limit");
            return false;
        }

        const auto definition_type = decoder_type(definition);

        if (!definition_type.name) {
            result.unavailable_encodings.insert("Unsupported schema shape");
            return false;
        }

        const auto& kind = *definition_type.name;
        const bool parameterized = definition_type.parameters != nullptr;
        const auto* alias = decoder_alias(kind, direction_types, common_types);

        if (alias && *alias != "native") {
            const auto [active, inserted] = active_types.insert(kind);

            if (!inserted) {
                result.unavailable_encodings.insert("Recursive layouts beyond the first expansion");
                return true;
            }

            bool decodable;

            if (parameterized) {
                auto expanded = *alias;
                substitute_parameters(expanded, *definition_type.parameters);
                decodable = read(expanded, path, conditional, depth + 1);
            } else {
                decodable = read(*alias, path, conditional, depth + 1);
            }

            active_types.erase(active);
            return decodable;
        }

        static const json no_parameters = json::object();
        const auto& parameters = parameterized ? *definition_type.parameters : no_parameters;
        const auto child = [&](const json& layout, string name, bool can_be_absent = false, std::size_t count = 0) {
            path.push_back({std::move(name), count});
            const auto decodable = read(layout, path, conditional || can_be_absent, depth + 1);
            path.pop_back();
            return decodable;
        };

        if (kind == "container" && parameterized) {
            bool decodable = true;

            for (const auto& member : parameters) {
                decodable = child(member.at("type"), member.value("name", string{"anonymous"})) && decodable;
            }

            return decodable;
        } else if (kind == "switch" && parameterized) {
            bool decodable = false;
            auto selector = parameters.value("compareTo", string{});

            if (parameters.contains("greaterThan")) {
                selector += " > " + parameters.at("greaterThan").dump();
            }

            for (const auto& [key, branch] : parameters.at("fields").items()) {
                availability.push_back(selector + " = " + key);
                decodable = read(branch, path, true, depth + 1) || decodable;
                availability.pop_back();
            }

            if (parameters.contains("default")) {
                availability.push_back(selector + " has no listed case");
                decodable = read(parameters.at("default"), path, true, depth + 1) || decodable;
                availability.pop_back();
            }

            return decodable;
        } else if (kind == "option" && parameterized) {
            path.push_back({"present"});
            add(path, "boolean", "bool", conditional);
            path.pop_back();
            availability.push_back(pattern(path) + " is present");
            child(parameters, "value", true);
            availability.pop_back();
        } else if (kind == "mapper" && parameterized) {
            const auto start = result.fields.size();
            const auto decodable = read(parameters.at("type"), path, conditional, depth + 1);

            for (auto index = start; index < result.fields.size(); ++index) {
                auto& field = result.fields[index];

                if (field.parts.size() == path.size() && field.editing) {
                    field.editing->choices = parameters.at("mappings").get<map<string, string>>();
                }
            }

            return decodable;
        } else if ((kind == "array" || kind == "topBitSetTerminatedArray" || kind == "entityMetadataLoop") && parameterized) {
            if (kind == "array" && !read_length(parameters, path, conditional, depth)) {
                return false;
            }

            const auto count = kind == "array" ? array_count(parameters) : std::optional(inspection_limits.entries);

            if (!count) {
                return false;
            }

            if (*count == 0) {
                return true;
            }

            const bool may_be_empty = kind == "entityMetadataLoop" || (kind == "array" && !fixed_count(parameters));
            if (!may_be_empty) {
                const auto start = result.fields.size();
                const auto decodable = child(parameters.at("type"), {}, false, *count);
                if (kind == "topBitSetTerminatedArray" && start < result.fields.size()) {
                    auto& slot = result.fields[start];
                    slot.encoding = "packed_u";
                    slot.editing = PacketFieldEncoding{"packed_u", 0, 1, 7, 0, {}};
                }
                return decodable;
            }

            availability.push_back(pattern(path) + " contains the selected index");
            child(parameters.at("type"), {}, true, *count);
            availability.pop_back();

            return true;
        } else if ((kind == "registryEntryHolder" || kind == "registryEntryHolderSet") && parameterized) {
            registry_holder(kind, parameters, path, depth);
        } else if ((kind == "bitfield" || kind == "bitflags") && parameterized) {
            if (kind == "bitflags") {
                read(parameters.at("type"), path, conditional, depth + 1);
                child(parameters.at("type"), "raw");
            }

            return bits(kind, parameters, path, conditional);
        } else if (kind == "count" && parameterized) {
            const auto start = result.fields.size();
            const auto decodable = read(parameters.at("type"), path, conditional, depth + 1);
            clear_member_editing(start, path.size());
            return decodable;
        } else if (has_scalar_encoding(kind)) {
            add_encoded(path, kind, conditional);
        } else if ((kind == "pstring" || kind == "buffer") && parameterized) {
            const bool rest = kind == "buffer" && parameters.value("rest", false);
            std::optional<std::size_t> count;

            if (!rest && !read_length(parameters, path, conditional, depth)) {
                return false;
            }

            if (!rest && !parameters.contains("countType") &&
                (!parameters.contains("count") || !(parameters.at("count").is_string() || fixed_count(parameters)))) {
                result.unavailable_encodings.insert("Unsupported dependent length");
                return false;
            }

            if (parameters.contains("size")) {
                count = parameters.at("size").get<size_t>();
            } else if (!rest && fixed_count(parameters)) {
                const auto size = parameters.at("count").get<std::int64_t>();

                if (size < 0 || static_cast<std::uint64_t>(size) > inspection_limits.packet_bytes) {
                    result.unavailable_encodings.insert("Fixed field outside the inspection limit");
                    return false;
                }

                count = static_cast<std::size_t>(size);
            }

            if (kind == "pstring" && (parameters.contains("countType") && parameters.at("countType") == "varint")) {
                add(path, "string", kind, conditional, {}, PacketFieldEncoding{"string", 0, 0, 0, 0, {}});
            } else {
                add(path, kind == "buffer" ? "bytes" : "string", kind, conditional, count);
            }
        } else if (kind == "bulkChunkData") {
            path.push_back({{}, world_packet::maximum_bulk_chunks});
            add(path, "bytes", "buffer", true);
            path.pop_back();
        } else if (kind == "entityDelta") {
            entity_delta(path, conditional, depth);
        } else if (kind == "anonymousNbt" || kind == "anonOptionalNbt" || kind == "nbt" || kind == "optionalNbt") {
            path.push_back({"value"});
            availability.push_back("NBT tag type determines the value");
            add(path, "number", kind, true);
            add(path, "string", kind, true, {}, PacketFieldEncoding{"nbt_string", 0, 0, 0, 0, {}});
            add(path, "string", kind, true, {}, {}, true);
            availability.pop_back();
            path.pop_back();
            result.unavailable_encodings.insert("Nested NBT paths depend on the observed tags");
        } else if (kind == "lpVec3") {
            add(path, "object", kind, conditional);
        } else if (kind == "compressedNbt") {
            availability.push_back(pattern(path) + " is present");
            add(path, "bytes", kind, true);
            availability.pop_back();
            path.push_back({"compressedLength"});
            add(path, "number", "i16", conditional);
            path.pop_back();
        } else if (kind != "void") {
            result.unavailable_encodings.insert(kind);
            return false;
        }

        return true;
    }

    bool read_length(const json& parameters, vector<PacketFieldPathPart>& path, bool conditional, size_t depth) {
        if (!parameters.contains("countType")) {
            return true;
        }

        const auto start = result.fields.size();
        path.push_back({"length"});
        const auto decodable = read(parameters.at("countType"), path, conditional, depth + 1);
        path.pop_back();
        clear_member_editing(start, path.size() + 1);
        return decodable;
    }

    void clear_member_editing(size_t start, size_t depth) {
        for (auto index = start; index < result.fields.size(); ++index) {
            auto& field = result.fields[index];

            if (field.parts.size() == depth) {
                field.editing.reset();
            }
        }
    }

    static bool fixed_count(const json& parameters) {
        return !parameters.contains("countType") && parameters.contains("count") && parameters.at("count").is_number_integer();
    }

    std::optional<std::size_t> array_count(const json& parameters) {
        if (!fixed_count(parameters)) {
            if (parameters.contains("countType") || (parameters.contains("count") && parameters.at("count").is_string())) {
                return inspection_limits.entries;
            }

            result.unavailable_encodings.insert("Unsupported dependent length");
            return std::nullopt;
        }

        const auto count = parameters.at("count").get<std::int64_t>();

        if (count < 0 || static_cast<std::uint64_t>(count) > inspection_limits.entries) {
            result.unavailable_encodings.insert("Fixed collection outside the inspection limit");
            return std::nullopt;
        }

        return static_cast<std::size_t>(count);
    }

    void registry_holder(const string& kind, const json& parameters, vector<PacketFieldPathPart>& path, std::size_t depth) {
        const auto& alternative = parameters.at("otherwise");
        path.push_back({"wireTag"});
        add(path, "number", "varint", true);
        path.pop_back();

        if (kind == "registryEntryHolder") {
            path.push_back({parameters.at("baseName").get<string>()});
            add_encoded(path, "registry_id", true);
            path.pop_back();
            path.push_back({alternative.at("name").get<string>()});
            read(alternative.at("type"), path, true, depth + 1);
            path.pop_back();
        } else {
            const auto& base = parameters.at("base");
            path.push_back({base.at("name").get<string>()});
            read(base.at("type"), path, true, depth + 1);
            path.back().name = alternative.at("name").get<string>();
            path.push_back({{}, inspection_limits.entries});
            read(alternative.at("type"), path, true, depth + 2);
            path.pop_back();
            path.pop_back();
        }
    }

    bool bits(const string& kind, const json& parameters, vector<PacketFieldPathPart>& path, bool conditional) {
        std::size_t width = 0;

        for (const auto& part : kind == "bitflags" ? parameters.at("flags") : parameters) {
            if (kind == "bitflags") {
                path.push_back({part.get<string>()});
                add_encoded(path, "bit", conditional, 1);
            } else {
                const auto bits = part.at("size").get<std::size_t>();

                if (bits == 0 || bits > 64 || width + bits > 64) {
                    result.unavailable_encodings.insert("Unsupported packed bit width");
                    return false;
                }

                width += bits;
                path.push_back({part.at("name").get<string>()});
                add_encoded(path, part.value("signed", false) ? "packed_i" : "packed_u", conditional, bits, part.value("mappings", map<string, string>{}));
            }

            path.pop_back();
        }

        return kind == "bitflags" || (width != 0 && width % 8 == 0);
    }

    void entity_delta(vector<PacketFieldPathPart>& path, bool conditional, size_t depth) {
        path.push_back({"properties"});
        add_encoded(path, "varint", conditional);
        path.pop_back();
        const auto count = packet_field_path(pattern(path), "properties") + " >> 1";

        availability.push_back(count + " = 0");
        path.push_back({"linear"});
        read(entity_delta_branch(0), path, true, depth + 1);
        path.pop_back();
        availability.pop_back();

        availability.push_back(count + " > 0");
        path.push_back({"steps"});
        read(entity_delta_branch(std::nullopt), path, true, depth + 1);
        path.pop_back();
        availability.pop_back();
    }

    static string pattern(const vector<PacketFieldPathPart>& path) {
        string result;

        for (const auto& part : path) {
            result = packet_field_path(result, part.index_count ? "[]" : part.name);
        }

        return result;
    }

    void add_encoded(const vector<PacketFieldPathPart>& path, const string& kind, bool conditional, size_t bits = 0, map<string, string> choices = {}) {
        const auto width = bits ? (bits + 7) / 8 : fixed_field_width(kind);
        PacketFieldEncoding editing{kind, 0, width, bits, 0, std::move(choices)};
        const auto type = packet_field_value_type(editing);
        add(path, type, kind, conditional, {}, editing);

        if (packet_field_has_exact_integer(editing)) {
            add(path, "string", kind, conditional, {}, {}, true);
        }
    }

    void add(const vector<PacketFieldPathPart>& path, string_view type, const string& encoding, bool conditional,
        std::optional<std::size_t> byte_count = {}, std::optional<PacketFieldEncoding> editing = {}, bool exact_integer = false) {
        if (!path.empty()) {
            result.fields.push_back({path, string(type), encoding, conditional, false, byte_count, exact_integer, std::move(editing), {availability}});
        }
    }

    PacketFieldCapabilities& result;
    const json& direction_types;
    const json& common_types;
    std::set<string> active_types;
    vector<string> availability;
};

}

std::string PacketFieldCapability::field_path(std::span<const std::size_t> indices) const {
    std::string path;
    std::size_t index = 0;

    for (const auto& part : parts) {
        if (part.index_count) {
            const auto position = index < indices.size() ? indices[index] : 0;
            path = packet_field_path(path, "[" + std::to_string(position) + "]");
            ++index;
        } else {
            path = packet_field_path(path, part.name);
        }
    }

    return path;
}

std::string packet_field_property(const std::string& field_path, bool exact_integer) {
    return (nlohmann::json::json_pointer{} / (exact_integer ? "exactFields" : "fields") / field_path).to_string();
}

std::string PacketFieldCapability::property_path(std::span<const std::size_t> indices) const {
    return packet_field_property(field_path(indices), exact_integer);
}

std::optional<std::vector<std::size_t>> PacketFieldCapability::indices_for(std::string_view path) const {
    std::vector<std::size_t> indices;

    for (std::size_t index = 0; index < parts.size(); ++index) {
        const auto& part = parts[index];

        if (part.index_count) {
            if (!path.starts_with('[')) {
                return std::nullopt;
            }

            std::size_t value = 0;
            const auto end = path.data() + path.size();
            const auto parsed = std::from_chars(path.data() + 1, end, value);

            if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != ']' || value >= part.index_count) {
                return std::nullopt;
            }

            path.remove_prefix(parsed.ptr + 1 - path.data());
            indices.push_back(value);
        } else {
            const auto separator = index && !part.name.starts_with('[') ? "." : "";
            const auto name = separator + part.name;

            if (!path.starts_with(name)) {
                return std::nullopt;
            }

            path.remove_prefix(name.size());
        }
    }

    return path.empty() ? std::optional(std::move(indices)) : std::nullopt;
}

bool packet_field_has_exact_integer(const PacketFieldEncoding& encoding) {
    return encoding.kind == "i64" || encoding.kind == "u64" || encoding.kind == "varlong" ||
        ((encoding.kind == "packed_i" || encoding.kind == "packed_u") && encoding.bits > 53);
}

PacketFieldCapabilities discover_packet_fields(int32_t identifier, const PacketContext& context) {
    PacketFieldCapabilities result;
    const auto layout = find_packet_decoder_layout(identifier, context);

    if (layout.definition) {
        result.has_layout = true;
        FieldCapabilityLayout reader(result, layout.types, layout.common_types);
        vector<PacketFieldPathPart> path;

        if (layout.custom_payload) {
            if (const auto channel = custom_payload_schema(context)) {
                reader.read_channel(*layout.definition, json::parse(channel->layout), channel->name);
            }
        } else {
            reader.read(*layout.definition, path);
        }
        reader.merge_fields();
    }

    return result;
}

}
