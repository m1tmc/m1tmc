// SPDX-License-Identifier: MPL-2.0

#include "control/PacketTestRunWorkspace.hpp"

#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketVariantArchive.hpp"
#include "platform/Files.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::numeric_limits;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_TEST_RUN_PATH_CHARACTERS = 4096;
constexpr int MAXIMUM_TEST_RUN_JSON_DEPTH = 16;
constexpr size_t MAXIMUM_TEST_RUN_JSON_NODES = 100'000;
constexpr size_t MAXIMUM_TEST_RUN_MESSAGE_CHARACTERS = 512;
constexpr size_t MAXIMUM_TEST_RUN_CAPTURE_ID_CHARACTERS = 256;
constexpr size_t MAXIMUM_TEST_RUN_BATCH_ID_CHARACTERS = 64;
constexpr int TEST_RESULTS_SCHEMA_VERSION = 1;
constexpr uint64_t MICROSECONDS_PER_MILLISECOND = 1000;

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

uint64_t unsigned_number(const json& value, uint64_t maximum = numeric_limits<uint64_t>::max()) {
    check(value.is_number_unsigned() || (value.is_number_integer() && value.get<int64_t>() >= 0), "Expected an unsigned integer.");

    const auto number = value.get<uint64_t>();
    check(number <= maximum, "Integer exceeds its limit.");

    return number;
}

const string& text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected text.");

    const auto& text = value.get_ref<const string&>();
    check(text.size() <= maximum && text.find('\0') == string::npos, "Text exceeds its limit or contains a null character.");

    return text;
}

bool boolean_value(const json& value) {
    check(value.is_boolean(), "Expected a boolean.");

    return value.get<bool>();
}

int64_t timestamp_value(const json& value) {
    return value.is_null() ? 0 : static_cast<int64_t>(unsigned_number(value, numeric_limits<int64_t>::max()));
}

json bounded_json(string_view text, size_t maximum) {
    check(text.size() <= maximum, "File exceeds its size limit.");
    check(text.find('\0') == string_view::npos, "File contains a null byte.");

    size_t nodes = 0;
    std::array<size_t, MAXIMUM_TEST_RUN_JSON_DEPTH + 1> object_keys{};

    return json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
        check(depth <= MAXIMUM_TEST_RUN_JSON_DEPTH && ++nodes <= MAXIMUM_TEST_RUN_JSON_NODES, "JSON exceeds its depth or node limit.");

        if (event == json::parse_event_t::object_start) {
            object_keys[depth] = 0;
        } else if (event == json::parse_event_t::key) {
            ++object_keys[depth - 1];
        } else if (event == json::parse_event_t::object_end) {
            check(value.size() == object_keys[depth], "Duplicate JSON field.");
        }

        return true;
    });
}

json options_json(const PacketTestRunOptions& options) {
    return {
        {"first_case", options.first_case},
        {"last_case", options.last_case},
        {"delay_ms", options.delay_ms},
        {"write_timeout_ms", options.write_timeout_ms},
        {"response_ms", options.response_ms}
    };
}

json context_json(const PacketContext& context) {
    return {{"protocol", context.protocol_version}, {"state", "play"}, {"direction", context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}};
}

