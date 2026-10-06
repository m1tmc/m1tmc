#include "protocol/ProtocolCoverage.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"
#include "PlayPacketSchemaData.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <map>
#include <set>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::set;
using std::size_t;
using std::move;
using std::span;
using std::string;
using std::string_view;
using std::vector;

namespace {

class Audit {
public:
    Audit(const json& types, const json& common) : types(types), common(common) {}

    void read(const json& definition, size_t depth = 0) {
        if (++nodes > 10000 || depth > 32) { gaps.insert("schema traversal limit"); return; }
        string kind;
        const json* parameters = nullptr;
        if (definition.is_string()) kind = definition.get<string>();
        else if (definition.is_array() && definition.size() == 2 && definition[0].is_string()) { kind = definition[0].get<string>(); parameters = &definition[1]; }
        else { gaps.insert("unsupported schema shape"); return; }
        if (!parameters) {
            const json* alias = types.contains(kind) ? &types.at(kind) : common.contains(kind) ? &common.at(kind) : nullptr;
            if (alias && *alias != "native") {
                if (!active.insert(kind).second) { gaps.insert("recursive type: " + kind); return; }
                read(*alias, depth + 1);
                active.erase(kind);
                return;
            }
        }
        if (kind == "container" && parameters) {
            for (const auto& child : *parameters) read(child.at("type"), depth + 1);
        } else if (kind == "mapper" && parameters) read(parameters->at("type"), depth + 1);
        else if (kind == "switch" && parameters) {
            conditions.insert("switch selector requires runtime resolution");
            for (const auto& branch : parameters->at("fields")) read(branch, depth + 1);
            if (parameters->contains("default")) read(parameters->at("default"), depth + 1);
        } else if (kind == "option" && parameters) read(*parameters, depth + 1);
        else if ((kind == "array" || kind == "buffer" || kind == "pstring") && parameters) {
            if (parameters->contains("countType")) read(parameters->at("countType"), depth + 1);
            else if (!parameters->contains("count") || !parameters->at("count").is_number_integer() || parameters->at("count").get<std::int64_t>() < 0) gaps.insert("dependent or unsupported length");
            if (kind == "array") read(parameters->at("type"), depth + 1);
        } else if (kind == "bitflags" && parameters) {
            read(parameters->at("type"), depth + 1);
            if (!parameters->at("flags").is_array()) gaps.insert("unsupported flag mapping");
            else conditions.insert("flag width requires runtime resolution");
        } else if (kind == "bitfield" && parameters) {
            size_t width = 0;
            for (const auto& part : *parameters) {
                const auto bits = part.at("size").get<size_t>();
                if (!bits || bits > 64) gaps.insert("unsupported packed bitfield width");
                width += bits;
            }
            if (!width || width > 64 || width % 8) gaps.insert("unsupported packed bitfield width");
        } else if (kind == "restBuffer") gaps.insert("opaque restBuffer content");
        else {
            static const set<string> primitives{"varint", "varlong", "bool", "UUID", "void", "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "anonymousNbt", "anonOptionalNbt"};
            if (!primitives.contains(kind)) gaps.insert("unsupported type: " + kind);
        }
    }

    set<string> gaps;
    set<string> conditions;

private:
    const json& types;
    const json& common;
    set<string> active;
    size_t nodes = 0;
};

constexpr string_view HELP = "Usage: m1tmc protocol-coverage [--direction c2s|s2c|both] [--status supported|conditional|gaps|missing|all] [--name substring]\n"
    "Static audit of the bundled protocol 772 Play schemas; no connection or capture required.\n";

}

string_view schema_coverage_name(SchemaCoverage status) {
    switch (status) {
        case SchemaCoverage::Supported: return "supported";
        case SchemaCoverage::Conditional: return "conditional";
        case SchemaCoverage::Gaps: return "gaps";
        default: return "missing";
    }
}

vector<PacketSchemaCoverage> audit_play_schema() {
    static const json schema = json::parse(PLAY_PACKET_SCHEMA);
    vector<PacketSchemaCoverage> result;
    for (auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const auto key = direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
        const auto names = direction == PacketDirection::ClientToServer ? span<const string_view>(v772::SERVERBOUND_PLAY_PACKET_NAMES) : span<const string_view>(v772::CLIENTBOUND_PLAY_PACKET_NAMES);
        const auto& packets = schema.at("packets").at(key);
        for (size_t id = 0; id < names.size(); ++id) {
            PacketSchemaCoverage item{direction, static_cast<std::int32_t>(id), string(names[id]), SchemaCoverage::Missing, {}};
            if (!packets.contains(item.name)) item.reasons.push_back("no packet schema");
            else {
                Audit audit(schema.at("directions").at(key), schema.at("types"));
                audit.read(packets.at(item.name));
                item.status = !audit.gaps.empty() ? SchemaCoverage::Gaps : !audit.conditions.empty() ? SchemaCoverage::Conditional : SchemaCoverage::Supported;
                item.reasons.assign(audit.gaps.begin(), audit.gaps.end());
                item.reasons.insert(item.reasons.end(), audit.conditions.begin(), audit.conditions.end());
            }
            result.push_back(move(item));
        }
    }
    return result;
}

int run_protocol_coverage(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    string_view direction = "both", status = "all", name;
    if (arguments.size() == 1 && arguments[0] == "--help") { output << HELP; return 0; }
    for (size_t index = 0; index < arguments.size(); index += 2) {
        if (index + 1 == arguments.size()) { errors << "Missing coverage option value.\n" << HELP; return 1; }
        const auto option = arguments[index], value = arguments[index + 1];
        if (option == "--direction" && (value == "c2s" || value == "s2c" || value == "both")) direction = value;
        else if (option == "--status" && (value == "supported" || value == "conditional" || value == "gaps" || value == "missing" || value == "all")) status = value;
        else if (option == "--name") name = value;
        else { errors << "Unknown coverage option or invalid value.\n" << HELP; return 1; }
    }
    output << "Protocol 772 | Play schema coverage | static audit\n"
           << "supported: no identified schema blockers; conditional: runtime selector/flag checks needed.\n"
           << "gaps: reachable unsupported/opaque data or an audit limit; missing: no schema.\n"
           << "These are capabilities, not observed decode results or semantic validation. Recursion/traversal gaps require runtime verification. An optional gap may not occur in every packet.\n"
           << "Runtime limits still apply: 64 KiB payload, 128 array/NBT collection entries, 512 nodes, depth 32. Invalid bytes can be malformed in any category.\n";
    std::array<size_t, 4> counts{};
    std::map<string, size_t> reasons;
    for (const auto& item : audit_play_schema()) {
        const auto label = item.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        if ((direction != "both" && direction != label) || (status != "all" && status != schema_coverage_name(item.status)) || !item.name.contains(name)) continue;
        ++counts[static_cast<size_t>(item.status)];
        output << label << " 0x" << std::hex << item.identifier << std::dec << ' ' << item.name << " | " << schema_coverage_name(item.status) << '\n';
        for (const auto& reason : item.reasons) { output << "  " << reason << '\n'; ++reasons[reason]; }
    }
    output << "Matching packets:";
    for (auto value : {SchemaCoverage::Supported, SchemaCoverage::Conditional, SchemaCoverage::Gaps, SchemaCoverage::Missing}) output << ' ' << schema_coverage_name(value) << '=' << counts[static_cast<size_t>(value)];
    output << "\nReasons (affected matching packet types, not occurrences):\n";
    for (const auto& [reason, count] : reasons) output << count << " | " << reason << '\n';
    return 0;
}

}
