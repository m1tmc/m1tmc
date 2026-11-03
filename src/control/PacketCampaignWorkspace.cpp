// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaignWorkspace.hpp"

#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketMutationArchive.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::expected;
using std::ifstream;
using std::int32_t;
using std::int64_t;
using std::ios;
using std::map;
using std::move;
using std::numeric_limits;
using std::ofstream;
using std::optional;
using std::runtime_error;
using std::set;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_WORKSPACE_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_CAMPAIGN_JSON_DEPTH = 16;
constexpr size_t MAXIMUM_CAMPAIGN_JSON_NODES = 100'000;
constexpr size_t MAXIMUM_CAMPAIGN_MESSAGE_CHARACTERS = 512;
constexpr size_t MAXIMUM_CAMPAIGN_CAPTURE_ID_CHARACTERS = 256;
constexpr size_t MAXIMUM_CAMPAIGN_BATCH_ID_CHARACTERS = 64;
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

string text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected text.");
    const auto text = value.get<string>();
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
    size_t nodes = 0;
    map<int, set<string>> keys;
    const auto limit = [&nodes, &keys](int depth, json::parse_event_t event, json& value) {
        check(depth >= 0 && static_cast<size_t>(depth) <= MAXIMUM_CAMPAIGN_JSON_DEPTH && ++nodes <= MAXIMUM_CAMPAIGN_JSON_NODES,
            "JSON exceeds its depth or node limit.");
        if (event == json::parse_event_t::object_start) {
            keys[depth + 1].clear();
        } else if (event == json::parse_event_t::key) {
            check(keys[depth].insert(value.get<string>()).second, "Duplicate JSON field.");
        }
        return true;
    };
    return json::parse(text, limit);
}

PacketCampaignOptions read_options(const json& saved) {
    PacketCampaignOptions options;
    options.first_case = static_cast<size_t>(unsigned_number(saved.at("first_case"), MAXIMUM_MUTATION_CASES));
    options.last_case = static_cast<size_t>(unsigned_number(saved.at("last_case"), MAXIMUM_MUTATION_CASES));
    options.delay_ms = unsigned_number(saved.at("delay_ms"), MAXIMUM_CAMPAIGN_DELAY_MS);
    options.write_timeout_ms = unsigned_number(saved.at("write_timeout_ms"), MAXIMUM_CAMPAIGN_WRITE_TIMEOUT_MS);
    options.response_ms = unsigned_number(saved.at("response_ms"), MAXIMUM_CAMPAIGN_RESPONSE_MS);
    const auto valid = validate_packet_campaign_options(options);
    check(valid.has_value(), valid ? "" : valid.error());
    return options;
}

PacketContext read_context(const json& saved) {
    const auto protocol = static_cast<int32_t>(unsigned_number(saved.at("protocol"), numeric_limits<int32_t>::max()));
    check(is_supported_interception_protocol(protocol) && saved.at("state") == "play", "Unsupported campaign protocol or state.");
    const string direction = text_value(saved.at("direction"), 3);
    check(direction == "c2s" || direction == "s2c", "Invalid packet direction.");
    return {protocol, ProtocolState::Play, direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient};
}

MinecraftPacket read_packet(const json& identifier, const json& payload, size_t maximum) {
    const string hex = text_value(payload, maximum * 2);
    const auto bytes = parse_packet_hex(hex);
    check(bytes.has_value() && encode_packet_hex(*bytes) == hex, "Payload must contain canonical hexadecimal byte pairs.");
    return {static_cast<int32_t>(unsigned_number(identifier, numeric_limits<int32_t>::max())), *bytes};
}

PacketCampaignStatus read_status(const json& value) {
    const auto name = text_value(value, 16);
    for (auto status : {PacketCampaignStatus::Running, PacketCampaignStatus::Stopping, PacketCampaignStatus::Completed, PacketCampaignStatus::Stopped,
             PacketCampaignStatus::Failed}) {
        if (name == packet_campaign_status_name(status)) {
            return status;
        }
    }
    throw runtime_error("Invalid saved campaign status.");
}

