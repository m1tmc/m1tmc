// SPDX-License-Identifier: MPL-2.0

#include "control/FingerprintInspection.hpp"

#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"
#include "ui/localization/Localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace m1tmc {

using nlohmann::json;
using std::hex;
using std::min;
using std::ostringstream;
using std::setfill;
using std::setw;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::vector;

namespace {

constexpr size_t MAXIMUM_JSON_DISPLAY_DEPTH = 32;
constexpr size_t MAXIMUM_JSON_DISPLAY_CHARACTERS = 32 * 1024;
constexpr size_t MAXIMUM_INSPECTED_EVIDENCE_BYTES = 128 * 1024;
constexpr size_t MAXIMUM_DISPLAYED_COMMAND_ENTRIES = 64;
constexpr size_t MAXIMUM_CHANNEL_CHARACTERS = 512;
constexpr size_t MAXIMUM_CHANNEL_DISPLAY_CHARACTERS = 4096;
constexpr size_t MAXIMUM_DISPLAYED_PAYLOAD_BYTES = 256;

string_view state_name(ProtocolState state) {
    if (state == ProtocolState::Status) {
        return "status";
    }
    if (state == ProtocolState::Configuration) {
        return "configuration";
    }

    return "play";
}

void describe_source(ostringstream& output, string_view label, const FingerprintSource& source) {
    output << community_messages().text(label, {
        {"session", std::to_string(source.session)},
        {"state", state_name(source.context.state)},
        {"direction", source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
        {"protocol", std::to_string(source.context.protocol_version)},
        {"id", std::format("{:x}", source.packet_id)},
        {"timestamp", std::to_string(source.timestamp_unix_us)}
    });

    if (source.play_sequence) {
        output << " play-sequence=" << *source.play_sequence;
    }

    output << '\n';
}

bool bounded_document(string_view text) {
    size_t depth = 0;
    bool quoted = false;
    bool escaped = false;

    for (const char value : text) {
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (value == '\\') {
                escaped = true;
            } else if (value == '"') {
                quoted = false;
            }
        } else if (value == '"') {
            quoted = true;
        } else if (value == '{' || value == '[') {
            if (++depth > MAXIMUM_JSON_DISPLAY_DEPTH) {
                return false;
            }
        } else if ((value == '}' || value == ']') && depth) {
            --depth;
        }
    }

    return true;
}

string escaped_value(string_view text) {
    return json(text).dump(-1, ' ', true, json::error_handler_t::replace);
}

bool valid_text(string_view text) {
    try {
        static_cast<void>(json(text).dump());
        return true;
    } catch (const json::exception&) {
        return false;
    }
}

void describe_document(ostringstream& output, string_view text) {
    if (text.size() > MAXIMUM_JSON_DISPLAY_CHARACTERS) {
        output << community_messages().text("cli.fingerprint.packet.json_limit");
        return;
    }

    const auto document = bounded_document(text) ? json::parse(text, nullptr, false) : json(json::value_t::discarded);
    const auto formatted = document.is_discarded() ? escaped_value(text) : document.dump(2, ' ', true, json::error_handler_t::replace);
    output << formatted.substr(0, MAXIMUM_JSON_DISPLAY_CHARACTERS) << '\n';

    if (formatted.size() > MAXIMUM_JSON_DISPLAY_CHARACTERS) {
        output << community_messages().text("cli.fingerprint.packet.formatted_json_limit");
    }
}

void describe_status_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    PacketReader reader(evidence.sample.payload);
    const auto document = reader.read_string(MAXIMUM_INSPECTED_EVIDENCE_BYTES);

    output << community_messages().text("cli.packet.name", {{"name", "status_response"}});
    if (document && !reader.has_remaining_data()) {
        output << community_messages().text("cli.fingerprint.packet.status_json");
        describe_document(output, *document);
    } else {
        output << community_messages().text("cli.fingerprint.packet.status_malformed");
    }
}

