// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketFieldCapabilities.hpp"

#include "control/ExperimentValue.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <map>

namespace m1tmc {

namespace {

using std::string;
using std::vector;

void add_observed_fields(PacketFieldCapabilities& result, const MinecraftPacket& sample, const PacketContext& context) {
    const auto decoded = decode_packet_structure(sample, context);

    switch (decoded.status) {
        case StructuredDecodeStatus::Complete:
            result.observation_status = "complete";
            break;
        case StructuredDecodeStatus::Partial:
            result.observation_status = "partial";
            return;
        case StructuredDecodeStatus::Malformed:
            result.observation_status = "malformed";
            return;
        default:
            result.observation_status = "unknown";
            return;
    }

    result.has_layout = true;
    std::map<string, std::size_t> counts;
    const auto visit = [&](const auto& self, const vector<PacketField>& fields, const string& prefix, auto&& item) -> void {
        for (const auto& field : fields) {
            const auto path = packet_field_path(prefix, field.name);
            item(field, path);
            self(self, field.children, path, item);
        }
    };
    visit(visit, decoded.fields, {}, [&](const PacketField&, const string& path) {
        ++counts[path];
    });

    vector<PacketFieldPathPart> parts;
    const auto collect = [&](const auto& self, const vector<PacketField>& fields, const string& prefix) -> void {
        for (const auto& field : fields) {
            const auto path = packet_field_path(prefix, field.name);
            parts.push_back({field.name});

            if (counts[path] == 1) {
                const auto add = [&](const string& type, bool exact) {
                    const auto prior = std::ranges::find_if(result.fields, [&](const PacketFieldCapability& capability) {
                        return capability.type == type && capability.exact_integer == exact && capability.field_path() == path;
                    });

                    if (prior != result.fields.end()) {
                        prior->observed = true;
                    } else {
                        const auto readable = field.read_encoding ? field.read_encoding : field.encoding;
                        const auto bytes = type == "bytes" && readable ? std::optional(readable->length) : std::nullopt;
                        auto editing = field.encoding;

                        if (editing && packet_field_value_type(*editing).empty()) {
                            editing.reset();
                        }

                        if (editing) {
                            editing->offset = 0;
                        }

                        result.fields.push_back({parts, type, field.type, true, true, bytes, exact, exact ? std::nullopt : editing, {}});
                    }
                };

                if (const auto value = experiment_packet_field_value(sample, field)) {
                    const auto type = experiment_input_type(*value);

                    if (!type.empty()) {
                        add(type, false);
                    }
                }

                if (packet_exact_integer_text(field)) {
                    add("string", true);
                }
            }

            self(self, field.children, path);
            parts.pop_back();
        }
    };
    collect(collect, decoded.fields, {});
}

}

PacketFieldCapabilities discover_packet_fields(std::int32_t identifier, const PacketContext& context, const MinecraftPacket& sample) {
    auto result = discover_packet_fields(identifier, context);

    if (sample.identifier == identifier) {
        add_observed_fields(result, sample, context);
    }

    return result;
}

}
