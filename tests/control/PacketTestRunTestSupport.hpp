// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "control/PacketVariation.hpp"

namespace m1tmc::test::test_results {

inline PacketVariationSource slot_variation_source() {
    return {
        1,
        81,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer},
        {v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {std::byte{0}, std::byte{2}}}
    };
}

}