json responses_json(const PacketTestRunSnapshot& test_run, const PacketTestRunCase& item) {
    const auto& responses = item.responses;
    const auto window = responses.status;
    const auto window_name = packet_test_run_window_name(window);
    const bool observing = window == PacketTestRunWindowStatus::Open ||
        window == PacketTestRunWindowStatus::Completed ||
        window == PacketTestRunWindowStatus::Interrupted;

    check(window_name != "invalid", "Invalid response window status.");

    check(!observing || (item.status == PacketTestRunCaseStatus::Written && test_run.options.response_ms > 0), "Response windows require a confirmed write and positive duration.");

    check(window != PacketTestRunWindowStatus::Disabled || test_run.options.response_ms == 0, "Disabled window disagrees with its timing settings.");

    check(observing || (responses.observed_packets == 0 && responses.elapsed_us == 0 && !responses.session_closed), "An unopened window cannot contain observations.");

    check(responses.elapsed_us <= test_run.options.response_ms * MICROSECONDS_PER_MILLISECOND, "Response window exceeds its allotted time.");

    check(!responses.session_closed || test_run.session_closed, "Window closure requires a recorded session closure.");

    check(responses.packets.size() == std::min<uint64_t>(responses.observed_packets, MAXIMUM_TEST_RUN_RESPONSES), "Retained packet count disagrees with the retention policy.");

    check(
        responses.omitted_packets == responses.observed_packets - responses.packets.size() &&
        responses.player_corrections <= responses.observed_packets &&
        responses.inventory_updates <= responses.observed_packets - responses.player_corrections &&
        responses.disconnect_packets <= responses.observed_packets - responses.player_corrections - responses.inventory_updates,
        "Test observation counts are inconsistent."
    );

    json packets = json::array();
    uint64_t previous_sequence = item.send_sequence.value_or(0);
    size_t retained = 0;
    size_t corrections = 0;
    size_t inventory = 0;
    size_t disconnects = 0;

    for (const auto& response : responses.packets) {
        check(
            response.sequence > previous_sequence &&
            response.after_write_us <= responses.elapsed_us &&
            response.timestamp_unix_us >= 0,
            "Invalid response sequence or timing."
        );

        previous_sequence = response.sequence;
        const size_t bytes = response.packet.payload.size();

        check(
            response.packet.identifier >= 0 &&
            bytes <= MAXIMUM_TEST_RUN_RESPONSE_PAYLOAD &&
            bytes <= response.payload_size &&
            response.payload_truncated == (bytes < response.payload_size) &&
            response.context.protocol_version == test_run.context.protocol_version &&
            response.context.state == ProtocolState::Play &&
            response.context.direction == PacketDirection::ServerToClient &&
            response.kind == packet_test_run_response_kind(response.packet, response.context),
            "Test response payload metadata is inconsistent."
        );

        retained += bytes;
        corrections += response.kind == PacketTestRunResponseKind::PlayerCorrection;
        inventory += response.kind == PacketTestRunResponseKind::InventoryUpdate;
        disconnects += response.kind == PacketTestRunResponseKind::Disconnect;

        packets.push_back({
            {"sequence", response.sequence},
            {"timestamp_unix_us", response.timestamp_unix_us ? json(response.timestamp_unix_us) : json(nullptr)},
            {"after_write_us", response.after_write_us},
            {"context", context_json(response.context)},
            {"packet_id", response.packet.identifier},
            {"packet_name", packet_name(response.packet, response.context)},
            {"kind", packet_test_run_response_name(response.kind)},
            {"payload_size", response.payload_size},
            {"retained_payload_hex", encode_packet_hex(response.packet.payload)},
            {"payload_truncated", response.payload_truncated},
            {"typed_decode_failed", response.validation_failed}
        });
    }

    check(retained == responses.retained_bytes && retained <= MAXIMUM_TEST_RUN_RESPONSE_BYTES, "Test response byte count is inconsistent.");

    check(
        corrections <= responses.player_corrections &&
        inventory <= responses.inventory_updates &&
        disconnects <= responses.disconnect_packets,
        "Observation totals omit retained packet kinds."
    );

    return {
        {"window", window_name},
        {"elapsed_us", responses.elapsed_us},
        {"observed_packets", responses.observed_packets},
        {"omitted_packets", responses.omitted_packets},
        {"player_correction_packets", responses.player_corrections},
        {"inventory_update_packets", responses.inventory_updates},
        {"disconnect_packets", responses.disconnect_packets},
        {"session_closed_in_window", responses.session_closed},
        {"packets", std::move(packets)}
    };
}

