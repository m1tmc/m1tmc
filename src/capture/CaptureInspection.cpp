// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureInspection.hpp"

#include "control/PacketInspection.hpp"

#include <charconv>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::errc;
using std::expected;
using std::from_chars;
using std::int32_t;
using std::move;
using std::numeric_limits;
using std::ostream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_SESSION_FILTER_CHARACTERS = 1024;
constexpr uint64_t MAXIMUM_INSPECTION_PAGE_RECORDS = 1000;
constexpr size_t CAPTURE_EVENT_PREFIX_CHARACTERS = 12;

constexpr string_view HELP = "Usage: m1tmc inspect-capture <path> [--sessions] [--session <id>] [--direction <both|c2s|s2c>] [--packet <decimal|0xHEX>] "
                             "[--sequence <number>] [--event <type>] [--offset <matches>] [--limit <1..1000>] [--details] [--stats] [--hex <byte pairs>] "
                             "[--payload <any|original|result|replacement>] [--tui]\n"
                             "Events: processed, injected, interception, delivery, interception_delivery.\n"
                             "Records appear in file order. Packet filters match original, result or replacement IDs.\n"
                             "--sequence requires --session; --sessions lists session counts instead of packets.\n"
                             "--tui opens the read-only browser; combine with session/direction/packet/sequence/event filters.\n"
                             "--stats groups matching packet observations by original ID/version/direction; --offset/--limit page groups.\n"
                             "--hex searches recorded payload bytes only, excluding packet IDs/framing. One match per record; metadata may be unsearchable.\n"
                             "Supports schema 3. Metadata captures have no bytes to decode. Exit 2 reports invalid records or incomplete reads.\n";

expected<uint64_t, string> parse_number(string_view value, uint64_t maximum, bool hexadecimal = false) {
    int base = 10;
    if (hexadecimal && (value.starts_with("0x") || value.starts_with("0X"))) {
        base = 16;
        value.remove_prefix(2);
    }
    if (value.empty()) {
        return unexpected("Invalid numeric option");
    }
    uint64_t number = 0;
    const auto parsed = from_chars(value.data(), value.data() + value.size(), number, base);
    if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size() || number > maximum) {
        return unexpected("Invalid numeric option");
    }
    return number;
}

bool apply_flag(CaptureInspectionOptions& options, string_view option) {
    if (option == "--stats") {
        options.statistics = true;
    } else if (option == "--tui") {
        options.tui = true;
    } else if (option == "--details") {
        options.details = true;
    } else if (option == "--sessions") {
        options.sessions = true;
    } else {
        return false;
    }
    return true;
}

expected<void, string> apply_option(CaptureInspectionOptions& options, string_view option, string_view value) {
    if (option == "--hex") {
        auto parsed = parse_capture_byte_pattern(value);
        if (!parsed) {
            return unexpected(parsed.error());
        }
        options.hex = move(*parsed);
    } else if (option == "--payload") {
        if (value == "any") {
            options.payload_selection = CapturePayloadSelection::Any;
        } else if (value == "original") {
            options.payload_selection = CapturePayloadSelection::Original;
        } else if (value == "result") {
            options.payload_selection = CapturePayloadSelection::Result;
        } else if (value == "replacement") {
            options.payload_selection = CapturePayloadSelection::Replacement;
        } else {
            return unexpected("Payload scope must be any, original, result or replacement");
        }
    } else if (option == "--session") {
        if (value.empty() || value.size() > MAXIMUM_SESSION_FILTER_CHARACTERS) {
            return unexpected("Invalid session ID");
        }
        options.session = value;
    } else if (option == "--direction") {
        if (value == "c2s") {
            options.direction = PacketDirection::ClientToServer;
        } else if (value == "s2c") {
            options.direction = PacketDirection::ServerToClient;
        } else if (value == "both") {
            options.direction.reset();
        } else {
            return unexpected("Direction must be both, c2s or s2c");
        }
    } else if (option == "--event") {
        if (value != "processed" && value != "injected" && value != "interception" && value != "delivery" && value != "interception_delivery") {
            return unexpected("Unknown event filter");
        }
        options.event = "play_packet_" + string(value);
    } else if (option == "--packet" || option == "--sequence" || option == "--offset" || option == "--limit") {
        uint64_t maximum = numeric_limits<uint64_t>::max();
        if (option == "--packet") {
            maximum = numeric_limits<int32_t>::max();
        } else if (option == "--limit") {
            maximum = MAXIMUM_INSPECTION_PAGE_RECORDS;
        }
        const auto parsed = parse_number(value, maximum, option == "--packet");
        if (!parsed || ((option == "--sequence" || option == "--limit") && *parsed == 0)) {
            return unexpected("Invalid value for " + string(option));
        }
        if (option == "--packet") {
            options.identifier = static_cast<int32_t>(*parsed);
        } else if (option == "--sequence") {
            options.sequence = *parsed;
        } else if (option == "--offset") {
            options.offset = *parsed;
        } else {
            options.limit = *parsed;
        }
    } else {
        return unexpected("Unknown option: " + string(option));
    }
    return {};
}

