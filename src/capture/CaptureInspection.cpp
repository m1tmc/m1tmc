// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureInspection.hpp"

#include "control/PacketInspection.hpp"
#include "ui/localization/Localization.hpp"

#include <array>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>

namespace m1tmc {

using std::int32_t;
using std::numeric_limits;
using std::ostream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

namespace {

constexpr size_t CAPTURE_EVENT_PREFIX_CHARACTERS = 12;

bool matches(const CaptureRecord& record, const CaptureInspectionOptions& options);
void print_record(ostream& output, const CaptureRecord& record, uint64_t line, bool details);

class CaptureInspector {
public:
    CaptureInspector(const CaptureInspectionOptions& options, ostream& output, ostream& errors) : options(options), output(output), errors(errors) {
    }

    int run(std::istream& input) {
        const auto on_record = [this](const CaptureRecord& record, uint64_t line) { observe(record, line); };
        const auto on_problem = [this](uint64_t line, string_view problem) { report_problem(line, problem); };
        const auto stats = read_capture(input, on_record, on_problem);

        print_results(stats);

        if (stats.invalid ||
            stats.io_error ||
            session_overflow ||
            loss_overflow ||
            analysis.incomplete()) {
            return 2;
        }

        return 0;
    }

private:
    void observe(const CaptureRecord& record, uint64_t line) {
        const uint64_t losses = record.fields["dropped_events_before"].get<uint64_t>();

        if (losses > numeric_limits<uint64_t>::max() - reported_losses) {
            loss_overflow = true;
        } else {
            reported_losses += losses;
        }

        if (!matches(record, options)) {
            return;
        }

        CaptureByteSearch search;

        if (options.hex) {
            search = search_capture_bytes(record, *options.hex, options.payload_selection);

            if (search.searchable) {
                ++searched;
            } else {
                ++unavailable;
            }

            if (!search.match) {
                return;
            }
        }

        ++matched;

        if (options.statistics) {
            analysis.add(capture_observation(record));
            return;
        }

        if (options.sessions) {
            if (!sessions.contains(record.session) && sessions.size() == MAXIMUM_CAPTURE_SESSIONS) {
                session_overflow = true;
                return;
            }

            ++sessions[record.session];
        } else if (matched > options.offset && shown < options.limit) {
            print_record(output, record, line, options.details);

            if (search.match) {
                output << community_messages().text("cli.capture.hex_match", {
                    {"source", capture_payload_name(search.match->source)},
                    {"offset", to_string(search.match->offset)}
                });
            }

            ++shown;
        }
    }

    void report_problem(uint64_t line, string_view problem) {
        if (diagnostics < MAXIMUM_CAPTURE_DIAGNOSTICS) {
            errors << community_messages().text("cli.capture.line", {
                {"line", to_string(line)},
                {"problem", capture_display_text(problem)}
            });
        }

        ++diagnostics;
    }

    void print_sessions() {
        uint64_t position = 0;

        for (const auto& [session, count] : sessions) {
            if (position++ < options.offset || shown == options.limit) {
                continue;
            }

            output << capture_display_text(session) << " records=" << count << '\n';
            ++shown;
        }

        output << community_messages().text("cli.capture.sessions", {
            {"shown", to_string(shown)},
            {"total", to_string(sessions.size())}
        });
    }

