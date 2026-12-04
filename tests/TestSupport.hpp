// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/VarInt.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "platform/Files.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc::test {

using std::byte;
using std::int32_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

inline constexpr int32_t UNREGISTERED_PROTOCOL = 999999;

template <typename Function>
int run(Function&& tests) {
    try {
        return std::forward<Function>(tests)();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
    } catch (...) {
        std::fputs("Test failed with an unknown exception.\n", stderr);
    }

    return EXIT_FAILURE;
}

inline void require(bool condition, string_view message, std::source_location location = std::source_location::current()) {
    if (!condition) {
        throw runtime_error(string(location.file_name()) + ":" + std::to_string(location.line()) + ": " + string(message));
    }
}

template <typename Function>
void run_case(string_view name, Function&& test) {
    std::fprintf(stderr, "RUN: %.*s\n", static_cast<int>(name.size()), name.data());
    std::fflush(stderr);

    try {
        std::forward<Function>(test)();
    } catch (const std::exception& error) {
        throw runtime_error(string(name) + ": " + error.what());
    }

    std::fprintf(stderr, "PASS: %.*s\n", static_cast<int>(name.size()), name.data());
    std::fflush(stderr);
}

template <typename Context, typename Predicate>
void run_until(Context& context, Predicate complete, string_view message, std::source_location location = std::source_location::current()) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    context.restart();

    while (!complete()) {
        require(context.run_one_until(deadline) != 0, message, location);
    }
}

inline std::filesystem::path temporary_directory(string_view prefix) {
    static std::atomic<uint64_t> serial{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto nonce = std::random_device{}();
    const auto directory = std::filesystem::temp_directory_path() /
        (string(prefix) + std::to_string(stamp) + "-" + std::to_string(nonce) + "-" + std::to_string(++serial));

    create_private_directory(directory);

    return directory;
}

inline int32_t play_packet_identifier(int32_t protocol_version, PacketDirection direction, string_view name) {
    const auto names = get_play_packet_names({protocol_version, ProtocolState::Play, direction});

    for (size_t index = 0; index < names.size(); ++index) {
        if (names[index] == name) {
            return static_cast<int32_t>(index);
        }
    }

    throw runtime_error("Fixture packet name is absent from the selected protocol.");
}

inline vector<byte> packet_bytes(string_view text) {
    vector<byte> bytes;

    for (unsigned char character : text) {
        bytes.push_back(static_cast<byte>(character));
    }

    return bytes;
}

inline void append_big_endian(vector<byte>& bytes, uint64_t value, size_t byte_count) {
    for (size_t remaining = byte_count; remaining > 0; --remaining) {
        bytes.push_back(static_cast<byte>(value >> ((remaining - 1) * 8)));
    }
}

inline vector<byte> encode_minecraft_string(string_view value) {
    auto bytes = encode_varint(static_cast<int32_t>(value.size()));

    const auto text = packet_bytes(value);
    bytes.insert(bytes.end(), text.begin(), text.end());

    return bytes;
}

inline void append_varint(vector<byte>& bytes, int32_t value) {
    const auto encoded = encode_varint(value);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

inline void append_string(vector<byte>& bytes, string_view value) {
    const auto encoded = encode_minecraft_string(value);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

inline void append_nbt_text(vector<byte>& bytes, string_view value) {
    append_big_endian(bytes, value.size(), 2);

    const auto text = packet_bytes(value);
    bytes.insert(bytes.end(), text.begin(), text.end());
}

inline void append_nbt_tag(vector<byte>& bytes, unsigned int type, string_view name) {
    bytes.push_back(static_cast<byte>(type));

    if (type != NBT_TAG_END) {
        append_nbt_text(bytes, name);
    }
}

}

namespace m1tmc::test::v772 {

using m1tmc::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using m1tmc::v772::SERVERBOUND_PLAY_PACKET_NAMES;
using std::int32_t;
using std::size_t;
using std::span;
using std::string_view;

consteval int32_t find_play_packet_identifier(span<const string_view> names, string_view name) {
    for (size_t index = 0; index < names.size(); ++index) {
        if (names[index] == name) {
            return static_cast<int32_t>(index);
        }
    }

    throw "Required Play packet is missing from the version definition";
}

inline constexpr int32_t CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER = 0x01;
inline constexpr int32_t CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "difficulty");
inline constexpr int32_t SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "held_item_slot");
inline constexpr int32_t CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "keep_alive");
inline constexpr int32_t CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "custom_payload");
inline constexpr int32_t CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "declare_commands");
inline constexpr int32_t CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "tab_complete");
inline constexpr int32_t SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "tab_complete");
inline constexpr int32_t CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "system_chat");
inline constexpr int32_t CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "open_window");
inline constexpr int32_t SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "keep_alive");

}
