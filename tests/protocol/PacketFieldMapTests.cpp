// SPDX-License-Identifier: MPL-2.0

#include "ProtocolTestSupport.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <string_view>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::make_packet_field_map;
using m1tmc::MinecraftPacket;
using m1tmc::packet_field_byte_mask;
using m1tmc::packet_fields_overlapping;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketFieldMap;
using m1tmc::PacketFieldRange;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::find_if;
using std::numeric_limits;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

const PacketFieldRange& field(const PacketFieldMap& map, string_view path) {
    const auto found = find_if(map.fields.begin(), map.fields.end(), [&](const auto& item) { return item.path == path; });

    require(found != map.fields.end(), "Expected mapped field is missing.");

    return* found;
}

vector<string> overlapping(const PacketFieldMap& map, size_t offset, size_t length = 1) {
    vector<string> paths;

    for (const auto index : packet_fields_overlapping(map, offset, length)) {
        paths.push_back(map.fields[index].path);
    }

    return paths;
}

MinecraftPacket digging() {
    return {
        m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "block_dig"),
        {byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}}
    };
}

void test_packed_coordinates() {
    const auto map = make_packet_field_map(digging(), C2S);

    require(map.status == StructuredDecodeStatus::Complete && map.fields.size() == 6 && map.consumed == 11, "A packed coordinate packet must map its six scalar fields.");

    const auto& x = field(map, "location.x");
    const auto& z = field(map, "location.z");
    const auto& y = field(map, "location.y");

    require(
        x.value == "915" &&
        x.offset == 1 &&
        x.length == 4 &&
        z.value == "419" &&
        z.offset == 4 &&
        z.length == 4 &&
        y.value == "114" &&
        y.offset == 7 &&
        y.length == 2,
        "Packed fields must expose their actual covered byte ranges and decoded values."
    );
    require(
        packet_field_byte_mask(x, 0) == 0 &&
        packet_field_byte_mask(x, 1) == 255 &&
        packet_field_byte_mask(x, 2) == 255 &&
        packet_field_byte_mask(x, 3) == 255 &&
        packet_field_byte_mask(x, 4) == 0xc0 &&
        packet_field_byte_mask(x, 5) == 0,
        "X must own exactly 26 bits, including only two bits in its boundary byte."
    );
    require(
        packet_field_byte_mask(z, 4) == 0x3f &&
        packet_field_byte_mask(z, 5) == 255 &&
        packet_field_byte_mask(z, 6) == 255 &&
        packet_field_byte_mask(z, 7) == 0xf0,
        "Z must own the remaining six and four bits in shared boundary bytes."
    );
    require(packet_field_byte_mask(y, 7) == 0x0f && packet_field_byte_mask(y, 8) == 255, "Y must own exactly twelve bits.");
    require(
        overlapping(map, 4) == vector<string>{"location.x", "location.z"} &&
        overlapping(map, 7) == vector<string>{"location.z", "location.y"},
        "Shared bytes must list both owners rather than choosing one field."
    );
    require(
        overlapping(map, 4, 4) == vector<string>{"location.x", "location.z", "location.y"} &&
        overlapping(map, 0) == vector<string>{"status"},
        "Multi-byte selections must report every overlapping field."
    );
    require(
        overlapping(map, 11).empty() &&
        overlapping(map, 0, 0).empty() &&
        overlapping(map, numeric_limits<size_t>::max()).empty(),
        "Empty or out-of-range selections must not match."
    );

    auto resized = digging();
    resized.payload.erase(resized.payload.begin());
    resized.payload.insert(resized.payload.begin(), {byte{0xac}, byte{2}});
    resized.payload.back() = byte{0xac};
    resized.payload.push_back(byte{2});

    const auto shifted = make_packet_field_map(resized, C2S);

    require(
        shifted.status == StructuredDecodeStatus::Complete &&
        field(shifted, "location.x").offset == 2 &&
        field(shifted, "status").length == 2 &&
        field(shifted, "sequence").offset == 11 &&
        field(shifted, "sequence").length == 2,
        "Mapping must recalculate offsets after variable-length fields grow."
    );
}