    void print_results(const CaptureReadStats& stats) {
        if (options.statistics) {
            for (const auto& line : analysis.lines(options.offset, options.limit)) {
                output << line << '\n';
            }
        }

        if (options.hex) {
            output << community_messages().text("cli.capture.hex_summary", {
                {"scope", capture_payload_name(options.payload_selection)},
                {"searched", to_string(searched)},
                {"unavailable", to_string(unavailable)}
            });
        }

        if (options.sessions) {
            print_sessions();
        }

        const auto loss = loss_overflow ? community_messages().text("cli.capture.counter_overflow") : to_string(reported_losses);

        if (!options.sessions && !options.statistics) {
            output << community_messages().text("cli.capture.records_page", {
                {"valid", to_string(stats.records)},
                {"invalid", to_string(stats.invalid)},
                {"matched", to_string(matched)},
                {"shown", to_string(shown)},
                {"offset", to_string(options.offset)},
                {"loss", loss}
            });
        } else {
            output << community_messages().text("cli.capture.records", {
                {"valid", to_string(stats.records)},
                {"invalid", to_string(stats.invalid)},
                {"matched", to_string(matched)},
                {"loss", loss}
            });
        }

        output << community_messages().text("cli.capture.limits");

        if (diagnostics > MAXIMUM_CAPTURE_DIAGNOSTICS) {
            errors << community_messages().text("cli.capture.diagnostics", {}, diagnostics);
        }

        if (session_overflow) {
            errors << community_messages().text("cli.capture.session_limit");
        }

        if (stats.io_error) {
            errors << community_messages().text("cli.capture.read_failed");
        }
    }

    const CaptureInspectionOptions& options;
    ostream& output;
    ostream& errors;

    CaptureAnalysis analysis;
    std::map<string, uint64_t> sessions;

