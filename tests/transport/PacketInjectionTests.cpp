// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "control/PacketInjection.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "transport/PacketWriteQueue.hpp"

#include <boost/asio/error.hpp>

#include <array>
#include <stdexcept>
#include <string>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::AesCfb8Cipher;
using m1tmc::decode_compressed_packet;
using m1tmc::decode_minecraft_packet;
using m1tmc::encode_injected_packet;
using m1tmc::MinecraftFrameDecoder;
using m1tmc::MinecraftPacket;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketWriteQueue;
using m1tmc::PendingPacketWrite;
using m1tmc::ProtocolState;
using m1tmc::test::v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER;
using m1tmc::test::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
using std::array;
using std::byte;
using std::int32_t;
using std::make_shared;
using std::nullopt;
using std::optional;
using std::string;
using std::vector;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void test_selectors() {
    const auto selector = m1tmc::parse_packet_selector("c2s", "0x34");

    require(
        selector &&
        selector->direction == PacketDirection::ClientToServer &&
        selector->identifier == 52,
        "Selectors must preserve direction and hexadecimal packet ID."
    );
    require(m1tmc::parse_packet_selector("s2c", "10")->identifier == 10, "Packet IDs must also accept decimal notation.");
    require(m1tmc::parse_packet_selector("s2c", "0X7fffffff")->identifier == 2147483647, "Packet IDs must retain the full nonnegative 32-bit range.");

    for (const auto* value : {"", "0x", "-1", "2147483648", "0x80000000", "+1", "1x", "1 ", " 1"}) {
        require(!m1tmc::parse_packet_selector("c2s", value), string("Invalid packet ID accepted: ") + value);
    }

    require(!m1tmc::parse_packet_selector("any", "52"), "Unknown directions must not become clientbound or serverbound traffic.");
}

void test_cancelled_writes() {
    PacketWriteQueue queue;
    int failures = 0;
    const auto callback = [&failures](const boost::system::error_code& error, std::size_t count) {
        require(error == boost::asio::error::operation_aborted && count == 0, "Cancellation must report failure without claiming completed bytes.");

        ++failures;
    };
    queue.push(make_shared<PendingPacketWrite>(PendingPacketWrite{{byte{1}}, callback}));
    queue.push(make_shared<PendingPacketWrite>(PendingPacketWrite{{byte{2}}, callback}));
    const auto active = queue.begin_write();

    queue.cancel(boost::asio::error::operation_aborted);
    queue.cancel(boost::asio::error::operation_aborted);

    require(failures == 2 && !queue.begin_write(), "Closing a queue must fail both active and pending writes exactly once.");
    require(active->data == vector<byte>{byte{1}}, "Cancellation must retain the active async-write buffer until its handler releases it.");
    require(queue.can_push(64 * 1024 * 1024), "Cancellation must release queue capacity.");
}

void test_encoding() {
    const MinecraftPacket difficulty{CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, {byte{3}, byte{0}}};
    const MinecraftPacket opaque{0x7FFF, vector<byte>(1024, byte{0xAF})};

    for (const auto& packet : {difficulty, opaque}) {
        for (const auto threshold : array<optional<int32_t>, 4>{nullopt, 0, 256, 4096}) {
            const auto wire = encode_injected_packet(packet, CLIENTBOUND, threshold);

            require(wire.has_value(), "Valid packet must encode with and without compression.");

            MinecraftFrameDecoder decoder;

            for (const auto value : *wire) {
                require(decoder.append(array<byte, 1>{value}).has_value(), "Injected wire bytes must fit in the frame buffer.");
            }

            const auto frame = decoder.next_frame();

            require(frame && frame->has_value(), "Injected packet must have a valid frame.");

            auto body = (**frame).packet_data;

            if (threshold) {
                const auto uncompressed = decode_compressed_packet(body, *threshold);

                require(uncompressed.has_value(), "Injected compression must decode.");

                body = *uncompressed;
            }

            const auto decoded = decode_minecraft_packet(body);

            require(
                decoded &&
                decoded->identifier == packet.identifier &&
                decoded->payload == packet.payload,
                "Injection must preserve the requested ID and payload."
            );
            require(!decoder.next_frame()->has_value(), "Injection must produce exactly one frame.");
        }
    }

    require(encode_injected_packet({SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{8}}}, SERVERBOUND, nullopt).has_value(), "Valid held slot should encode.");
    require(!encode_injected_packet({SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{9}}}, SERVERBOUND, nullopt), "Invalid held slot must be rejected.");
    require(!encode_injected_packet({CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, {byte{4}, byte{0}}}, CLIENTBOUND, nullopt), "Invalid difficulty must be rejected.");
    require(!encode_injected_packet(difficulty, {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, PacketDirection::ServerToClient}, nullopt), "Unsupported versions must be rejected.");
    require(!encode_injected_packet(difficulty, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Login, PacketDirection::ServerToClient}, nullopt), "Login injection must be rejected.");
    require(!encode_injected_packet(difficulty, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, static_cast<PacketDirection>(99)}, nullopt), "Invalid directions must be rejected.");
    require(!encode_injected_packet({-1, {}}, CLIENTBOUND, nullopt), "Negative IDs must be rejected.");
    require(!encode_injected_packet({0x7FFF, vector<byte>(1024 * 1024 + 1)}, CLIENTBOUND, nullopt), "Oversized packets must be rejected.");
}

