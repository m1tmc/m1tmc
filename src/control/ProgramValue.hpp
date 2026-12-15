// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"
#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct ProgramWork;
struct CaptureRecord;
struct PacketField;
struct EntityRecord;

inline constexpr std::int64_t MAXIMUM_EXACT_DECIMAL = 9007199254740991LL;
inline constexpr std::size_t MAXIMUM_NATIVE_STRING_BYTES = 4096;
inline constexpr std::size_t MAXIMUM_COLLECTION_ENTRIES = 1024;
inline constexpr std::size_t MAXIMUM_NATIVE_VALUE_NODES = 65536;
inline constexpr std::size_t MAXIMUM_NATIVE_VALUE_DEPTH = 32;
inline constexpr std::size_t MAXIMUM_NATIVE_BYTE_VALUE_BYTES = 4 * 1024;

using ProgramInputs = std::map<std::string, nlohmann::json>;

using ProgramInputObserver = std::function<void(const std::string&, const nlohmann::json&, const std::expected<nlohmann::json, std::string>&)>;
using ProgramFunctionCall = std::function<std::expected<nlohmann::json, std::string>(const std::string&, nlohmann::json)>;
using ProgramEntityReader = std::function<std::expected<nlohmann::json, std::string>(const nlohmann::json&)>;

struct ProgramEvaluation {
    struct Call {
        const nlohmann::json* expression;
        nlohmann::json arguments;
    };

    struct Operand {
        const nlohmann::json* expression;
        std::expected<nlohmann::json, std::string> result;
        bool returned = false;
    };

    std::vector<Operand> completed;
    std::size_t cursor = 0;
};

std::expected<void, std::string> validate_program_native_value(const nlohmann::json& value);
bool program_list_literal(const nlohmann::json& value);
std::string program_input_type(const nlohmann::json& value);
bool program_input_matches(const nlohmann::json& value, std::string_view type);
std::expected<std::string, std::string> program_collection_type(std::string_view operation, std::string_view input_type, std::string_view value_type);
std::expected<nlohmann::json, std::string> program_input_placeholder(std::string_view type);

std::expected<nlohmann::json, std::string> program_packet_value(const PlayPacketEvent& event);
std::expected<nlohmann::json, std::string> program_packet_value(const CaptureRecord& record);
std::expected<nlohmann::json, std::string> program_packet_field_value(const MinecraftPacket& packet, const PacketField& field);

bool program_operation_unary(std::string_view operation);
bool program_input_requires_live_state(const nlohmann::json& expression);

bool program_entity_reference(const nlohmann::json& value);
std::expected<nlohmann::json, std::string> program_entity_value(const EntityRecord& entity);

std::expected<std::string, std::string> program_operation_type(std::string_view operation, std::string_view input_type);
std::expected<nlohmann::json, std::string> evaluate_program_input(const nlohmann::json& expression, const ProgramInputs& inputs = {}, bool validate_only = false, const ProgramInputObserver& observer = {}, const ProgramEntityReader& entity_reader = {}, const ProgramFunctionCall& invoke = {}, ProgramEvaluation* progress = nullptr, ProgramWork* work = nullptr);

std::expected<nlohmann::json, std::string> program_numeric_operation(std::string_view operation, const nlohmann::json& left, const nlohmann::json& right);
std::string program_number_text(const nlohmann::json& number);
bool program_name(std::string_view name);
std::expected<nlohmann::json, std::string> capture_program_value(const MinecraftPacket& packet, const PacketContext& context, std::string_view path);
std::string format_program_value(double value);

}
