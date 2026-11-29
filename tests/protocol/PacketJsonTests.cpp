// SPDX-License-Identifier: MPL-2.0

#include "PacketJsonTests.hpp"
#include "ProtocolTestSupport.hpp"
#include "protocol/PacketJsonEditor.hpp"

#include <algorithm>
#include <bit>
#include <nlohmann/json.hpp>

namespace m1tmc::test {

using nlohmann::json;
using std::byte;
using std::string;
using std::vector;

namespace {

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

MinecraftPacket block_dig_packet() {
    vector<byte> bytes{byte{0}};
    append_big_endian(bytes, (std::uint64_t{915} << 38) | (std::uint64_t{419} << 12) | 114, 8);
    append_big_endian(bytes, 1, 1);
    append_big_endian(bytes, 1, 1);

    return {m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "block_dig"), bytes};
}

json packet_json(const MinecraftPacket& packet, const PacketContext& context = C2S) {
    const auto text = m1tmc::read_packet_json(packet, context);

    require(text.has_value(), text ? "" : text.error());

    return json::parse(*text);
}

}

void test_packet_json_coordinates() {
    const auto packet = block_dig_packet();
    auto value = packet_json(packet);

    require(value == json{{"status", 0}, {"location", {{"x", 915}, {"y", 114}, {"z", 419}}}, {"face", 1}, {"sequence", 1}}, "Binary packed coordinates must open as a complete, readable packet JSON object.");
    require(m1tmc::edit_packet_json(packet, C2S, value.dump()) == packet.payload, "An unchanged packet JSON must preserve exact wire bytes.");

    value["status"] = 128;
    value["location"] = {{"x", 916}, {"y", 115}, {"z", -419}};
    value["face"] = 5;
    value["sequence"] = 300;
    vector<byte> expected{byte{0x80}, byte{1}};
    append_big_endian(expected, (std::uint64_t{916} << 38) | ((static_cast<std::uint64_t>(-419) & 0x3ffffff) << 12) | 115, 8);
    append_big_endian(expected, 5, 1);
    append_big_endian(expected, 0xac, 1);
    append_big_endian(expected, 2, 1);

    const auto edited = m1tmc::edit_packet_json(packet, C2S, value.dump());

    require(edited && *edited == expected, "Shared packed coordinates and several resized VarInts must serialize to independently calculated bytes.");
    require(packet_json({packet.identifier, *edited}) == value && packet.payload == block_dig_packet().payload, "All edited fields must round-trip while the original packet stays unchanged.");

    value = packet_json(packet);
    value["location"]["x"] = 33554432;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Packed coordinate bounds must be enforced.");

    value["location"]["x"] = 915;
    value["location"]["y"] = 2048;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Packed height bounds must be enforced.");

    value = packet_json(packet);
    value["face"] = 1.0;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "An integer field must reject a floating-point JSON value even when numerically unchanged.");

    value = packet_json(packet);
    value.erase("sequence");

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Missing fields must not silently apply.");

    value = packet_json(packet);
    value["extra"] = 1;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Unexpected fields must not silently apply.");
    require(!m1tmc::edit_packet_json(packet, C2S, R"({"status":0,"location":{"x":915,"x":916,"y":114,"z":419},"face":1,"sequence":1})"), "Repeated packet JSON keys must be rejected rather than silently collapsed.");
    require(
        !m1tmc::edit_packet_json(packet, C2S, "{invalid") &&
        !m1tmc::edit_packet_json(packet, C2S, string(4194305, ' ')),
        "Malformed and oversized packet JSON input must be rejected."
    );
    require(!m1tmc::edit_packet_json(packet, C2S, string(300, '[') + "0" + string(300, ']')), "Packet JSON parsing must enforce its nesting limit.");
    require(
        !m1tmc::read_packet_json({32767, {}}, C2S) &&
        !m1tmc::read_packet_json({packet.identifier, {byte{0}}}, C2S) &&
        !m1tmc::read_packet_json(packet, {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, PacketDirection::ClientToServer}),
        "Unknown, malformed and unsupported packet layouts must remain unavailable for JSON editing."
    );
}

