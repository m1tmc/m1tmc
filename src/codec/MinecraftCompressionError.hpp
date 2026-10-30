// SPDX-License-Identifier: MPL-2.0

#pragma once

namespace m1tmc {

enum class MinecraftCompressionError {
    InvalidCompressionThreshold,
    MalformedDataLength,
    IncompleteDataLength,
    InvalidDataLength,
    PacketTooLarge,
    UncompressedPacketAtOrAboveThreshold,
    CompressedPacketBelowThreshold,
    CompressionFailed,
    DecompressionFailed
};

}
