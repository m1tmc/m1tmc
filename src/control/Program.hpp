// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ProgramValue.hpp"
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

enum class ProgramAction {
    Send,
    Packet,
    Set,
    SetValue,
    Capture,
    If,
    Else,
    Replace,
    CapturePacket,
    Wait,
    Await,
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
    Call,
    Return,
    Show,
    Minecraft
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

struct ProgramStep {
    ProgramAction action = ProgramAction::Send;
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
    bool recover_wait = false;
    std::optional<nlohmann::json> input = {};
    std::size_t maximum_items = 0;
    std::size_t scope_end = 0;
    std::optional<nlohmann::json> filter;
    bool tolerate_missing = false;
    std::vector<std::string> argument_order;
    bool newest_first = false;
};

struct ProgramRegion {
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

    bool operator==(const ProgramRegion&) const = default;
    bool contains(const std::array<double, 3>& position) const;
};

struct ProgramFunction {
    std::string name;
    std::vector<std::pair<std::string, std::string>> parameters;
    std::string result;
    std::vector<ProgramStep> steps;
};

enum class ProgramEventKind { Packet, Region, Entity, Timer, MenuClick };
enum class ProgramScheduling { Queue, Skip, Latest };

struct ProgramHandler {
    ProgramEventKind kind = ProgramEventKind::Packet;
    ProgramScheduling policy = ProgramScheduling::Queue;
    std::size_t line = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string name = "event";
    bool snapshot = false;
    std::optional<PacketDirection> direction;
    std::optional<std::int32_t> identifier;
    ProtocolState state = ProtocolState::Play;
    std::string field;
    std::optional<ProgramRegion> region;
    std::optional<nlohmann::json> target;
    std::optional<nlohmann::json> filter;
    std::uint64_t interval_ms = 0;
    std::uint64_t cooldown_ms = 0;
    std::size_t limit = 0;
    std::string menu;
};

struct Program {
    DatasetDefinitions datasets;
    WebhookRequirements webhooks;
    std::map<std::string, TemporalDefinition> temporal;
    std::vector<ProgramHandler> handlers;
    std::map<std::string, ProgramFunction> functions;
    std::int32_t protocol_version = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
    std::vector<ProgramStep> steps;
    std::size_t sends = 0;
    std::uint64_t duration_ms = 0;
    std::size_t execution_budget = DEFAULT_SCRIPT_EXECUTION_BUDGET;
    std::map<std::string, std::string> input_types;
    ProgramInputs input_defaults;

    const ProgramRegion* single_region() const {
        return handlers.size() == 1 && handlers.front().region ? &*handlers.front().region : nullptr;
    }
};

std::expected<ProgramRegion, std::string> parse_program_region(const nlohmann::json& value);
nlohmann::json program_region_value(const ProgramRegion& region);

std::expected<void, std::string> check_script_format(std::string_view source, std::string_view extension = {});
std::expected<Program, std::string> parse_program(std::string_view text);
std::expected<ProgramInputs, std::string> parse_program_inputs(std::string_view text);
std::expected<nlohmann::json, std::string> parse_program_default(std::string_view type, std::string_view text);
bool webhook_expression_allowed(const nlohmann::json& expression);
bool program_requires_session(const Program& script);
bool program_inputs_require_session(const ProgramInputs& inputs);
std::expected<void, std::string> validate_program_inputs(const Program& script, const ProgramInputs& inputs);
std::expected<Program, std::string> load_program(const std::filesystem::path& path);

}
