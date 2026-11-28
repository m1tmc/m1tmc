// SPDX-License-Identifier: MPL-2.0

#include "protocol/ProtocolCoverage.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <ostream>

namespace m1tmc {

using std::array;
using std::errc;
using std::from_chars;
using std::int32_t;
using std::map;
using std::ostream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;

namespace {

constexpr string_view HELP =
    "Usage: m1tmc protocol-coverage [--protocol number] [--direction c2s|s2c|both] [--status supported|conditional|gaps|missing|all] [--name substring]\n"
    "m1tmc protocol-coverage --list-protocols\nStatic audit of a bundled Play schema; no connection or capture required.\n";

}

int run_protocol_coverage(span<const string_view> arguments, ostream& output, ostream& errors) {
    string_view direction = "both";
    string_view status = "all";
    string_view name;
    int32_t protocol_version = default_protocol_version();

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

            if (
                parsed.ec != errc{} ||
                parsed.ptr != value.data() + value.size() ||
                !get_protocol_definition(protocol_version)
            ) {
                errors << "No bundled Play schema for this protocol. Use --list-protocols.\n";
                return 1;
            }
        } else if (option == "--direction" && (value == "c2s" || value == "s2c" || value == "both")) {
            direction = value;
        } else if (
            option == "--status" &&
            (value == "supported" ||
                value == "conditional" ||
                value == "gaps" ||
                value == "missing" ||
                value == "all")
        ) {
            status = value;
        } else if (option == "--name") {
            name = value;
        } else {
            errors << "Unknown coverage option or invalid value.\n" << HELP;
            return 1;
        }
    }

    output
        << "Protocol " << protocol_version << " | Play schema coverage | static audit\n"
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
        output << label << " 0x" << std::hex << item.identifier << std::dec << ' ' << item.name << " | " << schema_coverage_name(item.status) << '\n';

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
