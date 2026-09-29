#pragma once

namespace m1tmc {

enum class PacketReaderError {
    UnexpectedEndOfData,
    MalformedVarInt,
    NegativeStringLength,
    StringTooLong,
    NegativeByteArrayLength,
    ByteArrayTooLong,
    InvalidBoolean
};

}
