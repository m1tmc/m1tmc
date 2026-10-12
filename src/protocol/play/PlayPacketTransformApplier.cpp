#include "protocol/play/PlayPacketTransformApplier.hpp"
#include "codec/MinecraftCompression.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::optional;
using std::span;
using std::unexpected;
using std::vector;

expected<optional<vector<byte>>, PlayPacketTransformApplyError> apply_play_packet_transform(span<const byte> original_wire_packet_data,
    const PlayPacketTransformResult& transform, optional<int32_t> compression_threshold) {
    switch (transform.action) {
        case PlayPacketTransformAction::Pass:
            if (transform.packet) {
                return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
            }
            return optional<vector<byte>>{vector<byte>(original_wire_packet_data.begin(), original_wire_packet_data.end())};
        case PlayPacketTransformAction::Drop:
            if (transform.packet) {
                return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
            }
            return optional<vector<byte>>{};
        case PlayPacketTransformAction::Modify:
            if (!transform.packet) {
                return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
            }
            break;
        default:
            return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
    }

    auto encoded_packet = encode_minecraft_packet(*transform.packet);
    if (!encoded_packet) {
        return unexpected(PlayPacketTransformApplyError::PacketEncodingFailed);
    }
    if (!compression_threshold) {
        return optional<vector<byte>>{move(*encoded_packet)};
    }

    auto compressed_packet = encode_compressed_packet(*encoded_packet, *compression_threshold);
    if (!compressed_packet) {
        return unexpected(PlayPacketTransformApplyError::PacketCompressionFailed);
    }
    return optional<vector<byte>>{move(*compressed_packet)};
}

}