void test_queue_lifecycle() {
    PacketWriteQueue queue;

    auto first = make_shared<PendingPacketWrite>(PendingPacketWrite{{byte{1}}, {}});
    auto second = make_shared<PendingPacketWrite>(PendingPacketWrite{{byte{2}}, {}});

    require(queue.push(first) && queue.push(second), "Writes should enqueue.");
    require(queue.begin_write() == first && !queue.begin_write(), "Only one write may be active.");

    queue.complete_write();

    require(queue.begin_write() == second, "Writes must retain FIFO order.");

    queue.clear();

    require(second->data == vector<byte>{byte{2}}, "Cancellation must not invalidate an in-flight write buffer.");
    require(!queue.begin_write() && queue.can_push(64 * 1024 * 1024), "Clearing must reset queue accounting.");
    require(!queue.can_push(64 * 1024 * 1024 + 1), "Oversized writes must be rejected.");

    for (int index = 0; index < 128; ++index) {
        require(queue.push(make_shared<PendingPacketWrite>()), "Queue should accept its bounded capacity.");
    }

    require(!queue.can_push(0) && !queue.push(make_shared<PendingPacketWrite>()), "Full queue must reject before encryption.");
    require(queue.begin_write() != nullptr && !queue.can_push(0), "Active writes must still count towards capacity.");

    queue.complete_write();

    require(queue.can_push(0), "Completion should release capacity.");
}

void test_continuous_cipher_order() {
    MinecraftSharedSecret secret{};

    auto encryptor = AesCfb8Cipher::create_encryptor(secret);
    auto decryptor = AesCfb8Cipher::create_decryptor(secret);

    require(encryptor && decryptor, "Cipher creation should succeed.");

    PacketWriteQueue queue;
    vector<byte> expected;

    for (const byte value : {byte{1}, byte{3}, byte{2}}) {
        const auto frame = encode_injected_packet({CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, {value, byte{0}}}, CLIENTBOUND, 256);

        require(frame && queue.can_push(frame->size()), "Wire data must fit before advancing the cipher.");

        const auto encrypted = encryptor->process(*frame);

        require(encrypted && queue.push(make_shared<PendingPacketWrite>(PendingPacketWrite{*encrypted, {}})), "Encrypted output should enqueue.");

        expected.insert(expected.end(), frame->begin(), frame->end());
    }

    vector<byte> actual;

    while (const auto write = queue.begin_write()) {
        for (const byte value : write->data) {
            const auto plaintext = decryptor->process(array<byte, 1>{value});

            require(plaintext.has_value(), "Continuous ciphertext should decrypt across fragmented writes.");

            actual.insert(actual.end(), plaintext->begin(), plaintext->end());
        }

        queue.complete_write();
    }

    require(actual == expected, "Insertion between two packets must preserve cipher state and stream ordering.");
}

}

int main() {
    test_selectors();

    test_cancelled_writes();
    test_encoding();
    test_queue_lifecycle();
    test_continuous_cipher_order();
}
