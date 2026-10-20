#include "protocol/ProtocolCoverage.hpp"

#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::errc;
using std::from_chars;
using std::int32_t;
using std::int64_t;
using std::map;
using std::move;
using std::ostream;
using std::set;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::vector;

namespace {

class SchemaAudit {
public:
    SchemaAudit(const json& direction_types, const json& common_types)
        : direction_types(direction_types), common_types(common_types) {}

    void read(const json& definition, size_t depth = 0) {
        ++visited_nodes;
        if (visited_nodes > MAXIMUM_NODES || depth > MAXIMUM_DEPTH) {
            gaps.insert("schema traversal limit");
            return;
        }

        string kind;
        const json* parameters = nullptr;
        if (definition.is_string()) {
            kind = definition.get<string>();
        } else if (definition.is_array() && definition.size() == 2 && definition[0].is_string()) {
            kind = definition[0].get<string>();
            parameters = &definition[1];
        } else {
            gaps.insert("unsupported schema shape");
            return;
        }

        const json* alias = find_alias(kind);
        if (alias && *alias != "native") {
            const bool first_visit = active_types.insert(kind).second;
            if (!first_visit) {
                gaps.insert("recursive type: " + kind);
                return;
            }
            read(*alias, depth + 1);
            active_types.erase(kind);
            return;
        }

        if (kind == "container" && parameters) {
            for (const auto& field : *parameters) {
                read(field.at("type"), depth + 1);
            }
            return;
        }
        if (kind == "mapper" && parameters) {
            read(parameters->at("type"), depth + 1);
            return;
        }
        if (kind == "switch" && parameters) {
            conditions.insert("switch selector requires runtime resolution");
            for (const auto& branch : parameters->at("fields")) {
                read(branch, depth + 1);
            }
            if (parameters->contains("default")) {
                read(parameters->at("default"), depth + 1);
            }
            return;
        }
        if (kind == "option" && parameters) {
            read(*parameters, depth + 1);
            return;
        }
        if ((kind == "registryEntryHolder" || kind == "registryEntryHolderSet") && parameters) {
            conditions.insert("registry holder branch requires runtime resolution");
            if (kind == "registryEntryHolderSet") {
                read(parameters->at("base").at("type"), depth + 1);
            }
            read(parameters->at("otherwise").at("type"), depth + 1);
            return;
        }
        if (kind == "entityMetadataLoop" && parameters) {
            conditions.insert("metadata entries require runtime resolution");
            read(parameters->at("type"), depth + 1);
            return;
        }
        if ((kind == "array" || kind == "buffer" || kind == "pstring") && parameters) {
            read_length(*parameters, depth);
            if (kind == "array") {
                read(parameters->at("type"), depth + 1);
            }
            return;
        }
        if (kind == "bitflags" && parameters) {
            read(parameters->at("type"), depth + 1);
            if (!parameters->at("flags").is_array()) {
                gaps.insert("unsupported flag mapping");
            } else {
                conditions.insert("flag width requires runtime resolution");
            }
            return;
        }
        if (kind == "bitfield" && parameters) {
            read_bitfield(*parameters);
            return;
        }
        if (kind == "restBuffer") {
            gaps.insert("opaque restBuffer content");
            return;
        }

        static const set<string> primitive_types{
            "varint", "varlong", "bool", "UUID", "void", "lpVec3",
            "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64",
            "anonymousNbt", "anonOptionalNbt", "nbt", "optionalNbt"
        };
        if (!primitive_types.contains(kind)) {
            gaps.insert("unsupported type: " + kind);
        }
    }

    set<string> gaps;
    set<string> conditions;

private:
    const json* find_alias(const string& name) const {
        if (direction_types.contains(name)) {
            return &direction_types.at(name);
        }
        if (common_types.contains(name)) {
            return &common_types.at(name);
        }
        return nullptr;
    }

    void read_length(const json& parameters, size_t depth) {
        if (parameters.contains("countType")) {
            read(parameters.at("countType"), depth + 1);
            return;
        }
        if (!parameters.contains("count") || !parameters.at("count").is_number_integer()) {
            gaps.insert("dependent or unsupported length");
            return;
        }
        if (parameters.at("count").get<int64_t>() < 0) {
            gaps.insert("dependent or unsupported length");
        }
    }

    void read_bitfield(const json& parameters) {
        size_t total_width = 0;
        for (const auto& part : parameters) {
            const size_t bits = part.at("size").get<size_t>();
            if (bits == 0 || bits > 64) {
                gaps.insert("unsupported packed bitfield width");
            }
            total_width += bits;
        }
        if (total_width == 0 || total_width > 64 || total_width % 8 != 0) {
            gaps.insert("unsupported packed bitfield width");
        }
    }

    static constexpr size_t MAXIMUM_NODES = 10'000;
    static constexpr size_t MAXIMUM_DEPTH = 32;

    const json& direction_types;
    const json& common_types;
    set<string> active_types;
    size_t visited_nodes = 0;
};

constexpr string_view HELP = "Usage: m1tmc protocol-coverage [--protocol number] [--direction c2s|s2c|both] [--status supported|conditional|gaps|missing|all] [--name substring]\n"
    "m1tmc protocol-coverage --list-protocols\nStatic audit of a bundled Play schema; no connection or capture required.\n";

}

