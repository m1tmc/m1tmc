// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstdint>

namespace m1tmc {

enum class ClientTargetKind : std::uint32_t { Missing, Block, Entity };

struct ClientTarget {
    std::uint64_t world_sequence = 0;
    std::int32_t dimension = 0;
    std::int32_t player_id = 0;
    ClientTargetKind kind = ClientTargetKind::Missing;
    std::array<std::int32_t, 3> block{};
    std::int32_t entity_id = 0;
    std::array<double, 3> point{};
    std::uint64_t entity_lifetime = 0;
};

}
