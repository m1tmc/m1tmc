// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExperimentValue.hpp"
#include "control/ProgramData.hpp"
#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_SCRIPT_BYTES = 64 * 1024;
inline constexpr std::size_t MAXIMUM_PROGRAM_BYTES = 256 * 1024;
inline constexpr std::size_t MAXIMUM_SCRIPT_PACKET_BYTES = 4 * 1024;
inline constexpr std::size_t MAXIMUM_SCRIPT_INPUT_BYTES = 1024 * 1024;
inline constexpr std::size_t MAXIMUM_SCRIPT_STATEMENTS = 256;
inline constexpr std::size_t DEFAULT_SCRIPT_EXECUTION_BUDGET = 256;
inline constexpr std::size_t MAXIMUM_SCRIPT_EXECUTION_BUDGET = 16384;
inline constexpr unsigned MAXIMUM_SCRIPT_CALL_DEPTH = 8;
inline constexpr unsigned DEFAULT_SCRIPT_LOOP_ITEMS = 16;
inline constexpr unsigned MAXIMUM_SCRIPT_LOOP_ITEMS = 1024;
inline constexpr std::uint64_t SCRIPT_SEND_SPACING_MS = 100;
inline constexpr std::uint64_t MAXIMUM_SCRIPT_WAIT_MS = 10000;
inline constexpr std::uint64_t SCRIPT_JAVASCRIPT_TIMEOUT_MS = 5000;

enum class ExperimentAction {
    Send,
    Packet,
    Set,
    SetValue,
    Capture,
    Let,
    If,
    Else,
    Replace,
    CapturePacket,
    Wait,
    Await,
    JavaScript,
    Store,
    Repeat,
    ForEach,
    EndForEach,
    While,
    EndWhile,
    NetworkDelay,
    Break,
    Continue,
    Insert,
    Query,
    Temporal,
    Webhook,
    Return,
    Show
};

struct ExperimentArgument {
    std::string type;
    nlohmann::json expression;
};

struct ExperimentJavaScript {
    std::string function;
    std::map<std::string, ExperimentArgument> inputs;
    std::map<std::string, std::string> outputs;
    bool legacy_numeric = false;

    bool numeric_result() const {
        return outputs.size() == 1 && outputs.begin()->second == "number";
    }
};

struct TemporalDefinition {
    std::string operation;
    std::string type;
    std::size_t maximum_keys = 128;
    std::uint64_t expires_ms = 300000;
    std::uint64_t window_ms = 10000;
    std::size_t maximum_samples = 256;
    bool operator==(const TemporalDefinition&) const = default;
};

void validate_temporal_definition(const TemporalDefinition& definition);

struct ExperimentStep {
    ExperimentAction action = ExperimentAction::Send;
    std::string name;
    std::string expression;
    std::string field;
    std::size_t line = 0;
    std::size_t jump = 0;
    std::uint64_t wait_ms = 0;
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
    std::optional<std::uint64_t> await_ms;
    std::string condition;
    std::optional<ExperimentJavaScript> javascript = {};
    std::optional<nlohmann::json> input = {};
    std::size_t maximum_items = 0;
    bool initialize = false;
    std::size_t scope_end = 0;
    std::optional<nlohmann::json> filter;
    bool tolerate_missing = false;
    std::vector<std::string> argument_order;
};

struct ExperimentRegion {
    std::array<double, 3> minimum{};
    std::array<double, 3> maximum{};
    std::string dimension;
    bool entering = true;
    bool local_player = false;
    bool block_changes = false;
    std::string block_action = {};

    bool block_event() const {
        return block_changes || !block_action.empty();
    }

    bool operator==(const ExperimentRegion&) const = default;
    bool contains(const std::array<double, 3>& position) const;
};

struct ExperimentFunction {
    std::string name;
    std::vector<std::pair<std::string, std::string>> parameters;
    std::string result;
    std::vector<ExperimentStep> steps;
};

enum class ExperimentEventKind { Packet, Region, Entity, Timer };
enum class ExperimentScheduling { Queue, Skip, Latest };

struct ExperimentHandler {
    ExperimentEventKind kind = ExperimentEventKind::Packet;
    ExperimentScheduling policy = ExperimentScheduling::Queue;
    std::size_t line = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string name = "event";
    bool snapshot = false;
    std::optional<PacketDirection> direction;
    std::optional<std::int32_t> identifier;
    ProtocolState state = ProtocolState::Play;
    std::string field;
    std::optional<ExperimentRegion> region;
    std::optional<nlohmann::json> target;
    std::optional<nlohmann::json> filter;
    std::uint64_t interval_ms = 0;
    std::uint64_t cooldown_ms = 0;
    std::size_t limit = 0;
};

struct ExperimentScript {
    DatasetDefinitions datasets;
    WebhookRequirements webhooks;
    std::map<std::string, TemporalDefinition> temporal;
    std::vector<ExperimentHandler> handlers;
    std::map<std::string, ExperimentFunction> functions;
    std::int32_t protocol_version = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
    std::vector<ExperimentStep> steps;
    std::string event_input;
    std::optional<ExperimentRegion> region;
    std::size_t sends = 0;
    std::uint64_t duration_ms = 0;
    std::size_t execution_budget = DEFAULT_SCRIPT_EXECUTION_BUDGET;
    std::map<std::size_t, std::pair<std::string, nlohmann::json>> observations;
    std::map<std::string, std::string> input_types;
};

std::expected<ExperimentRegion, std::string> parse_experiment_region(const nlohmann::json& value);
nlohmann::json experiment_region_value(const ExperimentRegion& region);

std::expected<ExperimentScript, std::string> parse_experiment_script(std::string_view text);
std::expected<ExperimentInputs, std::string> parse_experiment_inputs(std::string_view text);
bool webhook_expression_allowed(const nlohmann::json& expression);
bool experiment_requires_session(const ExperimentScript& script);
bool experiment_inputs_require_session(const ExperimentInputs& inputs);
std::expected<void, std::string> validate_experiment_inputs(const ExperimentScript& script, const ExperimentInputs& inputs);
std::expected<ExperimentScript, std::string> load_experiment_script(const std::filesystem::path& path);

}