string_view schema_coverage_name(SchemaCoverage status) {
    switch (status) {
        case SchemaCoverage::Supported:
            return "supported";
        case SchemaCoverage::Conditional:
            return "conditional";
        case SchemaCoverage::Gaps:
            return "gaps";
        default:
            return "missing";
    }
}

vector<PacketSchemaCoverage> audit_play_schema(int32_t protocol_version) {
    vector<PacketSchemaCoverage> result;
    const auto schema = get_play_packet_schema(protocol_version);
    if (!schema) {
        return result;
    }

    for (PacketDirection direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const bool to_server = direction == PacketDirection::ClientToServer;
        const char* direction_key = to_server ? "toServer" : "toClient";
        const auto names = get_play_packet_names({protocol_version, ProtocolState::Play, direction});
        const auto& packets = schema->at("packets").at(direction_key);

        for (size_t identifier = 0; identifier < names.size(); ++identifier) {
            if (names[identifier].empty()) {
                continue;
            }
            PacketSchemaCoverage item;
            item.direction = direction;
            item.identifier = static_cast<int32_t>(identifier);
            item.name = names[identifier];
            item.status = SchemaCoverage::Missing;

            if (!packets.contains(item.name)) {
                item.reasons.push_back("no packet schema");
            } else {
                SchemaAudit audit(schema->at("directions").at(direction_key), schema->at("types"));
                audit.read(packets.at(item.name));

                if (!audit.gaps.empty()) {
                    item.status = SchemaCoverage::Gaps;
                } else if (!audit.conditions.empty()) {
                    item.status = SchemaCoverage::Conditional;
                } else {
                    item.status = SchemaCoverage::Supported;
                }
                item.reasons.assign(audit.gaps.begin(), audit.gaps.end());
                item.reasons.insert(item.reasons.end(), audit.conditions.begin(), audit.conditions.end());
            }
            result.push_back(move(item));
        }
    }
    return result;
}

int run_protocol_coverage(span<const string_view> arguments, ostream& output, ostream& errors) {
    string_view direction = "both";
    string_view status = "all";
    string_view name;
    int32_t protocol_version = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

    if (arguments.size() == 1 && arguments[0] == "--help") {
        output << HELP;
        return 0;
    }
    if (arguments.size() == 1 && arguments[0] == "--list-protocols") {
        for (const auto& protocol : supported_protocols()) {
            output << protocol.version << " | Minecraft " << protocol.releases << '\n';
        }
        return 0;
    }

    for (size_t index = 0; index < arguments.size(); index += 2) {
        if (index + 1 == arguments.size()) {
            errors << "Missing coverage option value.\n" << HELP;
            return 1;
        }

        const string_view option = arguments[index];
        const string_view value = arguments[index + 1];
        if (option == "--protocol") {
            const auto parsed = from_chars(value.data(), value.data() + value.size(), protocol_version);
            if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size() || !get_protocol_definition(protocol_version)) {
                errors << "No bundled Play schema for this protocol. Use --list-protocols.\n";
                return 1;
            }
        } else if (option == "--direction" && (value == "c2s" || value == "s2c" || value == "both")) {
            direction = value;
        } else if (option == "--status" && (value == "supported" || value == "conditional" || value == "gaps" || value == "missing" || value == "all")) {
            status = value;
        } else if (option == "--name") {
            name = value;
        } else {
            errors << "Unknown coverage option or invalid value.\n" << HELP;
            return 1;
        }
    }

    output << "Protocol " << protocol_version << " | Play schema coverage | static audit\n"
           << "supported: no identified schema blockers; conditional: runtime selector/flag checks needed.\n"
           << "gaps: reachable unsupported/opaque data or an audit limit; missing: no schema.\n"
           << "These are capabilities, not observed decode results or semantic validation. Recursion/traversal gaps require runtime verification. An optional gap may not occur in every packet.\n"
           << "Runtime limits still apply: 64 KiB payload, 128 array/NBT collection entries, 512 nodes, depth 32. Invalid bytes can be malformed in any category.\n";

    array<size_t, 4> counts{};
    map<string, size_t> reasons;
    for (const PacketSchemaCoverage& item : audit_play_schema(protocol_version)) {
        const string_view label = item.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        if (direction != "both" && direction != label) {
            continue;
        }
        if (status != "all" && status != schema_coverage_name(item.status)) {
            continue;
        }
        if (!item.name.contains(name)) {
            continue;
        }

        ++counts[static_cast<size_t>(item.status)];
        output << label << " 0x" << std::hex << item.identifier << std::dec << ' ' << item.name
               << " | " << schema_coverage_name(item.status) << '\n';
        for (const string& reason : item.reasons) {
            output << "  " << reason << '\n';
            ++reasons[reason];
        }
    }

    output << "Matching packets:";
    for (SchemaCoverage value : {SchemaCoverage::Supported, SchemaCoverage::Conditional, SchemaCoverage::Gaps, SchemaCoverage::Missing}) {
        output << ' ' << schema_coverage_name(value) << '=' << counts[static_cast<size_t>(value)];
    }
    output << "\nReasons (affected matching packet types, not occurrences):\n";
    for (const auto& [reason, count] : reasons) {
        output << count << " | " << reason << '\n';
    }
    return 0;
}

}
