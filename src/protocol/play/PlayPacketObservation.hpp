#pragma once

#include "protocol/PacketDirection.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace m1tmc {

struct PlayPacketObservation {
    PacketDirection direction;
    std::int32_t identifier;
    std::optional<std::string_view> name;
    std::vector<std::byte> payload;
};

}