json test_results_json(const PacketTestRunSnapshot& test_run) {
    const auto timing = validate_packet_test_run_options(test_run.options);

    if (!timing) {
        throw runtime_error(timing.error());
    }

    check(
        test_run.run_id &&
        test_run.session &&
        !test_run.batch_id.empty() &&
        test_run.status != PacketTestRunStatus::Idle &&
        test_run.session_closed_timestamp_unix_us >= 0 &&
        is_supported_interception_protocol(test_run.context.protocol_version) &&
        test_run.context.state == ProtocolState::Play &&
        (test_run.context.direction == PacketDirection::ClientToServer || test_run.context.direction == PacketDirection::ServerToClient),
        "No valid test result is available to save."
    );

    check(
        test_run.batch_id.size() <= MAXIMUM_TEST_RUN_BATCH_ID_CHARACTERS &&
        test_run.batch_id.find('\0') == string::npos &&
        test_run.capture_session_id.size() <= MAXIMUM_TEST_RUN_CAPTURE_ID_CHARACTERS &&
        test_run.capture_session_id.find('\0') == string::npos &&
        test_run.message.size() <= MAXIMUM_TEST_RUN_MESSAGE_CHARACTERS &&
        test_run.message.find('\0') == string::npos,
        "Invalid test result text."
    );

    check(test_run.cases.size() == test_run.options.last_case - test_run.options.first_case + 1, "Saved case range is incomplete.");

    json cases = json::array();
    size_t next_index = test_run.options.first_case;

    for (const auto& item : test_run.cases) {
        check(
            item.index == next_index++ &&
            (!item.send_sequence || *item.send_sequence > 0) &&
            item.written_timestamp_unix_us >= 0 &&
            (item.status != PacketTestRunCaseStatus::Written || (item.send_sequence && item.packet)),
            "Test case identity or write metadata is inconsistent."
        );

        check(
            item.error.size() <= MAXIMUM_TEST_RUN_MESSAGE_CHARACTERS &&
            item.error.find('\0') == string::npos &&
            (!item.packet || (item.packet->identifier >= 0 && item.packet->payload.size() <= MAXIMUM_VARIATION_PAYLOAD)),
            "Invalid test case error or packet."
        );

        cases.push_back({
            {"index", item.index},
            {"status", packet_test_run_case_status_name(item.status)},
            {"send_sequence", item.send_sequence ? json(*item.send_sequence) : json(nullptr)},
            {"candidate_packet_id", item.packet ? json(item.packet->identifier) : json(nullptr)},
            {"candidate_payload_hex", item.packet ? json(encode_packet_hex(item.packet->payload)) : json(nullptr)},
            {"written_at_unix_us", item.written_timestamp_unix_us ? json(item.written_timestamp_unix_us) : json(nullptr)},
            {"error", item.error},
            {"responses", responses_json(test_run, item)}
        });
    }

    return {
        {"schema_version", TEST_RESULTS_SCHEMA_VERSION},
        {"kind", "m1tmc_campaign_evidence"},
        {"run_id", test_run.run_id},
        {"session", test_run.session},
        {"batch_id", test_run.batch_id},
        {"capture_session_id", test_run.capture_session_id.empty() ? json(nullptr) : json(test_run.capture_session_id)},
        {"source_sequence", test_run.source_sequence},
        {"context", context_json(test_run.context)},
        {"status", packet_test_run_status_name(test_run.status)},
        {"message", test_run.message},
        {"session_closed", test_run.session_closed},
        {"session_closed_at_unix_us", test_run.session_closed_timestamp_unix_us ? json(test_run.session_closed_timestamp_unix_us) : json(nullptr)},
        {"options", options_json(test_run.options)},
        {"observation_point", "original_server_packets_after_confirmed_socket_write"},
        {"causal_attribution", false},
        {"minecraft_acceptance_confirmed", false},
        {"cases", std::move(cases)}
    };
}

json settings_json(const PacketVariationSettings& recipe, const PacketTestRunOptions& options) {
    return {{"schema_version", 1}, {"kind", "m1tmc_campaign_settings"}, {"recipe", packet_variation_settings_text(recipe)}, {"options", options_json(options)}};
}

PacketTestRunOptions read_options(const json& saved) {
    PacketTestRunOptions options;
    options.first_case = static_cast<size_t>(unsigned_number(saved.at("first_case"), MAXIMUM_VARIATION_CASES));
    options.last_case = static_cast<size_t>(unsigned_number(saved.at("last_case"), MAXIMUM_VARIATION_CASES));
    options.delay_ms = unsigned_number(saved.at("delay_ms"), MAXIMUM_TEST_RUN_DELAY_MS);
    options.write_timeout_ms = unsigned_number(saved.at("write_timeout_ms"), MAXIMUM_TEST_RUN_WRITE_TIMEOUT_MS);
    options.response_ms = unsigned_number(saved.at("response_ms"), MAXIMUM_TEST_RUN_RESPONSE_MS);

    const auto valid = validate_packet_test_run_options(options);

    check(valid.has_value(), valid ? "" : valid.error());

    return options;
}

