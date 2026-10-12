#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <expected>
#include <map>
#include <string>
#include <string_view>

namespace m1tmc {

using ExperimentVariables = std::map<std::string, double>;

bool experiment_name(std::string_view name);
std::expected<double, std::string> evaluate_experiment_value(std::string_view expression, const ExperimentVariables& variables, bool validate_only = false);
std::expected<double, std::string> capture_experiment_value(const MinecraftPacket& packet, const PacketContext& context, std::string_view path);
std::string format_experiment_value(double value);

}
