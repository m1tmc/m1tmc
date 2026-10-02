#pragma once

#include "protocol/ProtocolState.hpp"

#include <cstdint>
#include <optional>

namespace m1tmc {

struct SessionSnapshot {
    std::uint64_t number;
    ProtocolState state;
    std::optional<std::int32_t> protocol;
    bool encrypted;
    bool ready;
};

}