PacketCampaignCaseStatus read_case_status(const json& value) {
    const auto name = text_value(value, 16);
    for (auto status : {PacketCampaignCaseStatus::Pending, PacketCampaignCaseStatus::Queued, PacketCampaignCaseStatus::Written,
             PacketCampaignCaseStatus::Skipped, PacketCampaignCaseStatus::Failed, PacketCampaignCaseStatus::Cancelled, PacketCampaignCaseStatus::Unconfirmed}) {
        if (name == packet_campaign_case_status_name(status)) {
            return status;
        }
    }
    throw runtime_error("Invalid saved case status.");
}

PacketCampaignResponses read_responses(const json& saved, const PacketCampaignOptions& options) {
    PacketCampaignResponses responses;
    const auto window = text_value(saved.at("window"), 16);
    bool window_found = false;
    for (auto status : {PacketCampaignWindowStatus::NotStarted, PacketCampaignWindowStatus::Disabled, PacketCampaignWindowStatus::Open,
             PacketCampaignWindowStatus::Completed, PacketCampaignWindowStatus::Interrupted}) {
        if (window == packet_campaign_window_name(status)) {
            responses.status = status;
            window_found = true;
        }
    }
    check(window_found, "Invalid response window status.");
    responses.elapsed_us = unsigned_number(saved.at("elapsed_us"), options.response_ms * MICROSECONDS_PER_MILLISECOND);
    responses.observed_packets = unsigned_number(saved.at("observed_packets"));
    responses.omitted_packets = unsigned_number(saved.at("omitted_packets"));
    responses.player_corrections = unsigned_number(saved.at("player_correction_packets"));
    responses.inventory_updates = unsigned_number(saved.at("inventory_update_packets"));
    responses.disconnect_packets = unsigned_number(saved.at("disconnect_packets"));
    responses.session_closed = boolean_value(saved.at("session_closed_in_window"));
    const auto& packets = saved.at("packets");
    check(packets.is_array() && packets.size() <= MAXIMUM_CAMPAIGN_RESPONSES, "Too many retained responses.");
    uint64_t previous_sequence = 0;
    uint64_t retained_corrections = 0;
    uint64_t retained_inventory = 0;
    uint64_t retained_disconnects = 0;
    for (const auto& packet : packets) {
        PacketCampaignResponse response{};
        response.kind = PacketCampaignResponseKind::Other;
        response.sequence = unsigned_number(packet.at("sequence"));
        check(response.sequence > previous_sequence, "Response sequence numbers must increase.");
        previous_sequence = response.sequence;
        response.timestamp_unix_us = timestamp_value(packet.at("timestamp_unix_us"));
        response.after_write_us = unsigned_number(packet.at("after_write_us"), responses.elapsed_us);
        response.context = read_context(packet.at("context"));
        response.packet = read_packet(packet.at("packet_id"), packet.at("retained_payload_hex"), MAXIMUM_CAMPAIGN_RESPONSE_PAYLOAD);
        response.payload_size = static_cast<size_t>(unsigned_number(packet.at("payload_size"), numeric_limits<size_t>::max()));
        response.payload_truncated = boolean_value(packet.at("payload_truncated"));
        response.validation_failed = boolean_value(packet.at("typed_decode_failed"));
        const auto kind_name = text_value(packet.at("kind"), 32);
        bool kind_found = false;
        for (auto kind : {PacketCampaignResponseKind::Other, PacketCampaignResponseKind::PlayerCorrection, PacketCampaignResponseKind::InventoryUpdate,
                 PacketCampaignResponseKind::Disconnect}) {
            if (kind_name == packet_campaign_response_name(kind)) {
                response.kind = kind;
                kind_found = true;
            }
        }
        check(kind_found, "Invalid response packet kind.");
        retained_corrections += response.kind == PacketCampaignResponseKind::PlayerCorrection;
        retained_inventory += response.kind == PacketCampaignResponseKind::InventoryUpdate;
        retained_disconnects += response.kind == PacketCampaignResponseKind::Disconnect;
        responses.retained_bytes += response.packet.payload.size();
        check(responses.retained_bytes <= MAXIMUM_CAMPAIGN_RESPONSE_BYTES, "Response bytes exceed their retention limit.");
        responses.packets.push_back(move(response));
    }
    check(responses.player_corrections >= retained_corrections && responses.inventory_updates >= retained_inventory &&
            responses.disconnect_packets >= retained_disconnects,
        "Observation totals omit retained packet kinds.");
    return responses;
}