expected<void, string> validate_options(const CaptureInspectionOptions& options) {
    if (options.sequence && !options.session) {
        return unexpected("--sequence requires --session because sequences are local to a session");
    }
    if (options.sessions && (options.details || options.sequence)) {
        return unexpected("--sessions cannot be combined with --details or --sequence");
    }
    if (options.tui && (options.sessions || options.details || options.offset != 0 || options.limit != DEFAULT_CAPTURE_INSPECTION_LIMIT)) {
        return unexpected("--tui cannot use listing/detail pagination options");
    }
    if (options.statistics && (options.sessions || options.details)) {
        return unexpected("--stats cannot be combined with --sessions or --details");
    }
    if (!options.hex && options.payload_selection != CapturePayloadSelection::Any && !options.tui) {
        return unexpected("--payload requires --hex in text mode");
    }
    return {};
}

string safe_text(string_view value, bool multiline = false) {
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
    output << label << ": id=" << id_text(packet.identifier) << ", " << packet.payload_size << " payload bytes\n";
    if (packet.payload) {
        output << safe_text(describe_packet({packet.identifier, *packet.payload}, context), true) << '\n';
    } else {
        output << "Payload not recorded (metadata only); fields and hex are unavailable.\n";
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
    output << "line=" << line << " session=" << safe_text(record.session) << " sequence=" << record.sequence;
    output << (record.context.direction == PacketDirection::ClientToServer ? " c2s " : " s2c ") << record.event.substr(CAPTURE_EVENT_PREFIX_CHARACTERS)
           << " id=" << id_text(identifier);
    output << " name=" << safe_text(packet_name({identifier, {}}, record.context)) << " protocol=" << record.context.protocol_version;
    if (record.original) {
        output << " bytes=" << record.original->payload_size << (record.original->payload ? " full" : " metadata");
    }
    if (fields.contains("transform") && !fields["transform"].is_null()) {
        output << " action=" << safe_text(fields["transform"]["action"].get<string>());
    }
    for (const auto* key : {"action", "delivery_status", "processing_status", "held_sequence", "send_sequence", "release_sequence"}) {
        if (!fields.contains(key)) {
            continue;
        }
        const auto& value = fields[key];
        const string text = value.is_string() ? value.get<string>() : value.dump();
        output << ' ' << key << '=' << safe_text(text);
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
    output << "Timestamp (Unix us): " << fields["timestamp_unix_us"] << ", elapsed us: " << fields["elapsed_us"]
           << ", dropped events before: " << fields["dropped_events_before"] << '\n';
    for (const auto* key :
        {"transform", "decode_error", "transform_error", "apply_error", "error", "replay_of", "draft_id", "buffered_frames", "buffered_bytes"}) {
        if (fields.contains(key) && !fields[key].is_null()) {
            output << key << ": " << safe_text(fields[key].dump()) << '\n';
        }
    }
    if (record.original) {
        print_packet(output, "Original", *record.original, record.context);
    }
    if (record.result_is_original) {
        output << "Result: same as original (capture reference).\n";
    } else if (record.result) {
        print_packet(output, "Result", *record.result, record.context);
    } else if (record.original) {
        output << "Result: absent; consult transform and processing status.\n";
    }
    if (record.replacement) {
        print_packet(output, "Replacement", *record.replacement, record.context);
    }
    if (!record.original && !record.replacement) {
        output << "Lifecycle record; no packet payload is stored in this record.\n";
    }
    if (fields.contains("delivery_status")) {
        output << "Delivery status describes queue/socket activity, not Minecraft acceptance.\n";
    }
    output << '\n';
}

void print_record(ostream& output, const CaptureRecord& record, uint64_t line, bool details) {
    print_record_summary(output, record, line);
    if (details) {
        print_record_details(output, record);
    }
}

class CaptureInspector {
public:
    CaptureInspector(const CaptureInspectionOptions& options, ostream& output, ostream& errors) : options(options), output(output), errors(errors) {}

    int run(std::istream& input) {
        const auto stats = read_capture(
            input, [this](const CaptureRecord& record, uint64_t line) { observe(record, line); },
            [this](uint64_t line, string_view problem) { report_problem(line, problem); });
        print_results(stats);
        if (stats.invalid || stats.io_error || session_overflow || loss_overflow || analysis.incomplete()) {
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
                output << "Hex match: " << capture_payload_name(search.match->source) << " payload offset " << search.match->offset << '\n';
            }
            ++shown;
        }
    }

    void report_problem(uint64_t line, string_view problem) {
        if (diagnostics < MAXIMUM_CAPTURE_DIAGNOSTICS) {
            errors << "Line " << line << ": " << safe_text(problem) << '\n';
        }
        ++diagnostics;
    }

    void print_sessions() {
        uint64_t position = 0;
        for (const auto& [session, count] : sessions) {
            if (position++ < options.offset || shown == options.limit) {
                continue;
            }
            output << safe_text(session) << " records=" << count << '\n';
            ++shown;
        }
        output << "Sessions listed: " << shown << " / " << sessions.size() << " (matching records, sorted by ID).\n";
    }

    void print_results(const CaptureReadStats& stats) {
        if (options.statistics) {
            for (const auto& line : analysis.lines(options.offset, options.limit)) {
                output << line << '\n';
            }
        }
        if (options.hex) {
            output << "Hex search (" << capture_payload_name(options.payload_selection) << "): " << searched << " records with searchable bytes, "
                   << unavailable << " records unavailable in this scope (metadata or no payload).\n";
        }
        if (options.sessions) {
            print_sessions();
        }
        output << "Records: " << stats.records << " valid, " << stats.invalid << " invalid; " << matched << " matched";
        if (!options.sessions && !options.statistics) {
            output << ", " << shown << " shown (offset " << options.offset << ")";
        }
        output << ". Reported event loss: " << (loss_overflow ? "counter overflow" : to_string(reported_losses)) << ".\n";
        output << "Capture filters, size limits and unrecorded events may leave gaps; zero reported loss does not prove completeness.\n";
        if (diagnostics > MAXIMUM_CAPTURE_DIAGNOSTICS) {
            errors << "Further diagnostics suppressed; " << diagnostics << " invalid records in total.\n";
        }
        if (session_overflow) {
            errors << "Session listing reached its 1024-session limit; use --session to inspect a specific ID.\n";
        }
        if (stats.io_error) {
            errors << "Capture read failed before completion.\n";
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

}

expected<CaptureInspectionOptions, string> parse_capture_inspection_options(span<const string_view> arguments) {
    if (arguments.empty() || arguments.front().empty()) {
        return unexpected("A capture path is required");
    }
    CaptureInspectionOptions options;
    options.path = arguments.front();
    for (size_t index = 1; index < arguments.size(); ++index) {
        const auto option = arguments[index];
        if (apply_flag(options, option)) {
            continue;
        }
        ++index;
        if (index == arguments.size()) {
            return unexpected("Missing value for " + string(option));
        }
        const auto applied = apply_option(options, option, arguments[index]);
        if (!applied) {
            return unexpected(applied.error());
        }
    }
    const auto valid = validate_options(options);
    if (!valid) {
        return unexpected(valid.error());
    }
    return options;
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
        output << HELP;
        return 0;
    }
    const auto options = parse_capture_inspection_options(arguments);
    if (!options) {
        errors << safe_text(options.error()) << '\n' << HELP;
        return 1;
    }
    if (options->tui) {
        errors << "Interactive browser must be launched through m1tmc inspect-capture.\n";
        return 1;
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(options->path, error)) {
        errors << "Capture path must be a readable regular file.\n";
        return 1;
    }
    std::ifstream input(options->path, std::ios::binary);
    if (!input) {
        errors << "Cannot open capture file.\n";
        return 1;
    }
    output << "Offline capture: " << safe_text(options->path.string()) << '\n';
    return inspect_capture(input, *options, output, errors);
}

}