void describe_command_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    const bool tree = is_play_packet(evidence.sample.identifier, "declare_commands", evidence.first.context);
    output << community_messages().text("cli.packet.name", {{"name", tree ? "declare_commands" : "tab_complete"}});

    const auto decoded = decode_command_evidence(evidence.sample, evidence.first.context);

    if (decoded.status != CommandEvidenceStatus::Complete) {
        output << community_messages().text("cli.fingerprint.packet.command_unavailable", {{"message", escaped_value(decoded.message)}});
        return;
    }

    if (tree) {
        output << community_messages().text("cli.fingerprint.packet.command_nodes", {
            {"nodes", std::to_string(decoded.nodes)},
            {"root_index", std::to_string(decoded.root_index)},
            {"roots", std::to_string(decoded.roots.size())}
        });
        output << community_messages().text("cli.fingerprint.packet.command_limits");

        for (size_t index = 0; index < min(decoded.roots.size(), MAXIMUM_DISPLAYED_COMMAND_ENTRIES); ++index) {
            output << "  /" << escaped_value(decoded.roots[index]) << '\n';
        }

        if (decoded.roots.size() > MAXIMUM_DISPLAYED_COMMAND_ENTRIES) {
            output << community_messages().text("cli.fingerprint.packet.roots_limit");
        }

        return;
    }

    if (decoded.transaction_id) {
        output << community_messages().text("cli.fingerprint.packet.transaction", {
            {"transaction_id", std::to_string(*decoded.transaction_id)},
            {"start", std::to_string(decoded.start)},
            {"length", std::to_string(decoded.length)}
        });
    } else {
        output << community_messages().text("cli.fingerprint.packet.legacy_completion");
    }

    if (evidence.request) {
        output << community_messages().text("cli.fingerprint.packet.completion_ranges");
    } else {
        output << community_messages().text("cli.fingerprint.packet.completion_context");
    }

    for (size_t index = 0; index < min(decoded.suggestions.size(), MAXIMUM_DISPLAYED_COMMAND_ENTRIES); ++index) {
        output << "  " << escaped_value(decoded.suggestions[index]) << '\n';
    }

    if (decoded.suggestions.size() > MAXIMUM_DISPLAYED_COMMAND_ENTRIES) {
        output << community_messages().text("cli.fingerprint.packet.suggestions_limit");
    }
}

void describe_gameplay_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    output << community_messages().text("cli.packet.name", {{"name", evidence.signal == FingerprintSignal::SystemMessage ? "system_chat" : "open_window"}});

    const auto value = fingerprint_gameplay_value(evidence.sample, evidence.first.context, evidence.signal);

    if (value) {
        output << community_messages().text("cli.fingerprint.packet.component_text", {{"value", escaped_value(*value)}});
    }

    output << community_messages().text("cli.fingerprint.packet.literal_limits");
    output << describe_packet_structure(decode_packet_structure(evidence.sample, evidence.first.context), evidence.sample.payload.size());
}

void describe_custom_payload(ostringstream& output, const FingerprintEvidence& evidence) {
    const auto& payload = evidence.sample.payload;
    PacketReader reader(payload);
    const auto channel = reader.read_string(MAXIMUM_CHANNEL_CHARACTERS);

    output << community_messages().text("cli.packet.name", {{"name", "custom_payload"}});
    if (!channel) {
        output << community_messages().text("cli.fingerprint.packet.channel_malformed");
        return;
    }

    const auto length = decode_varint(payload);
    const size_t offset = (**length).encoded_byte_count + channel->size();
    output << community_messages().text("cli.fingerprint.packet.channel", {
        {"channel", escaped_value(*channel)},
        {"bytes", std::to_string(payload.size() - offset)}
    });

    if (*channel == "minecraft:brand") {
        const auto brand = reader.read_string(MAXIMUM_CHANNEL_CHARACTERS);

        if (brand && !reader.has_remaining_data() && valid_text(*brand)) {
            output << community_messages().text("cli.fingerprint.packet.brand", {{"brand", escaped_value(*brand)}});
        } else {
            output << community_messages().text("cli.fingerprint.packet.brand_malformed");
        }
    } else if (*channel == "minecraft:register") {
        const string registered(reinterpret_cast<const char*>(payload.data() + offset), payload.size() - offset);
        output << community_messages().text("cli.fingerprint.packet.nul_separated_channel_data", {{"channels", escaped_value(registered).substr(0, MAXIMUM_CHANNEL_DISPLAY_CHARACTERS)}});
        if (registered.size() > MAXIMUM_CHANNEL_CHARACTERS) {
            output << community_messages().text("cli.fingerprint.packet.registration_limits");
        }
    } else {
        output << community_messages().text("cli.fingerprint.packet.opaque");
    }
}

void describe_request(ostringstream& output, const FingerprintEvidence& evidence) {
    if (!evidence.request) {
        return;
    }

    const auto context = completion_context(evidence);

    if (!context) {
        output << community_messages().text("cli.fingerprint.packet.request_invalid");
        return;
    }

    describe_source(output, "cli.fingerprint.packet.source_request", evidence.request->source);
    output << community_messages().text("cli.fingerprint.packet.input", {
        {"input", escaped_value(context->input)},
        {"target", completion_target_name(context->target)}
    });
    output << community_messages().text("cli.fingerprint.packet.request_payload", {{"bytes", std::to_string(evidence.request->sample.payload.size())}});
}

void describe_payload_hex(ostringstream& output, const vector<std::byte>& payload) {
    ostringstream bytes;

    for (size_t index = 0; index < min(payload.size(), MAXIMUM_DISPLAYED_PAYLOAD_BYTES); ++index) {
        bytes << hex << setfill('0') << setw(2) << to_integer<unsigned int>(payload[index]);
    }

    if (payload.empty()) {
        bytes << '-';
    }

    if (payload.size() > MAXIMUM_DISPLAYED_PAYLOAD_BYTES) {
        output << community_messages().text("cli.fingerprint.packet.hex_limited", {{"bytes", bytes.str()}});
    } else {
        output << community_messages().text("cli.fingerprint.packet.hex", {{"bytes", bytes.str()}});
    }
}

}