void test_flags_and_structures() {
    vector<byte> bytes(25, byte{0});
    bytes.back() = byte{0xa3};

    const auto map = make_packet_field_map({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "position"), bytes}, C2S);

    require(map.status == StructuredDecodeStatus::Complete && map.fields.size() == 5, "Movement flags must map their two named bits without duplicating a raw field.");
    require(
        field(map, "x").length == 8 &&
        field(map, "flags.onGround").value == "true" &&
        packet_field_byte_mask(field(map, "flags.onGround"), 24) == 1 &&
        packet_field_byte_mask(field(map, "flags.hasHorizontalCollision"), 24) == 2,
        "Each named flag must map only its own bit; reserved bits must remain unclaimed."
    );
    require(overlapping(map, 24) == vector<string>{"flags.onGround", "flags.hasHorizontalCollision"}, "Both flags must be discoverable from their shared byte.");

    const auto click = m1tmc::test::v772::window_click_packet();
    const auto nested = make_packet_field_map(click, C2S);

    require(
        nested.status == StructuredDecodeStatus::Complete &&
        field(nested, "changedSlots.length").offset == 6 &&
        !field(nested, "changedSlots.length").encoding &&
        field(nested, "changedSlots[0].location").offset == 7 &&
        field(nested, "cursorItem.value.itemId").offset == 11 &&
        field(nested, "cursorItem.value.itemId").length == 2,
        "Array lengths, nested values and option discriminators must keep their exact paths and ranges."
    );
    require(
        !field(nested, "cursorItem.present").encoding &&
        overlapping(nested, 10) == vector<string>{"cursorItem.present"},
        "Structural presence bytes must remain identifiable without pretending to be editable scalars."
    );

    const MinecraftPacket name{m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "name_item"), {byte{3}, byte{'a'}, byte{'b'}, byte{'c'}}};

    const auto text = make_packet_field_map(name, C2S);

    require(
        field(text, "name").offset == 0 &&
        field(text, "name").length == 4 &&
        overlapping(text, 0) == vector<string>{"name", "name.length"} &&
        overlapping(text, 1) == vector<string>{"name"},
        "String ranges must include the prefix and separately identify the length byte."
    );
}

void test_unknown_and_invalid_layouts() {
    require(make_packet_field_map({32767, {byte{0}, byte{1}}}, C2S).fields.empty(), "Unknown packet bytes must not acquire invented semantic fields.");
    require(make_packet_field_map(digging(), {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, PacketDirection::ClientToServer}).fields.empty(), "Unsupported versions must not borrow protocol 772 field maps.");

    const auto broken = make_packet_field_map({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "block_dig"), {byte{0}, byte{1}}}, C2S);

    require(
        broken.status == StructuredDecodeStatus::Malformed &&
        broken.fields.size() == 1 &&
        broken.fields[0].path == "status" &&
        overlapping(broken, 1).empty(),
        "Malformed packets may expose a decoded prefix but must not map missing fields."
    );

    const auto trailing = make_packet_field_map({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "flying"), {byte{1}, byte{2}}}, C2S);

    require(trailing.status != StructuredDecodeStatus::Complete, "Unexpected trailing bytes must retain the malformed status.");

    const auto empty = make_packet_field_map({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "tick_end"), {}}, C2S);

    require(empty.status == StructuredDecodeStatus::Complete && empty.fields.empty(), "Empty known packets must have a complete empty map.");

    const auto huge = make_packet_field_map({m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, PacketDirection::ClientToServer, "position"), vector<byte>(65537)}, C2S);

    require(huge.status == StructuredDecodeStatus::Partial && huge.fields.empty(), "Field mapping must preserve the payload size limit.");
}

void test_mask_boundaries() {
    PacketFieldRange range{"word", "packed", "0", 0, 8, m1tmc::PacketFieldEncoding{"packed_u", 0, 8, 64, 0, {}}};

    for (size_t offset = 0; offset < 8; ++offset) {
        require(packet_field_byte_mask(range, offset) == 255, "Full-width 64-bit masks must avoid undefined shifts.");
    }
    range.encoding->bits = 65;

    require(packet_field_byte_mask(range, 0) == 0, "Oversized bit masks must be rejected.");

    range.encoding->bits = 1;
    range.encoding->shift = 64;

    require(packet_field_byte_mask(range, 0) == 0, "Out-of-word bit shifts must be rejected.");

    range.encoding->shift = 0;
    range.encoding->length = 9;

    require(packet_field_byte_mask(range, 0) == 0, "Unsupported word lengths must not perform unsafe shifts.");
}

}

int main() {
    test_packed_coordinates();
    test_flags_and_structures();
    test_unknown_and_invalid_layouts();
    test_mask_boundaries();
}
