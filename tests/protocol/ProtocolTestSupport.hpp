// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"

namespace m1tmc::test::v772 {

inline MinecraftPacket name_item_packet(string_view value) {
    const auto identifier = play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "name_item");

    return {identifier, encode_minecraft_string(value)};
}

inline MinecraftPacket window_click_packet() {
    const auto identifier = play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "window_click");

    return {identifier, {byte{1}, byte{1}, byte{0}, byte{16}, byte{0}, byte{0}, byte{1}, byte{0}, byte{16}, byte{0}, byte{1}, byte{0x90}, byte{7}, byte{2}, byte{0}, byte{0}}};
}

}