PacketContext read_context(const json& saved) {
    const auto protocol = static_cast<int32_t>(unsigned_number(saved.at("protocol"), numeric_limits<int32_t>::max()));

    check(is_supported_interception_protocol(protocol) && saved.at("state") == "play", "Unsupported test protocol or state.");

    const auto& direction = text_value(saved.at("direction"), 3);

    check(direction == "c2s" || direction == "s2c", "Invalid packet direction.");

    return {protocol, ProtocolState::Play, direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient};
}

MinecraftPacket read_packet(const json& identifier, const json& payload, size_t maximum) {
    auto bytes = parse_packet_hex(text_value(payload, maximum * 2));

    check(bytes.has_value(), "Payload must contain hexadecimal byte pairs.");

    return {static_cast<int32_t>(unsigned_number(identifier, numeric_limits<int32_t>::max())), std::move(*bytes)};
}

PacketTestRunStatus read_status(const json& value) {
    const auto& name = text_value(value, 16);

    static constexpr PacketTestRunStatus statuses[] = {
        PacketTestRunStatus::Running,
        PacketTestRunStatus::Stopping,
        PacketTestRunStatus::Completed,
        PacketTestRunStatus::Stopped,
        PacketTestRunStatus::Failed
    };

    for (auto status : statuses) {
        if (name == packet_test_run_status_name(status)) {
            return status;
        }
    }

    throw runtime_error("Invalid saved test status.");
}

PacketTestRunCaseStatus read_case_status(const json& value) {
    const auto& name = text_value(value, 16);

    static constexpr PacketTestRunCaseStatus statuses[] = {
        PacketTestRunCaseStatus::Pending,
        PacketTestRunCaseStatus::Queued,
        PacketTestRunCaseStatus::Written,
        PacketTestRunCaseStatus::Skipped,
        PacketTestRunCaseStatus::Failed,
        PacketTestRunCaseStatus::Cancelled,
        PacketTestRunCaseStatus::Unconfirmed
    };

    for (auto status : statuses) {
        if (name == packet_test_run_case_status_name(status)) {
            return status;
        }
    }

    throw runtime_error("Invalid saved case status.");
}

PacketTestRunResponses read_responses(const json& saved) {
    PacketTestRunResponses responses;
    const auto& window = text_value(saved.at("window"), 16);

    bool window_found = false;

    static constexpr PacketTestRunWindowStatus statuses[] = {
        PacketTestRunWindowStatus::NotStarted,
        PacketTestRunWindowStatus::Disabled,
        PacketTestRunWindowStatus::Open,
        PacketTestRunWindowStatus::Completed,
        PacketTestRunWindowStatus::Interrupted
    };

    for (auto status : statuses) {
        if (window == packet_test_run_window_name(status)) {
            responses.status = status;
            window_found = true;
            break;
        }
    }

    check(window_found, "Invalid response window status.");

    responses.elapsed_us = unsigned_number(saved.at("elapsed_us"));
    responses.observed_packets = unsigned_number(saved.at("observed_packets"));
    responses.omitted_packets = unsigned_number(saved.at("omitted_packets"));
    responses.player_corrections = unsigned_number(saved.at("player_correction_packets"));
    responses.inventory_updates = unsigned_number(saved.at("inventory_update_packets"));
    responses.disconnect_packets = unsigned_number(saved.at("disconnect_packets"));
    responses.session_closed = boolean_value(saved.at("session_closed_in_window"));

    const auto& packets = saved.at("packets");

    check(packets.is_array() && packets.size() <= MAXIMUM_TEST_RUN_RESPONSES, "Too many retained responses.");

    for (const auto& packet : packets) {
        PacketTestRunResponse response{};
        response.sequence = unsigned_number(packet.at("sequence"));
        response.timestamp_unix_us = timestamp_value(packet.at("timestamp_unix_us"));
        response.after_write_us = unsigned_number(packet.at("after_write_us"));
        response.context = read_context(packet.at("context"));
        response.packet = read_packet(packet.at("packet_id"), packet.at("retained_payload_hex"), MAXIMUM_TEST_RUN_RESPONSE_PAYLOAD);
        response.payload_size = static_cast<size_t>(unsigned_number(packet.at("payload_size"), numeric_limits<size_t>::max()));
        response.payload_truncated = boolean_value(packet.at("payload_truncated"));
        response.validation_failed = boolean_value(packet.at("typed_decode_failed"));
        response.kind = packet_test_run_response_kind(response.packet, response.context);

        responses.retained_bytes += response.packet.payload.size();
        responses.packets.push_back(std::move(response));
    }

    return responses;
}