expected<string, string> read_file(const path& file, size_t maximum) {
    if (file.empty() || file.native().size() > MAXIMUM_WORKSPACE_PATH_CHARACTERS || file.native().find(path::value_type{}) != path::string_type::npos) {
        return unexpected("Choose a nonempty campaign path of at most 4096 characters.");
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::status(file, error))) {
        return unexpected("Choose an available regular saved file, not a directory, pipe or device.");
    }
    ifstream input(file, ios::binary);
    if (!input) {
        return unexpected("Could not open the campaign file.");
    }
    string text;
    array<char, 8192> buffer{};
    while (input) {
        input.read(buffer.data(), buffer.size());
        const size_t count = static_cast<size_t>(input.gcount());
        if (count > maximum - text.size()) {
            return unexpected("Campaign file exceeds its size limit.");
        }
        text.append(buffer.data(), count);
    }
    if (!input.eof()) {
        return unexpected("Could not read the campaign file.");
    }
    return text;
}

string options_text(const PacketCampaignOptions& options) {
    return to_string(options.first_case) + ".." + to_string(options.last_case) + " | delay " + to_string(options.delay_ms) + " ms | response " +
        to_string(options.response_ms) + " ms | write timeout " + to_string(options.write_timeout_ms) + " ms";
}

const PacketCampaignCase* find_case(const PacketCampaignSnapshot& campaign, size_t index) {
    for (const auto& item : campaign.cases) {
        if (item.index == index) {
            return &item;
        }
    }
    return nullptr;
}

}

expected<string, string> serialize_packet_campaign_settings(const PacketCampaignSettings& settings) {
    const auto recipe = parse_packet_mutation_recipe(packet_mutation_recipe_text(settings.recipe));
    const auto options = validate_packet_campaign_options(settings.options);
    if (!recipe || !options) {
        return unexpected(!recipe ? recipe.error() : options.error());
    }
    const auto& timing = settings.options;
    json saved{{"schema_version", 1}, {"kind", "m1tmc_campaign_settings"}, {"recipe", packet_mutation_recipe_text(*recipe)},
        {"options",
            {{"first_case", timing.first_case}, {"last_case", timing.last_case}, {"delay_ms", timing.delay_ms}, {"write_timeout_ms", timing.write_timeout_ms},
                {"response_ms", timing.response_ms}}}};
    const string text = saved.dump(2) + '\n';
    if (text.size() > MAXIMUM_CAMPAIGN_SETTINGS_BYTES) {
        return unexpected("Campaign settings exceed 64 KiB.");
    }
    return text;
}

expected<PacketCampaignSettings, string> parse_packet_campaign_settings(string_view text) {
    try {
        const auto saved = bounded_json(text, MAXIMUM_CAMPAIGN_SETTINGS_BYTES);
        check(unsigned_number(saved.at("schema_version"), 1) == 1 && saved.at("kind") == "m1tmc_campaign_settings", "Unsupported campaign settings format.");
        const auto recipe = parse_packet_mutation_recipe(text_value(saved.at("recipe"), MAXIMUM_MUTATION_RECIPE_CHARACTERS));
        check(recipe.has_value(), recipe ? "" : recipe.error());
        PacketCampaignSettings settings{*recipe, read_options(saved.at("options"))};
        const auto canonical = serialize_packet_campaign_settings(settings);
        check(canonical && json::parse(*canonical) == saved, "Campaign settings contain inconsistent or unknown fields.");
        return settings;
    } catch (const std::exception& error) {
        return unexpected("Invalid campaign settings: " + string(error.what()));
    }
}

expected<PacketCampaignSettings, string> load_packet_campaign_settings(const path& file) {
    const auto text = read_file(file, MAXIMUM_CAMPAIGN_SETTINGS_BYTES);
    return text ? parse_packet_campaign_settings(*text) : unexpected(text.error());
}

