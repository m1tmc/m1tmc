#pragma once

#include "protocol/PacketContext.hpp"

#include <optional>
#include <string_view>

namespace m1tmc {

std::optional<std::string_view> find_custom_payload_schema(const PacketContext& context, std::string_view channel);

}