expected<string, string> read_file(const path& file, size_t maximum) {
    if (file.empty() || file.native().size() > MAXIMUM_TEST_RUN_PATH_CHARACTERS) {
        return unexpected("Choose a nonempty test results path of at most 4096 characters.");
    }

    return read_bounded_file(file, maximum, "Choose a readable regular file. Directories, pipes and devices are unsupported.");
}

}

expected<string, string> serialize_packet_test_run_settings(const PacketTestRunSettings& settings) {
    const auto recipe = parse_packet_variation_settings(packet_variation_settings_text(settings.recipe));
    const auto options = validate_packet_test_run_options(settings.options);

    if (!recipe || !options) {
        return unexpected(!recipe ? recipe.error() : options.error());
    }

    const string text = settings_json(*recipe, settings.options).dump(2) + '\n';

    if (text.size() > MAXIMUM_TEST_RUN_SETTINGS_BYTES) {
        return unexpected("Test settings exceed 64 KiB.");
    }

    return text;
}

expected<PacketTestRunSettings, string> parse_packet_test_run_settings(string_view text) {
    try {
        const auto saved = bounded_json(text, MAXIMUM_TEST_RUN_SETTINGS_BYTES);

        check(unsigned_number(saved.at("schema_version")) == 1 && saved.at("kind") == "m1tmc_campaign_settings", "Unsupported test settings format. Choose version 1.");

        const auto recipe = parse_packet_variation_settings(text_value(saved.at("recipe"), MAXIMUM_VARIATION_RECIPE_CHARACTERS));

        check(recipe.has_value(), recipe ? "" : recipe.error());

        PacketTestRunSettings settings{*recipe, read_options(saved.at("options"))};

        check(settings_json(settings.recipe, settings.options) == saved, "Test settings contain inconsistent or unknown fields.");

        return settings;
    } catch (const json::exception&) {
        return unexpected("Invalid test settings. Choose a complete test settings file.");
    } catch (const std::exception& error) {
        return unexpected("Invalid test settings: " + string(error.what()));
    }
}

expected<PacketTestRunSettings, string> load_packet_test_run_settings(const path& file) {
    const auto text = read_file(file, MAXIMUM_TEST_RUN_SETTINGS_BYTES);
    return text ? parse_packet_test_run_settings(*text) : unexpected(text.error());
}

expected<void, string> save_packet_test_run_settings(const path& file, const PacketTestRunSettings& settings) {
    const auto text = serialize_packet_test_run_settings(settings);

    if (!text) {
        return unexpected(text.error());
    }

    if (file.empty() || file.native().size() > MAXIMUM_TEST_RUN_PATH_CHARACTERS) {
        return unexpected("Choose a nonempty settings path of at most 4096 characters.");
    }

    return save_new_file(file, *text);
}

expected<string, string> serialize_packet_test_run_evidence(const PacketTestRunSnapshot& test_run) {
    try {
        string text = test_results_json(test_run).dump(2) + '\n';

        check(text.size() <= MAXIMUM_TEST_RUN_EVIDENCE_BYTES, "Test results exceeds 4 MiB.");

        return text;
    } catch (const std::exception& error) {
        return unexpected(error.what());
    }
}

expected<void, string> save_packet_test_run_evidence(const path& file, const PacketTestRunSnapshot& test_run) {
    const auto text = serialize_packet_test_run_evidence(test_run);

    if (!text) {
        return unexpected(text.error());
    }

    if (file.empty() || file.native().size() > MAXIMUM_TEST_RUN_PATH_CHARACTERS) {
        return unexpected("Choose a nonempty evidence path of at most 4096 characters.");
    }

    return save_new_file(file, *text);
}