expected<void, string> save_packet_campaign_settings(const path& file, const PacketCampaignSettings& settings) {
    const auto text = serialize_packet_campaign_settings(settings);
    if (!text) {
        return unexpected(text.error());
    }
    if (file.empty() || file.native().size() > MAXIMUM_WORKSPACE_PATH_CHARACTERS || file.native().find(path::value_type{}) != path::string_type::npos) {
        return unexpected("Choose a nonempty settings path of at most 4096 characters.");
    }
    ofstream output(file, ios::binary | ios::out | ios::noreplace);
    if (!output) {
        return unexpected("Could not create settings. Choose a writable path that does not already exist.");
    }
    output.write(text->data(), static_cast<std::streamsize>(text->size()));
    output.close();
    if (!output) {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        return unexpected("Could not finish writing campaign settings.");
    }
    return {};
}

expected<PacketCampaignSnapshot, string> parse_packet_campaign_evidence(string_view text) {
    try {
        const auto saved = bounded_json(text, MAXIMUM_CAMPAIGN_EVIDENCE_BYTES);
        check(unsigned_number(saved.at("schema_version"), 1) == 1 && saved.at("kind") == "m1tmc_campaign_evidence", "Unsupported campaign evidence format.");
        check(saved.at("observation_point") == "original_server_packets_after_confirmed_socket_write" && saved.at("causal_attribution") == false &&
                saved.at("minecraft_acceptance_confirmed") == false,
            "Unsupported evidence attribution claims.");
        PacketCampaignSnapshot campaign;
        campaign.run_id = unsigned_number(saved.at("run_id"));
        campaign.session = unsigned_number(saved.at("session"));
        campaign.batch_id = text_value(saved.at("batch_id"), MAXIMUM_CAMPAIGN_BATCH_ID_CHARACTERS);
        if (!saved.at("capture_session_id").is_null()) {
            campaign.capture_session_id = text_value(saved.at("capture_session_id"), MAXIMUM_CAMPAIGN_CAPTURE_ID_CHARACTERS);
        }
        campaign.source_sequence = unsigned_number(saved.at("source_sequence"));
        campaign.context = read_context(saved.at("context"));
        campaign.status = read_status(saved.at("status"));
        campaign.message = text_value(saved.at("message"), MAXIMUM_CAMPAIGN_MESSAGE_CHARACTERS);
        campaign.session_closed = boolean_value(saved.at("session_closed"));
        campaign.session_closed_timestamp_unix_us = timestamp_value(saved.at("session_closed_at_unix_us"));
        campaign.options = read_options(saved.at("options"));
        const auto& cases = saved.at("cases");
        check(cases.is_array() && cases.size() == campaign.options.last_case - campaign.options.first_case + 1, "Saved case range is incomplete.");
        size_t next_index = campaign.options.first_case;
        for (const auto& value : cases) {
            PacketCampaignCase item{};
            item.index = static_cast<size_t>(unsigned_number(value.at("index"), MAXIMUM_MUTATION_CASES));
            check(item.index == next_index++, "Saved case indices disagree with the selected range.");
            item.status = read_case_status(value.at("status"));
            if (!value.at("send_sequence").is_null()) {
                item.send_sequence = unsigned_number(value.at("send_sequence"));
                check(*item.send_sequence > 0, "Send sequence must be positive.");
            }
            if (!value.at("candidate_packet_id").is_null()) {
                item.packet = read_packet(value.at("candidate_packet_id"), value.at("candidate_payload_hex"), MAXIMUM_MUTATION_PAYLOAD);
            }
            item.written_timestamp_unix_us = timestamp_value(value.at("written_at_unix_us"));
            item.error = text_value(value.at("error"), MAXIMUM_CAMPAIGN_MESSAGE_CHARACTERS);
            item.responses = read_responses(value.at("responses"), campaign.options);
            const auto window = item.responses.status;
            const bool observing = window == PacketCampaignWindowStatus::Open || window == PacketCampaignWindowStatus::Completed ||
                window == PacketCampaignWindowStatus::Interrupted;
            check(!observing || (item.status == PacketCampaignCaseStatus::Written && campaign.options.response_ms > 0),
                "Response windows require a confirmed write and positive duration.");
            check(window != PacketCampaignWindowStatus::Disabled || campaign.options.response_ms == 0, "Disabled window disagrees with its timing settings.");
            check(observing || (item.responses.observed_packets == 0 && item.responses.elapsed_us == 0 && !item.responses.session_closed),
                "An unopened window cannot contain observations.");
            check(item.responses.packets.size() == std::min<uint64_t>(item.responses.observed_packets, MAXIMUM_CAMPAIGN_RESPONSES),
                "Retained packet count disagrees with the retention policy.");
            check(!item.responses.session_closed || campaign.session_closed, "Window closure requires a recorded session closure.");
            for (const auto& response : item.responses.packets) {
                check(item.status == PacketCampaignCaseStatus::Written && item.send_sequence && response.sequence > *item.send_sequence,
                    "Responses require a preceding confirmed write.");
            }
            campaign.cases.push_back(move(item));
        }
        const auto canonical = serialize_packet_campaign_evidence(campaign);
        check(canonical.has_value(), canonical ? "" : canonical.error());
        check(json::parse(*canonical) == saved, "Campaign evidence contains inconsistent or unknown fields.");
        return campaign;
    } catch (const std::exception& error) {
        return unexpected("Invalid campaign evidence: " + string(error.what()));
    }
}

