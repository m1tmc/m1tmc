#include "protocol/play/PlayPacketTransformer.hpp"

#include "codec/VarInt.hpp"
#include "protocol/play/DifficultyPacket.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::optional;
using std::unexpected;
using std::vector;

namespace {

constexpr int32_t CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER = 0x0A;

}

expected<optional<MinecraftPacket>, PlayPacketDecodeError>
transform_play_packet(const MinecraftPacket& packet, PacketDirection direction) {
    if (direction != PacketDirection::ServerToClient || packet.identifier != CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER) {
        return optional<MinecraftPacket>{};
    }

    const auto difficulty = decode_difficulty_packet(packet, direction);

    if (!difficulty) {
        return unexpected(difficulty.error());
    }

    if (difficulty->difficulty == Difficulty::Hard) {
        return optional<MinecraftPacket>{};
    }

    vector<byte> transformed_payload = encode_varint(static_cast<int32_t>(Difficulty::Hard));
    transformed_payload.push_back(byte{static_cast<unsigned char>(difficulty->locked ? 1 : 0)});

    return optional<MinecraftPacket>{MinecraftPacket{packet.identifier, move(transformed_payload)}
    };
}

}