expected<PacketTestRunSnapshot, string> parse_packet_test_run_evidence(string_view text) {
    try {
        const auto saved = bounded_json(text, MAXIMUM_TEST_RUN_EVIDENCE_BYTES);
        const auto version = unsigned_number(saved.at("schema_version"));

        check(version == TEST_RESULTS_SCHEMA_VERSION && saved.at("kind") == "m1tmc_campaign_evidence", "Unsupported test results format. Choose a compatible export.");

        check(
            saved.at("observation_point") == "original_server_packets_after_confirmed_socket_write" &&
            saved.at("causal_attribution") == false &&
            saved.at("minecraft_acceptance_confirmed") == false,
            "Unsupported evidence attribution claims."
        );

        PacketTestRunSnapshot test_run;
        test_run.run_id = unsigned_number(saved.at("run_id"));
        test_run.session = unsigned_number(saved.at("session"));
        test_run.batch_id = text_value(saved.at("batch_id"), MAXIMUM_TEST_RUN_BATCH_ID_CHARACTERS);

        if (!saved.at("capture_session_id").is_null()) {
            test_run.capture_session_id = text_value(saved.at("capture_session_id"), MAXIMUM_TEST_RUN_CAPTURE_ID_CHARACTERS);
        }

        test_run.source_sequence = unsigned_number(saved.at("source_sequence"));
        test_run.context = read_context(saved.at("context"));
        test_run.status = read_status(saved.at("status"));
        test_run.message = text_value(saved.at("message"), MAXIMUM_TEST_RUN_MESSAGE_CHARACTERS);
        test_run.session_closed = boolean_value(saved.at("session_closed"));
        test_run.session_closed_timestamp_unix_us = timestamp_value(saved.at("session_closed_at_unix_us"));
        test_run.options = read_options(saved.at("options"));

        const auto& cases = saved.at("cases");

        check(cases.is_array() && cases.size() <= MAXIMUM_VARIATION_CASES, "Too many saved cases.");

        for (const auto& value : cases) {
            PacketTestRunCase item{};
            item.index = static_cast<size_t>(unsigned_number(value.at("index"), MAXIMUM_VARIATION_CASES));
            item.status = read_case_status(value.at("status"));

            if (!value.at("send_sequence").is_null()) {
                item.send_sequence = unsigned_number(value.at("send_sequence"));
            }

            if (!value.at("candidate_packet_id").is_null()) {
                item.packet = read_packet(value.at("candidate_packet_id"), value.at("candidate_payload_hex"), MAXIMUM_VARIATION_PAYLOAD);
            }

            item.written_timestamp_unix_us = timestamp_value(value.at("written_at_unix_us"));
            item.error = text_value(value.at("error"), MAXIMUM_TEST_RUN_MESSAGE_CHARACTERS);
            item.responses = read_responses(value.at("responses"));

            test_run.cases.push_back(std::move(item));
        }

        check(test_results_json(test_run) == saved, "Test results contains inconsistent or unknown fields.");

        return test_run;
    } catch (const json::exception&) {
        return unexpected("Invalid test results. Choose a complete test results file.");
    } catch (const std::exception& error) {
        return unexpected("Invalid test results: " + string(error.what()));
    }
}

expected<PacketTestRunSnapshot, string> load_packet_test_run_evidence(const path& file) {
    const auto text = read_file(file, MAXIMUM_TEST_RUN_EVIDENCE_BYTES);
    return text ? parse_packet_test_run_evidence(*text) : unexpected(text.error());
}

expected<SavedPacketInvestigation, string> load_packet_investigation(const path& file) {
    const auto text = read_file(file, MAXIMUM_TEST_RUN_EVIDENCE_BYTES);

    if (!text) {
        return unexpected(text.error());
    }

    auto run = parse_packet_test_run_evidence(*text);

    if (run) {
        return SavedPacketInvestigation{std::move(*run)};
    }

    auto settings = parse_packet_test_run_settings(*text);

    if (settings) {
        return SavedPacketInvestigation{std::move(*settings)};
    }

    auto variants = parse_packet_variants(*text);

    if (variants) {
        return SavedPacketInvestigation{std::move(*variants)};
    }

    return unexpected("Cannot open saved results, settings or variants. " + run.error() + " Settings: " + settings.error() + " Variants: " + variants.error());
}

}