expected<PacketCampaignSnapshot, string> load_packet_campaign_evidence(const path& file) {
    const auto text = read_file(file, MAXIMUM_CAMPAIGN_EVIDENCE_BYTES);
    return text ? parse_packet_campaign_evidence(*text) : unexpected(text.error());
}

expected<SavedPacketInvestigation, string> load_packet_investigation(const path& file) {
    const auto text = read_file(file, MAXIMUM_CAMPAIGN_EVIDENCE_BYTES);
    if (!text) {
        return unexpected(text.error());
    }
    auto run = parse_packet_campaign_evidence(*text);
    if (run) {
        return SavedPacketInvestigation{move(*run)};
    }
    auto settings = parse_packet_campaign_settings(*text);
    if (settings) {
        return SavedPacketInvestigation{move(*settings)};
    }
    auto variants = parse_packet_mutations(*text);
    if (variants) {
        return SavedPacketInvestigation{move(*variants)};
    }
    return unexpected("Cannot open saved results, settings or variants. " + run.error() + " Settings: " + settings.error() + " Variants: " + variants.error());
}

string describe_packet_campaign(const PacketCampaignSnapshot& campaign, optional<size_t> case_index) {
    string text = "Saved campaign " + to_string(campaign.run_id) + " | " + string(packet_campaign_status_name(campaign.status)) + " at save time\n" +
        "Session " + to_string(campaign.session) + " | capture " + (campaign.capture_session_id.empty() ? "unknown" : campaign.capture_session_id) +
        " | batch " + campaign.batch_id + " | source #" + to_string(campaign.source_sequence) + "\n" + options_text(campaign.options) + "\n" +
        "Read-only evidence. Timing does not prove causation or Minecraft acceptance.\n";
    if (campaign.session_closed) {
        text += "Session closure recorded.\n";
    }
    for (const auto& item : campaign.cases) {
        if (case_index && *case_index != item.index) {
            continue;
        }
        text += "\nCase " + to_string(item.index) + " | " + string(packet_campaign_case_status_name(item.status)) + "\n" +
            (item.send_sequence ? "Send sequence #" + to_string(*item.send_sequence) + "\n" : "") + (item.error.empty() ? "" : item.error + "\n") +
            describe_campaign_responses(item.responses);
        if (case_index && item.packet) {
            text += "Candidate:\n" + describe_packet(*item.packet, campaign.context);
        }
    }
    return text;
}