string describe_fingerprint_report(const FingerprintReport& report) {
    if (!report.enabled) {
        return community_messages().text("cli.fingerprint.disabled");
    }

    ostringstream output;
    output << community_messages().text("cli.fingerprint.intro");
    if (!report.signature_catalog.empty()) {
        output << community_messages().text("cli.fingerprint.catalog", {{"signature_catalog", report.signature_catalog}});
    }

    output << community_messages().text("cli.fingerprint.findings", {{"evidence", std::to_string(report.analyzed_evidence)}}, report.findings.size());
    output << community_messages().text("cli.fingerprint.collector", {
        {"relevant_packets", std::to_string(report.stats.relevant_packets)},
        {"malformed_packets", std::to_string(report.stats.malformed_packets)},
        {"skipped_packets", std::to_string(report.stats.skipped_packets)},
        {"evicted_evidence", std::to_string(report.stats.evicted_evidence)},
        {"rejected_signals", std::to_string(report.stats.rejected_signals)}
    });
    output << community_messages().text("cli.fingerprint.autocomplete", {
        {"requests_observed", std::to_string(report.stats.requests_observed)},
        {"requests_evicted", std::to_string(report.stats.requests_evicted)},
        {"responses_unmatched", std::to_string(report.stats.responses_unmatched)}
    });

    if (report.omitted_evidence ||
        report.omitted_findings ||
        report.stats.malformed_packets ||
        report.stats.skipped_packets ||
        report.stats.evicted_evidence ||
        report.stats.rejected_signals) {
        output << community_messages().text("cli.fingerprint.partial", {
            {"omitted_evidence", std::to_string(report.omitted_evidence)},
            {"omitted_findings", std::to_string(report.omitted_findings)}
        });
    }

    for (const auto& finding : report.findings) {
        output << "session=" << finding.session << ' ' << fingerprint_finding_kind_name(finding.kind) << ' ' << finding.key << '='
               << json(finding.value).dump();

        if (finding.confidence) {
            output << " confidence=" << fingerprint_confidence_name(*finding.confidence);
        }

        output << " evidence=";

        for (size_t index = 0; index < finding.evidence_ids.size(); ++index) {
            output << (index ? "," : "") << finding.evidence_ids[index];
        }

        output << '\n' << "  " << finding.reason << '\n';

        for (const auto& match : finding.signature_matches) {
            string evidence_ids;

            for (size_t index = 0; index < match.evidence_ids.size(); ++index) {
                if (index) {
                    evidence_ids += ',';
                }

                evidence_ids += std::to_string(match.evidence_ids[index]);
            }

            output << community_messages().text("cli.fingerprint.signature_details", {
                {"signature", match.signature},
                {"signal", match.signal},
                {"value", escaped_value(match.value)},
                {"evidence", evidence_ids},
                {"source", match.source}
            });
        }
    }

    if (report.findings.empty()) {
        output << community_messages().text("cli.fingerprint.empty");
    }

    output << community_messages().text("cli.fingerprint.evidence_hint");

    return output.str();
}

string describe_fingerprint_packet(const FingerprintEvidence& evidence) {
    ostringstream output;
    output << community_messages().text("cli.fingerprint.packet.evidence", {
        {"id", std::to_string(evidence.id)},
        {"session", std::to_string(evidence.first.session)}
    });
    output << fingerprint_signal_name(evidence.signal) << '=' << escaped_value(evidence.value) << " | observations=" << evidence.observations << '\n';

    describe_source(output, "cli.fingerprint.packet.source_first", evidence.first);
    if (evidence.observations > 1) {
        describe_source(output, "cli.fingerprint.packet.source_last", evidence.last);
    }

    describe_request(output, evidence);
    output << community_messages().text("cli.fingerprint.packet.sample");

    const auto& payload = evidence.sample.payload;
    output << community_messages().text("cli.fingerprint.packet.payload", {
        {"bytes", std::to_string(payload.size())},
        {"id", std::format("{:x}", evidence.sample.identifier)}
    });

    if (payload.size() > MAXIMUM_INSPECTED_EVIDENCE_BYTES) {
        return output.str() + community_messages().text("cli.fingerprint.limit");
    }

    const auto state = evidence.first.context.state;
    const bool commands =
        is_play_packet(evidence.sample.identifier, "declare_commands", evidence.first.context) ||
        is_play_packet(evidence.sample.identifier, "tab_complete", evidence.first.context);

    if (state == ProtocolState::Status) {
        describe_status_packet(output, evidence);
    } else if (state == ProtocolState::Play && commands) {
        describe_command_packet(output, evidence);
    } else if (evidence.signal == FingerprintSignal::SystemMessage || evidence.signal == FingerprintSignal::MenuTitle) {
        describe_gameplay_packet(output, evidence);
    } else if (state == ProtocolState::Configuration || state == ProtocolState::Play) {
        describe_custom_payload(output, evidence);
    } else {
        output << community_messages().text("cli.fingerprint.packet.unsupported");
    }

    describe_payload_hex(output, payload);

    return output.str();
}

}