    uint64_t matched = 0;
    uint64_t searched = 0;
    uint64_t unavailable = 0;
    uint64_t shown = 0;
    uint64_t diagnostics = 0;
    uint64_t reported_losses = 0;
    bool loss_overflow = false;
    bool session_overflow = false;
};

string id_text(int32_t identifier) {
    std::ostringstream output;
    output << "0x" << std::hex << identifier;

    return output.str();
}

bool matches(const CaptureRecord& record, const CaptureInspectionOptions& options) {
    if (options.session && record.session != *options.session) {
        return false;
    }

    if (options.direction && record.context.direction != *options.direction) {
        return false;
    }

    if (options.sequence && record.sequence != *options.sequence) {
        return false;
    }

    if (options.event && record.event != *options.event) {
        return false;
    }

    if (!options.identifier) {
        return true;
    }

    for (const auto* packet : {&record.original, &record.result, &record.replacement}) {
        if (*packet && (*packet)->identifier == *options.identifier) {
            return true;
        }
    }

    return record.fields.contains("packet_id") && record.fields["packet_id"] == *options.identifier;
}

void print_packet(ostream& output, string_view label, const CapturedPacket& packet, const PacketContext& context) {
    output << community_messages().text(label, {
        {"id", id_text(packet.identifier)},
        {"bytes", to_string(packet.payload_size)}
    });

    if (packet.payload) {
        const auto display_text = [](string_view value) { return capture_display_text(value, true); };
        output << describe_packet({packet.identifier, *packet.payload}, context, display_text) << '\n';
    } else {
        output << community_messages().text("cli.capture.metadata");
    }
}

void print_record_summary(ostream& output, const CaptureRecord& record, uint64_t line) {
    const auto& fields = record.fields;
    int32_t identifier = 0;

    if (record.original) {
        identifier = record.original->identifier;
    } else {
        identifier = fields.at("packet_id").get<int32_t>();
    }

    output << "line=" << line << " session=" << capture_display_text(record.session) << " sequence=" << record.sequence;
    output << (record.context.direction == PacketDirection::ClientToServer ? " c2s " : " s2c ") << record.event.substr(CAPTURE_EVENT_PREFIX_CHARACTERS)
           << " id=" << id_text(identifier);
    output << " name=" << capture_display_text(packet_name({identifier, {}}, record.context)) << " protocol=" << record.context.protocol_version;

    if (record.original) {
        output << " bytes=" << record.original->payload_size << (record.original->payload ? " full" : " metadata");
    }

    if (fields.contains("transform") && !fields["transform"].is_null()) {
        output << " action=" << capture_display_text(fields["transform"]["action"].get<string>());
    }

    for (const auto* key : {"action", "delivery_status", "processing_status", "held_sequence", "send_sequence", "release_sequence"}) {
        if (!fields.contains(key)) {
            continue;
        }

        const auto& value = fields[key];
        const string text = value.is_string() ? value.get<string>() : value.dump();
        output << ' ' << key << '=' << capture_display_text(text);
    }

    if (record.result) {
        output << " result_id=" << id_text(record.result->identifier);
    }

    if (record.replacement) {
        output << " replacement_id=" << id_text(record.replacement->identifier);
    }

    output << '\n';
}

void print_record_details(ostream& output, const CaptureRecord& record) {
    const auto& fields = record.fields;
    output << community_messages().text("cli.capture.timestamp", {
        {"timestamp", fields["timestamp_unix_us"].dump()},
        {"elapsed", fields["elapsed_us"].dump()},
        {"dropped", fields["dropped_events_before"].dump()}
    });

    constexpr std::array keys{
        "transform",
        "decode_error",
        "transform_error",
        "apply_error",
        "error",
        "replay_of",
        "draft_id",
        "buffered_frames",
        "buffered_bytes"
    };

    for (const auto* key : keys) {
        if (fields.contains(key) && !fields[key].is_null()) {
            output << key << ": " << capture_display_text(fields[key].dump()) << '\n';
        }
    }

    if (record.original) {
        print_packet(output, "cli.capture.packet_original", *record.original, record.context);
    }

    if (record.result_is_original) {
        output << community_messages().text("cli.capture.same_result");
    } else if (record.result) {
        print_packet(output, "cli.capture.packet_result", *record.result, record.context);
    } else if (record.original) {
        output << community_messages().text("cli.capture.absent_result");
    }

    if (record.replacement) {
        print_packet(output, "cli.capture.packet_replacement", *record.replacement, record.context);
    }

    if (!record.original && !record.replacement) {
        output << community_messages().text("cli.capture.lifecycle");
    }

    if (fields.contains("delivery_status")) {
        output << community_messages().text("cli.capture.delivery");
    }

    output << '\n';
}

void print_record(ostream& output, const CaptureRecord& record, uint64_t line, bool details) {
    print_record_summary(output, record, line);

    if (details) {
        print_record_details(output, record);
    }
}

}

string capture_display_text(string_view value, bool multiline) {
    constexpr string_view digits = "0123456789abcdef";
    string output;

    for (unsigned char character : value) {
        if ((character >= 32 && character < 127) || (multiline && character == '\n')) {
            output += static_cast<char>(character);
        } else {
            output += "\\x";
            output += digits[character >> 4];
            output += digits[character & 15];
        }
    }

    return output;
}

string describe_capture_record(const CaptureRecord& record, uint64_t line) {
    std::ostringstream output;
    print_record(output, record, line, true);

    return output.str();
}

int inspect_capture(std::istream& input, const CaptureInspectionOptions& options, ostream& output, ostream& errors) {
    CaptureInspector inspector(options, output, errors);

    return inspector.run(input);
}

int run_capture_inspection(span<const string_view> arguments, ostream& output, ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << community_messages().text("cli.capture.help");
        return 0;
    }

    const auto options = parse_capture_inspection_options(arguments);

    if (!options) {
        errors << options.error() << '\n' << community_messages().text("cli.capture.help");
        return 1;
    }

    if (options->tui) {
        errors << community_messages().text("cli.capture.interactive");
        return 1;
    }

    std::error_code error;
    if (!std::filesystem::is_regular_file(options->path, error)) {
        errors << community_messages().text("cli.capture.path");
        return 1;
    }

    std::ifstream input(options->path, std::ios::binary);

    if (!input) {
        errors << community_messages().text("cli.capture.open");
        return 1;
    }

    output << community_messages().text("cli.capture.source", {{"path", capture_display_text(options->path.string())}});

    return inspect_capture(input, *options, output, errors);
}

}
