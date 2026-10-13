#pragma once

#include "protocol/PacketDirection.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class SchemaCoverage {
    Supported,
    Conditional,
    Gaps,
    Missing
};

struct PacketSchemaCoverage {
    PacketDirection direction;
    std::int32_t identifier;
    std::string name;
    SchemaCoverage status = SchemaCoverage::Missing;
    std::vector<std::string> reasons;
};

std::vector<PacketSchemaCoverage> audit_play_schema(std::int32_t protocol_version = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8);
std::string_view schema_coverage_name(SchemaCoverage status);
int run_protocol_coverage(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);

}