string describe_packet_campaign_comparison(const PacketCampaignSnapshot& before, const PacketCampaignSnapshot& after) {
    const bool same_context = before.context.protocol_version == after.context.protocol_version && before.context.state == after.context.state &&
        before.context.direction == after.context.direction;
    const bool same_timing = before.options.delay_ms == after.options.delay_ms && before.options.response_ms == after.options.response_ms &&
        before.options.write_timeout_ms == after.options.write_timeout_ms;
    string text = "Campaign comparison | before " + to_string(before.run_id) + " | after " + to_string(after.run_id) +
        "\n"
        "Cases are aligned by index; candidate bytes and context are checked separately.\n" +
        string(same_context ? "Protocol context matches.\n" : "Protocol context differs; candidates are not equivalent.\n") +
        string(same_timing ? "Timing settings match.\n" : "Timing settings differ; observation counts cover different windows or pacing.\n") +
        "Before: " + options_text(before.options) + "\nAfter: " + options_text(after.options) + "\n" + "Before source: session " + to_string(before.session) +
        " | capture " + (before.capture_session_id.empty() ? "unknown" : before.capture_session_id) + " | source #" + to_string(before.source_sequence) + "\n" +
        "After source: session " + to_string(after.session) + " | capture " + (after.capture_session_id.empty() ? "unknown" : after.capture_session_id) +
        " | source #" + to_string(after.source_sequence) + "\n" + "Run status: " + string(packet_campaign_status_name(before.status)) + " -> " +
        string(packet_campaign_status_name(after.status)) + "\n" + "Session closed: " + string(before.session_closed ? "yes" : "no") + " -> " +
        string(after.session_closed ? "yes" : "no") + "\n" +
        "Each file keeps its own session, source and sequence numbers. A quiet window does not establish acceptance.\n";
    if (before.batch_id != after.batch_id) {
        text += "Batch identities differ; compare candidate bytes for each case.\n";
    }
    for (size_t index = 1; index <= MAXIMUM_MUTATION_CASES; ++index) {
        const auto left = find_case(before, index);
        const auto right = find_case(after, index);
        if (!left && !right) {
            continue;
        }
        text += "\nCase " + to_string(index) + "\n";
        if (!left || !right) {
            text += left ? "Only present before.\n" : "Only present after.\n";
            continue;
        }
        const bool same_candidate = same_context && left->packet && right->packet && left->packet->identifier == right->packet->identifier &&
            left->packet->payload == right->packet->payload;
        text += same_candidate ? "Candidate bytes and context match.\n" : "Candidate differs or is unavailable; these are not equivalent inputs.\n";
        text +=
            "Write status: " + string(packet_campaign_case_status_name(left->status)) + " -> " + string(packet_campaign_case_status_name(right->status)) + "\n";
        if (!left->error.empty() || !right->error.empty()) {
            text += "Before write message: " + left->error + "\nAfter write message: " + right->error + "\n";
        }
        text += "Before: " + describe_campaign_responses(left->responses) + "After: " + describe_campaign_responses(right->responses);
        const auto& left_packets = left->responses.packets;
        const auto& right_packets = right->responses.packets;
        for (size_t position = 0; position < std::max(left_packets.size(), right_packets.size()); ++position) {
            text += "Retained response " + to_string(position + 1) + " (arrival order only): ";
            if (position >= left_packets.size() || position >= right_packets.size()) {
                text += position < left_packets.size() ? "Only retained before.\n" : "Only retained after.\n";
                continue;
            }
            const auto& left_packet = left_packets[position];
            const auto& right_packet = right_packets[position];
            const bool same_packet = left_packet.packet.identifier == right_packet.packet.identifier &&
                left_packet.context.protocol_version == right_packet.context.protocol_version && left_packet.packet.payload == right_packet.packet.payload;
            if (left_packet.payload_truncated || right_packet.payload_truncated) {
                text += same_packet ? "Retained prefixes match; complete payload comparison unavailable.\n"
                                    : "Retained prefixes differ; complete payload comparison unavailable.\n";
            } else {
                text += same_packet ? "Complete retained packets match.\n" : "Complete retained packets differ.\n";
            }
            text += "Original payload sizes: " + to_string(left_packet.payload_size) + " -> " + to_string(right_packet.payload_size) + " bytes\n";
        }
    }
    text += "\nDifferences describe retained observations, not causal effects or server acceptance.\n";
    return text;
}

}
