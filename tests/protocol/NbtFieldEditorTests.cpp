// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <algorithm>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::append_big_endian;
using m1tmc::test::append_nbt_tag;
using m1tmc::test::append_nbt_text;
using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::edit_packet_field;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::size_t;
using std::string;
using std::vector;

constexpr PacketContext S2C{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};

void test_numeric_values() {
    const vector<string> values{"-128", "-32768", "-2147483648", "-9223372036854775808", "1.5", "-2.25"};
    const vector<size_t> widths{1, 2, 4, 8, 4, 8};

    for (size_t index = 0; index < widths.size(); ++index) {
        vector<byte> bytes{static_cast<byte>(index + 1)};
        append_big_endian(bytes, 0, widths[index]);
        MinecraftPacket packet{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "kick_disconnect"), bytes};

        const auto edited = edit_packet_field(packet, S2C, "reason.value=" + values[index]);

        require(edited && (*edited)[0] == bytes[0] && edited->size() == bytes.size(), "NBT scalar edits must preserve tag ID and width.");

        const auto decoded = decode_packet_structure({packet.identifier, *edited}, S2C);

        require(decoded.status == StructuredDecodeStatus::Complete && decoded.fields[0].children[1].value == values[index], "All numeric NBT types must round-trip edited values.");
        require(packet.payload == bytes, "Field edits must leave the original packet unchanged.");
    }

    require(!edit_packet_field({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "kick_disconnect"), {byte{1}, byte{0}}}, S2C, "reason.value=128"), "Byte overflow must be rejected.");
    require(!edit_packet_field({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "kick_disconnect"), {byte{5}, byte{0}, byte{0}, byte{0}, byte{0}}}, S2C, "reason.value=nan"), "Nonfinite edits must be rejected.");

    MinecraftPacket array{
        m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "kick_disconnect"),
        {byte{7}, byte{0}, byte{0}, byte{0}, byte{2}, byte{0}, byte{1}}
    };

    const auto edited = edit_packet_field(array, S2C, "reason.value[0]=-1");

    require(edited && (*edited)[5] == byte{255} && (*edited)[6] == byte{1}, "Array element edits must preserve length and adjacent values.");

    require(!edit_packet_field(array, S2C, "reason.value.length=1") && !edit_packet_field(array, S2C, "reason.tag=8"), "NBT lengths and tag IDs must remain structural.");
}

void test_modified_utf8() {
    MinecraftPacket packet{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "kick_disconnect"), {byte{8}, byte{0}, byte{1}, byte{'x'}}};

    const auto edited = edit_packet_field(packet, S2C, "reason.value=\"\\u0000\\u00e9\\u20ac\\ud83d\\ude00\"");
    const vector<byte> expected{
        byte{8},
        byte{0},
        byte{13},
        byte{0xc0},
        byte{0x80},
        byte{0xc3},
        byte{0xa9},
        byte{0xe2},
        byte{0x82},
        byte{0xac},
        byte{0xed},
        byte{0xa0},
        byte{0xbd},
        byte{0xed},
        byte{0xb8},
        byte{0x80}
    };

    require(edited && *edited == expected, "NBT strings must use modified UTF-8 with unsigned-short byte length.");

    const auto decoded = decode_packet_structure({packet.identifier, *edited}, S2C);

    require(
        decoded.status == StructuredDecodeStatus::Complete &&
        decoded.fields[0].children[1].value == "\"\\u0000\\u00e9\\u20ac\\ud83d\\ude00\"",
        "Unicode values must round-trip in escaped display."
    );
    require(edit_packet_field(packet, S2C, "reason.value=\"\"") == vector<byte>{byte{8}, byte{0}, byte{0}}, "Empty strings must remove bytes and rewrite length.");

    for (const auto& value : {"reason.value=hello", "reason.value=123", "reason.value=\"\\ud800\""}) {
        require(!edit_packet_field(packet, S2C, value), "String edits must require valid Unicode JSON strings.");
    }

    const auto long_edit = edit_packet_field(packet, S2C, "reason.value=\"" + string(300, 'a') + "\"");

    require(long_edit && (*long_edit)[1] == byte{1} && (*long_edit)[2] == byte{44}, "Lengths above 255 must remain big-endian unsigned shorts.");
}

void test_nested_preservation() {
    vector<byte> bytes{byte{10}};
    append_nbt_tag(bytes, 8, "text");
    append_nbt_text(bytes, "a");
    const auto suffix_start = bytes.size();
    append_nbt_tag(bytes, 3, "counter");
    append_big_endian(bytes, 9, 4);
    bytes.push_back(byte{0});
    bytes.push_back(byte{1});
    MinecraftPacket packet{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ServerToClient, "system_chat"), bytes};

    const auto edited = edit_packet_field(packet, S2C, "content.value[0].value=\"longer\"");

    require(edited && edited->size() == bytes.size() + 5, "Nested string edits must resize the payload.");
    require(std::equal(bytes.begin() + suffix_start, bytes.end(), edited->begin() + suffix_start + 5), "Nested edits must preserve following tags, compound end and packet fields exactly.");

    const auto decoded = decode_packet_structure({packet.identifier, *edited}, S2C);

    require(decoded.status == StructuredDecodeStatus::Complete && decoded.fields.back().value == "true", "A resized NBT value must leave the next packet field readable.");
    require(!edit_packet_field(packet, S2C, "content.value[0].name=\"renamed\""), "Compound member names must remain structural.");
    require(!edit_packet_field(packet, S2C, "content.value[0].tag=3"), "Changing tag types must be rejected.");

    bytes.pop_back();
    bytes.pop_back();
    append_nbt_tag(bytes, 8, "large");
    append_nbt_text(bytes, string(59000, 'z'));
    bytes.push_back(byte{0});
    bytes.push_back(byte{1});

    require(!edit_packet_field({packet.identifier, bytes}, S2C, "content.value[0].value=\"" + string(7000, 'x') + "\""), "Edited packets must retain the 64 KiB limit.");
}

}

int main() {
    test_numeric_values();
    test_modified_utf8();
    test_nested_preservation();
}
