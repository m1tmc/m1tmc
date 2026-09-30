#pragma once

#include "protocol/play/KeepAlivePacket.hpp"

#include <variant>

namespace m1tmc {

using TypedPlayPacket = std::variant<KeepAlivePacket>;

}
