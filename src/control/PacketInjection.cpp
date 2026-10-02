#include "control/PacketInjection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"

#include <utility>

namespace m1tmc {

using std::byte;
using std::move;
using std::expected;
using std::int32_t;
using std::optional;
using std::string;
using std::unexpected;
using std::vector;

expected<vector<byte>, string> encode_injected_packet(const MinecraftPacket& packet, const PacketContext& context, optional<int32_t> compression_threshold) {
    if (context.state != ProtocolState::Play || context.protocol_version != MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 || (context.direction != PacketDirection::ClientToServer && context.direction != PacketDirection::ServerToClient)) {
        return unexpected("Injection requires a supported protocol-772 Play context.");
    }
    if (packet.identifier < 0 || packet.payload.size() > 1024 * 1024) {
        return unexpected("Invalid packet ID or payload larger than 1 MiB.");
    }
    if (!decode_typed_play_packet(packet, context)) {
        return unexpected("Known packet payload failed validation.");
    }
    auto encoded = encode_minecraft_packet(packet);
    if (!encoded) {
        return unexpected("Packet encoding failed.");
    }
    if (compression_threshold) {
        auto compressed = encode_compressed_packet(*encoded, *compression_threshold);
        if (!compressed) {
            return unexpected("Packet compression failed.");
        }
        *encoded = move(*compressed);
    }
    auto frame = encode_minecraft_frame(*encoded);
    if (!frame) {
        return unexpected("Packet framing failed.");
    }
    return move(*frame);
}

}