void test_packet_json_flags_and_numbers() {
    vector<byte> bytes;
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(1.25), 8);
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(64.0), 8);
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(-2.5), 8);
    append_big_endian(bytes, 0xa2, 1);
    const MinecraftPacket position{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "position"), bytes};
    auto value = packet_json(position);

    require(value["flags"] == json{{"onGround", false}, {"hasHorizontalCollision", true}}, "Known flags must be readable booleans without a conflicting raw field.");

    value["x"] = 0.1;
    value["flags"]["onGround"] = true;
    value["flags"]["hasHorizontalCollision"] = false;

    const auto edited = m1tmc::edit_packet_json(position, C2S, value.dump());

    require(edited && edited->back() == byte{0xa1} && packet_json({position.identifier, *edited}) == value, "Editing known flag bits must merge changes and preserve reserved bits.");

    value["flags"]["onGround"] = 1;

    require(!m1tmc::edit_packet_json(position, C2S, value.dump()), "Boolean flags must reject integers.");

    bytes.clear();
    append_big_endian(bytes, 0x7fc00123, 4);
    append_big_endian(bytes, 0, 4);
    append_big_endian(bytes, 0, 1);
    const MinecraftPacket look{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "look"), bytes};
    value = packet_json(look);

    require(value["yaw"].is_string() && m1tmc::edit_packet_json(look, C2S, value.dump()) == bytes, "Non-finite floats must keep their exact original bits when unchanged.");

    value["pitch"] = 0.1;

    const auto rounded = m1tmc::edit_packet_json(look, C2S, value.dump());
    vector<byte> expected(bytes.begin(), bytes.begin() + 4);
    append_big_endian(expected, std::bit_cast<std::uint32_t>(0.1f), 4);
    append_big_endian(expected, 0, 1);

    require(rounded && *rounded == expected, "Float edits must accept normal f32 rounding without altering another field's NaN bits.");

    bytes.clear();
    append_big_endian(bytes, 0x7fffffffffffffffULL, 8);
    const MinecraftPacket keep_alive{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "keep_alive"), bytes};
    value = packet_json(keep_alive);

    require(value["keepAliveId"] == 9223372036854775807LL, "Packet JSON must preserve exact integers larger than double precision.");

    value["keepAliveId"] = -9223372036854775807LL;

    const auto negative = m1tmc::edit_packet_json(keep_alive, C2S, value.dump());

    require(negative && packet_json({keep_alive.identifier, *negative}) == value, "Signed 64-bit edits must round-trip without losing precision.");

    const MinecraftPacket noncanonical{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "close_window"), {byte{0x81}, byte{0}}};

    require(m1tmc::edit_packet_json(noncanonical, C2S, packet_json(noncanonical).dump()) == noncanonical.payload, "Untouched noncanonical VarInts must pass byte-for-byte.");

    const MinecraftPacket empty{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "tick_end"), {}};

    require(packet_json(empty) == json::object() && m1tmc::edit_packet_json(empty, C2S, "{}") == empty.payload, "Empty known packets must open as empty JSON objects.");
}

void test_packet_json_arrays() {
    const auto packet = m1tmc::test::v772::window_click_packet();
    auto value = packet_json(packet);

    require(
        value["changedSlots"].is_array() &&
        value["changedSlots"].size() == 1 &&
        value["cursorItem"]["value"]["itemId"] == 912,
        "Nested container and option values must be readable without synthetic length fields."
    );

    value["slot"] = 17;
    value["changedSlots"][0]["location"] = 17;
    value["cursorItem"]["value"]["itemCount"] = 3;

    const auto edited = m1tmc::edit_packet_json(packet, C2S, value.dump());
    auto expected = packet.payload;
    expected[3] = expected[8] = byte{17};
    expected[13] = byte{3};

    require(edited && *edited == expected && packet_json({packet.identifier, *edited}) == value, "Nested array and option scalar edits must rewrite only their encoded bytes.");

    value["changedSlots"].push_back(value["changedSlots"][0]);

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Array size changes must be rejected until structural packet editing is supported.");

    value = packet_json(packet);
    value["cursorItem"]["present"] = false;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Presence changes must not produce a different packet layout.");

    const auto named = m1tmc::test::v772::name_item_packet("{\"text\":\"existing\"}");
    const auto text = packet_json(named);

    require(text["name"] == "{\"text\":\"existing\"}", "Packet JSON strings must come from their entire wire value rather than an inspection preview.");
}

void test_adjacent_string_edits_preserve_original_bytes() {
    vector<byte> bytes(8, byte{0});
    bytes.push_back(byte{1});
    bytes.insert(bytes.end(), {byte{0x81}, byte{0}, byte{'a'}, byte{0x81}, byte{0}, byte{'b'}, byte{0x80}, byte{0}, byte{3}, byte{'e'}, byte{'n'}, byte{'d'}});
    const MinecraftPacket packet{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "update_sign"), bytes};
    auto value = packet_json(packet);
    value["text1"] = string(128, 'x');
    value["text4"] = string("\xc3\xa9\0", 3);

    vector<byte> expected(bytes.begin(), bytes.begin() + 9);
    expected.insert(expected.end(), {byte{0x80}, byte{1}});
    expected.insert(expected.end(), 128, byte{'x'});
    expected.insert(expected.end(), {byte{0x81}, byte{0}, byte{'b'}, byte{0x80}, byte{0}});
    expected.insert(expected.end(), {byte{3}, byte{0xc3}, byte{0xa9}, byte{0}});

    const auto edited = m1tmc::edit_packet_json(packet, C2S, value.dump());

    require(edited && *edited == expected, "Resized adjacent strings must preserve untouched noncanonical prefixes and the packet header.");
    require(packet_json({packet.identifier, *edited}) == value && packet.payload == bytes, "Unicode and NUL string edits must round-trip without changing the original packet.");
}

}
