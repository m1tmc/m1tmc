// SPDX-License-Identifier: MPL-2.0

#pragma once

namespace m1tmc {

enum class HandshakePacketDecodeError { UnexpectedPacketIdentifier, InvalidPacketData, InvalidIntent, TrailingPacketData };

}
