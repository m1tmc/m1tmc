// SPDX-License-Identifier: MPL-2.0

#include "protocol/ProtocolCoverage.hpp"
#include "protocol/PacketDecoderLayout.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::int64_t;
using std::set;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

using namespace packet_decoder_layout;

class SchemaAudit {
public:
    set<string> gaps;
    set<string> conditions;

    SchemaAudit(const json& direction_types, const json& common_types) : direction_types(direction_types), common_types(common_types) {}

    void read(const json& definition, size_t depth = 0) {
        ++visited_nodes;
        if (visited_nodes > MAXIMUM_NODES) {
            gaps.insert("schema traversal limit");
            return;
        }
        if (depth > MAXIMUM_DEPTH) {
            gaps.insert("branch exceeds the default inspection depth");
            return;
        }

        const auto [name, parameters] = decoder_type(definition);
        if (!name) {
            gaps.insert("unsupported schema shape");
            return;
        }

        const auto& kind = *name;
        const auto* alias = decoder_alias(kind, direction_types, common_types);

        if (alias && *alias != "native") {
            if (const auto active = active_types.find(kind); active != active_types.end()) {
                if (active->second == branches) {
                    gaps.insert("unconditional recursive type: " + kind);
                } else {
                    conditions.insert("recursive branch subject to runtime limits");
                }
                return;
            }

            if (!parameters && completed_types.contains({kind, depth})) {
                return;
            }

            active_types.emplace(kind, branches);
            if (parameters) {
                auto expanded = *alias;
                substitute_parameters(expanded, *parameters);
                read(expanded, depth + 1);
            } else {
                read(*alias, depth + 1);
                completed_types.emplace(kind, depth);
            }
            active_types.erase(kind);

            return;
        }

        if (kind == "container" && parameters) {
            auto parent = std::exchange(counts, {});
            for (const auto& field : *parameters) {
                read(field.at("type"), depth + 1);
                const auto type = decoder_type(field.at("type"));
                if (type.name && (*type.name == "count" || integer_type(*type.name))) {
                    counts.insert(field.value("name", string{}));
                }
            }
            counts = std::move(parent);

            return;
        }

        if (kind == "mapper" && parameters) {
            read(parameters->at("type"), depth + 1);
            return;
        }

        if (kind == "switch" && parameters) {
            conditions.insert("switch selector requires runtime resolution");

            ++branches;
            for (const auto& branch : parameters->at("fields")) {
                read(branch, depth + 1);
            }

            if (parameters->contains("default")) {
                read(parameters->at("default"), depth + 1);
            }
            --branches;

            return;
        }

        if (kind == "option" && parameters) {
            ++branches;
            read(*parameters, depth + 1);
            --branches;
            return;
        }

        if ((kind == "registryEntryHolder" || kind == "registryEntryHolderSet") && parameters) {
            conditions.insert("registry holder branch requires runtime resolution");

            ++branches;
            if (kind == "registryEntryHolderSet") {
                read(parameters->at("base").at("type"), depth + 1);
            }

            read(parameters->at("otherwise").at("type"), depth + 1);
            --branches;

            return;
        }

        if ((kind == "entityMetadataLoop" || kind == "topBitSetTerminatedArray") && parameters) {
            conditions.insert(kind == "entityMetadataLoop" ? "metadata entries require runtime resolution" : "equipment continuation bit controls the list");
            ++branches;
            read(parameters->at("type"), depth + 1);
            --branches;
            return;
        }

        if (kind == "count" && parameters) {
            read(parameters->at("type"), depth + 1);
            return;
        }

        if (kind == "bulkChunkData") {
            conditions.insert("column sizes depend on section masks and skylight");
            return;
        }

        if ((kind == "array" || kind == "buffer" || kind == "pstring") && parameters) {
            read_length(*parameters, depth);

            if (kind == "array") {
                ++branches;
                read(parameters->at("type"), depth + 1);
                --branches;
            }

            return;
        }

        if (kind == "bitflags" && parameters) {
            read(parameters->at("type"), depth + 1);

            const auto& flags = parameters->at("flags");
            const auto width = fixed_field_width(parameters->at("type").get<string>());
            if (!flags.is_array() || flags.size() > width * 8) {
                gaps.insert("unsupported flag mapping");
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

        static const set<string> other_types{
            "void",
            "lpVec3",
            "entityDelta",
            "compressedNbt",
            "anonymousNbt",
            "anonOptionalNbt",
            "nbt",
            "optionalNbt"
        };

        if (!has_scalar_encoding(kind) && !other_types.contains(kind)) {
            gaps.insert("unsupported type: " + kind);
        }
    }

private:
    static constexpr size_t MAXIMUM_NODES = 10'000;
    static constexpr size_t MAXIMUM_DEPTH = StructuredDecodeLimits{}.depth;

    static bool integer_type(string_view kind) {
        return kind == "varint" || kind == "varlong" ||
            (fixed_field_width(kind) != 0 && (kind.starts_with('i') || kind.starts_with('u')));
    }

    void read_length(const json& parameters, size_t depth) {
        if (parameters.contains("countType")) {
            read(parameters.at("countType"), depth + 1);
            return;
        }

        if (parameters.contains("count") && parameters.at("count").is_string()) {
            const auto name = parameters.at("count").get<string>();
            if (counts.contains(name)) {
                conditions.insert("length references a preceding integer");
            } else {
                gaps.insert("unresolved dependent length: " + name);
            }
            return;
        }

        if (!parameters.contains("count") || !parameters.at("count").is_number_integer() || parameters.at("count").get<int64_t>() < 0) {
            gaps.insert("unsupported length");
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

    const json& direction_types;
    const json& common_types;
    std::map<string, size_t> active_types;
    set<std::pair<string, size_t>> completed_types;
    set<string> counts;
    size_t branches = 0;
    size_t visited_nodes = 0;
};

}

vector<PacketSchemaCoverage> audit_play_schema(int32_t protocol_version) {
    vector<PacketSchemaCoverage> result;
    const auto schema = packet_decoder_layout::play_schema(protocol_version);

    if (!schema) {
        return result;
    }

    for (PacketDirection direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const char* direction_key = direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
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

                if (item.name == "custom_payload") {
                    audit.gaps.erase("opaque restBuffer content");
                    audit.gaps.insert("unregistered custom payload channels are opaque");
                }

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

            result.push_back(std::move(item));
        }
    }

    return result;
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

}
