// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "control/PacketMutation.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc::test::campaigns {

inline PacketMutationSource slot_mutation_source() {
    return {
        1,
        81,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer},
        {v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {std::byte{0}, std::byte{2}}}
    };
}

#ifdef M1TMC_TEST_TUI
inline bool contains(const std::vector<std::string>& lines, std::string_view text) {
    return std::any_of(lines.begin(), lines.end(), [text](const auto& line) {
        return line.contains(text);
    });
}

template <typename Workspace>
void type(Workspace& ui, std::string_view text) {
    for (unsigned char value : text) {
        ui.key(value);
    }
}
#endif

}
