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

struct ExperimentWork;
struct CaptureRecord;
struct PacketField;
struct EntityRecord;

inline constexpr std::int64_t MAXIMUM_EXACT_DECIMAL = 9007199254740991LL;
inline constexpr std::size_t MAXIMUM_NATIVE_STRING_BYTES = 4096;
inline constexpr std::size_t MAXIMUM_COLLECTION_ENTRIES = 1024;
inline constexpr std::size_t MAXIMUM_NATIVE_VALUE_NODES = 65536;
inline constexpr std::size_t MAXIMUM_NATIVE_VALUE_DEPTH = 32;
inline constexpr std::size_t MAXIMUM_NATIVE_BYTE_VALUE_BYTES = 4 * 1024;

using ExperimentVariables = std::map<std::string, nlohmann::json>;
using ExperimentInputs = std::map<std::string, nlohmann::json>;

using ExperimentInputObserver = std::function<void(const std::string&, const nlohmann::json&, const std::expected<nlohmann::json, std::string>&)>;
using ExperimentFunctionCall = std::function<std::expected<nlohmann::json, std::string>(const std::string&, nlohmann::json)>;
using ExperimentEntityReader = std::function<std::expected<nlohmann::json, std::string>(const nlohmann::json&)>;

struct ExperimentEvaluation {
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

std::expected<void, std::string> validate_experiment_native_value(const nlohmann::json& value);
bool experiment_list_literal(const nlohmann::json& value);
std::string experiment_input_type(const nlohmann::json& value);
bool experiment_input_matches(const nlohmann::json& value, std::string_view type);
std::expected<std::string, std::string> experiment_collection_type(std::string_view operation, std::string_view input_type, std::string_view value_type);
std::expected<nlohmann::json, std::string> experiment_input_placeholder(std::string_view type);

std::expected<nlohmann::json, std::string> experiment_packet_value(const PlayPacketEvent& event);
std::expected<nlohmann::json, std::string> experiment_packet_value(const CaptureRecord& record);
std::expected<nlohmann::json, std::string> experiment_packet_field_value(const MinecraftPacket& packet, const PacketField& field);

bool experiment_operation_unary(std::string_view operation);
bool experiment_input_requires_live_state(const nlohmann::json& expression);

bool experiment_entity_reference(const nlohmann::json& value);
std::expected<nlohmann::json, std::string> experiment_entity_value(const EntityRecord& entity);

std::expected<std::string, std::string> experiment_operation_type(std::string_view operation, std::string_view input_type);
std::expected<nlohmann::json, std::string> evaluate_experiment_input(const nlohmann::json& expression, const ExperimentVariables& variables, bool validate_only = false, const ExperimentInputs& inputs = {}, const ExperimentInputObserver& observer = {}, const ExperimentEntityReader& entity_reader = {}, const ExperimentFunctionCall& invoke = {}, ExperimentEvaluation* progress = nullptr, ExperimentWork* work = nullptr);

std::expected<nlohmann::json, std::string> experiment_numeric_operation(std::string_view operation, const nlohmann::json& left, const nlohmann::json& right);
std::string experiment_number_text(const nlohmann::json& number);
bool experiment_javascript_safe(const nlohmann::json& value);
bool experiment_name(std::string_view name);
std::expected<double, std::string> evaluate_experiment_value(std::string_view expression, const ExperimentVariables& variables, bool validate_only = false, ExperimentWork* work = nullptr);
std::expected<double, std::string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, std::string_view path);
std::string format_experiment_value(double value);

}
