// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"

#include <optional>
#include <string_view>

namespace m1tmc {

struct CustomPayloadSchema {
    std::string_view name;
    std::string_view layout;
};

std::optional<CustomPayloadSchema> custom_payload_schema(const PacketContext& context);
std::optional<std::string_view> find_custom_payload_schema(const PacketContext& context, std::string_view channel);

}
