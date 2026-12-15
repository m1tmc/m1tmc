// SPDX-License-Identifier: MPL-2.0

#include "codec/MinecraftCompression.hpp"

#include "codec/MinecraftFrame.hpp"
#include "codec/VarInt.hpp"

#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::span;
using std::unexpected;
using std::vector;

expected<vector<byte>, MinecraftCompressionError> compress_zlib_payload(span<const byte> packet_data) {
    if (packet_data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    const uLong source_size = static_cast<uLong>(packet_data.size());
    uLongf compressed_size = compressBound(source_size);

    vector<byte> compressed_data(static_cast<size_t>(compressed_size));
    auto* destination = reinterpret_cast<Bytef*>(compressed_data.data());
    const auto* source = reinterpret_cast<const Bytef*>(packet_data.data());

    const int compression_result = compress2(destination, &compressed_size, source, source_size, Z_DEFAULT_COMPRESSION);

    if (compression_result != Z_OK) {
        return unexpected(MinecraftCompressionError::CompressionFailed);
    }

    compressed_data.resize(static_cast<size_t>(compressed_size));

    return compressed_data;
}

expected<vector<byte>, MinecraftCompressionError> compress_gzip_payload(span<const byte> data) {
    if (data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    z_stream stream{};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return unexpected(MinecraftCompressionError::CompressionFailed);
    }

    vector<byte> compressed(deflateBound(&stream, static_cast<uLong>(data.size())));
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<byte*>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = reinterpret_cast<Bytef*>(compressed.data());
    stream.avail_out = static_cast<uInt>(compressed.size());
    const auto result = deflate(&stream, Z_FINISH);
    const auto size = stream.total_out;
    deflateEnd(&stream);

    if (result != Z_STREAM_END) {
        return unexpected(MinecraftCompressionError::CompressionFailed);
    }

    compressed.resize(size);
    return compressed;
}

static expected<vector<byte>, MinecraftCompressionError> inflate_payload(span<const byte> compressed_data, optional<size_t> expected_size, size_t maximum_output_bytes, bool gzip) {
    if (compressed_data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES ||
        maximum_output_bytes > numeric_limits<uInt>::max() ||
        (expected_size && *expected_size > maximum_output_bytes)) {
        return unexpected(MinecraftCompressionError::DecompressionFailed);
    }

    vector<byte> uncompressed_data(expected_size.value_or(maximum_output_bytes));
    byte empty_output{};

    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<byte*>(compressed_data.data()));
    stream.avail_in = static_cast<uInt>(compressed_data.size());
    stream.next_out = reinterpret_cast<Bytef*>(uncompressed_data.empty() ? &empty_output : uncompressed_data.data());
    stream.avail_out = uncompressed_data.empty() ? 1 : static_cast<uInt>(uncompressed_data.size());

    if (inflateInit2(&stream, gzip ? MAX_WBITS + 16 : MAX_WBITS) != Z_OK) {
        return unexpected(MinecraftCompressionError::DecompressionFailed);
    }

    const int inflate_result = inflate(&stream, Z_FINISH);

    const bool valid_result =
        inflate_result == Z_STREAM_END &&
        stream.total_out <= maximum_output_bytes &&
        (!expected_size || stream.total_out == *expected_size) &&
        stream.avail_in == 0;
    const auto output_size = stream.total_out;

    const bool exhausted = stream.avail_out == 0 && inflate_result == Z_BUF_ERROR;
    inflateEnd(&stream);

    if (!valid_result) {
        return unexpected(exhausted && gzip ? MinecraftCompressionError::PacketTooLarge : MinecraftCompressionError::DecompressionFailed);
    }

    uncompressed_data.resize(output_size);

    return uncompressed_data;
}

expected<vector<byte>, MinecraftCompressionError> decompress_zlib_payload(span<const byte> compressed_data, optional<size_t> expected_size, size_t maximum_output_bytes) {
    return inflate_payload(compressed_data, expected_size, maximum_output_bytes, false);
}

expected<vector<byte>, MinecraftCompressionError> decompress_gzip_payload(span<const byte> compressed_data, size_t maximum_output_bytes) {
    return inflate_payload(compressed_data, std::nullopt, maximum_output_bytes, true);
}

expected<vector<byte>, MinecraftCompressionError> decode_compressed_packet(span<const byte> compressed_packet_data, int32_t compression_threshold) {
    if (compression_threshold < 0) {
        return unexpected(MinecraftCompressionError::InvalidCompressionThreshold);
    }

    if (compressed_packet_data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    const auto data_length_result = decode_varint(compressed_packet_data);

    if (!data_length_result) {
        return unexpected(MinecraftCompressionError::MalformedDataLength);
    }

    if (!data_length_result->has_value()) {
        return unexpected(MinecraftCompressionError::IncompleteDataLength);
    }

    const DecodedVarInt data_length = **data_length_result;

    if (data_length.value < 0) {
        return unexpected(MinecraftCompressionError::InvalidDataLength);
    }

    const span<const byte> data = compressed_packet_data.subspan(data_length.encoded_byte_count);

    if (data_length.value == 0) {
        if (data.empty()) {
            return unexpected(MinecraftCompressionError::InvalidDataLength);
        }

        if (data.size() >= static_cast<size_t>(compression_threshold)) {
            return unexpected(MinecraftCompressionError::UncompressedPacketAtOrAboveThreshold);
        }

        return vector<byte>(data.begin(), data.end());
    }

    const size_t uncompressed_size = static_cast<size_t>(data_length.value);

    if (uncompressed_size > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    if (uncompressed_size < static_cast<size_t>(compression_threshold)) {
        return unexpected(MinecraftCompressionError::CompressedPacketBelowThreshold);
    }

    if (data.empty()) {
        return unexpected(MinecraftCompressionError::DecompressionFailed);
    }

    return decompress_zlib_payload(data, uncompressed_size, MAXIMUM_MINECRAFT_PACKET_BYTES);
}

expected<vector<byte>, MinecraftCompressionError> encode_compressed_packet(span<const byte> packet_data, int32_t compression_threshold) {
    if (compression_threshold < 0) {
        return unexpected(MinecraftCompressionError::InvalidCompressionThreshold);
    }

    if (packet_data.empty()) {
        return unexpected(MinecraftCompressionError::InvalidDataLength);
    }

    if (packet_data.size() > MAXIMUM_MINECRAFT_PACKET_BYTES) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    if (packet_data.size() < static_cast<size_t>(compression_threshold)) {
        if (packet_data.size() == MAXIMUM_MINECRAFT_PACKET_BYTES) {
            return unexpected(MinecraftCompressionError::PacketTooLarge);
        }

        vector<byte> encoded_data{byte{0}};
        encoded_data.reserve(1 + packet_data.size());
        encoded_data.insert(encoded_data.end(), packet_data.begin(), packet_data.end());

        return encoded_data;
    }

    const auto compressed_data = compress_zlib_payload(packet_data);

    if (!compressed_data) {
        return unexpected(compressed_data.error());
    }

    vector<byte> encoded_data = encode_varint(static_cast<int32_t>(packet_data.size()));

    if (compressed_data->size() > MAXIMUM_MINECRAFT_PACKET_BYTES - encoded_data.size()) {
        return unexpected(MinecraftCompressionError::PacketTooLarge);
    }

    encoded_data.reserve(encoded_data.size() + compressed_data->size());
    encoded_data.insert(encoded_data.end(), compressed_data->begin(), compressed_data->end());

    return encoded_data;
}

}
