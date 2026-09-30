#pragma once

#include "protocol/play/DifficultyPacket.hpp"
#include "protocol/play/HeldItemSlotPacket.hpp"
#include "protocol/play/KeepAlivePacket.hpp"

#include <variant>

namespace m1tmc {

using TypedPlayPacket = std::variant<KeepAlivePacket, DifficultyPacket, HeldItemSlotPacket>;

}
