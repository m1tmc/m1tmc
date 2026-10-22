#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/PacketContext.hpp"

#include <expected>
#include <functional>
#include <nlohmann/json.hpp>
#include <map>
#include <string>
#include <string_view>

namespace m1tmc {

struct CaptureRecord;
struct PacketField;

inline constexpr std::size_t MAXIMUM_COLLECTION_ENTRIES = 1024;
inline constexpr std::size_t MAXIMUM_NATIVE_BYTE_VALUE_BYTES = 4 * 1024;

bool experiment_list_literal(const nlohmann::json& value);

using ExperimentVariables = std::map<std::string, double>;
using ExperimentInputs = std::map<std::string, nlohmann::json>;

std::string experiment_input_type(const nlohmann::json& value);
bool experiment_input_matches(const nlohmann::json& value, std::string_view type);
std::expected<std::string, std::string> experiment_collection_type(std::string_view operation, std::string_view input_type, std::string_view value_type);
std::expected<nlohmann::json, std::string> experiment_input_placeholder(std::string_view type);
std::expected<nlohmann::json, std::string> experiment_packet_value(const PlayPacketEvent& event);
std::expected<nlohmann::json, std::string> experiment_packet_value(const CaptureRecord& record);
std::expected<nlohmann::json, std::string> experiment_packet_field_value(const MinecraftPacket& packet, const PacketField& field);

bool experiment_operation_unary(std::string_view operation);
std::expected<std::string, std::string> experiment_operation_type(std::string_view operation, std::string_view input_type);
using ExperimentInputObserver = std::function<void(const std::string&, const nlohmann::json&, const std::expected<nlohmann::json, std::string>&)>;
std::expected<nlohmann::json, std::string> evaluate_experiment_input(const nlohmann::json& expression, const ExperimentVariables& variables, bool validate_only = false, const ExperimentInputs& inputs = {}, const ExperimentInputObserver& observer = {});

bool experiment_name(std::string_view name);
std::expected<double, std::string> evaluate_experiment_value(std::string_view expression, const ExperimentVariables& variables, bool validate_only = false);
std::expected<double, std::string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, std::string_view path);
std::string format_experiment_value(double value);

}
