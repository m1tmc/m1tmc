#pragma once

#include <cstdint>

namespace m1tmc {

constexpr std::int32_t MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 = 772;

constexpr bool is_supported_interception_protocol(std::int32_t protocol_version) {
    return protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
}

}
