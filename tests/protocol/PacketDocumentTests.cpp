// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketJsonEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <span>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::append_big_endian;
using m1tmc::test::append_nbt_tag;
using m1tmc::test::append_nbt_text;
using m1tmc::test::require;

namespace {

using m1tmc::edit_packet_document;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::read_packet_document;
using nlohmann::json;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

constexpr PacketContext S2C{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

std::int32_t identifier(string_view name, PacketDirection direction = PacketDirection::ServerToClient) {
    const auto names = direction == PacketDirection::ServerToClient ? std::span<const string_view>(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES)
                                                                    : std::span<const string_view>(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES);
    for (size_t index = 0; index < names.size(); ++index) {
        if (names[index] == name) {
            return static_cast<std::int32_t>(index);
        }
    }
    throw std::runtime_error("Fixture name missing.");
}

json read(const MinecraftPacket& packet, string_view path, const PacketContext& context = S2C) {
    const auto document = read_packet_document(packet, context, path);

    require(document.has_value(), document ? "" : document.error());

    return json::parse(document->text);
}

MinecraftPacket replaced(const MinecraftPacket& packet, string_view path, const json& value, const PacketContext& context = S2C) {
    const auto bytes = edit_packet_document(packet, context, path, value.dump(2));

    require(bytes.has_value(), bytes ? "" : bytes.error());

    return {packet.identifier, *bytes};
}

void test_compound_round_trip() {
    vector<byte> bytes{byte{10}};
    append_nbt_tag(bytes, 8, "duplicate");
    append_nbt_text(bytes, string(400, 'x'));
    append_nbt_tag(bytes, 4, "duplicate");
    append_big_endian(bytes, 0x7fffffffffffffffULL, 8);
    append_nbt_tag(bytes, 7, "array");
    append_big_endian(bytes, 200, 4);
    for (unsigned index = 0; index < 200; ++index) {
        append_big_endian(bytes, index & 127, 1);
    }
    append_nbt_tag(bytes, 9, "list");
    append_big_endian(bytes, 3, 1);
    append_big_endian(bytes, 2, 4);
    append_big_endian(bytes, 1, 4);
    append_big_endian(bytes, 2, 4);
    append_nbt_tag(bytes, 10, "nested");
    append_nbt_tag(bytes, 8, "text");
    append_nbt_text(bytes, "hello");
    append_big_endian(bytes, 0, 1);
    append_big_endian(bytes, 0, 1);
    append_big_endian(bytes, 1, 1);
    MinecraftPacket packet{identifier("system_chat"), bytes};

    require(m1tmc::decode_packet_structure(packet, S2C).status == m1tmc::StructuredDecodeStatus::Partial,
        "Normal inspection must retain its small preview budget.");

    const auto paths = m1tmc::packet_document_paths(packet, S2C);

    require(paths && *paths == vector<string>{"content"}, "Discovery must select the whole NBT tree rather than its descendant strings.");

    auto document = read(packet, "content");

    require(document["value"][0]["value"] == string(400, 'x') && document["value"][1]["value"] == 9223372036854775807LL &&
            document["value"][2]["value"].size() == 200,
        "Full documents must preserve long strings, exact longs, duplicate names and arrays beyond the preview limit.");
    require(replaced(packet, "content", document).payload == bytes, "An untouched document must preserve original wire bytes.");

    document["value"][0]["value"] = "changed";
    document["value"][2]["value"].push_back(-128);
    document["value"][3]["value"].push_back(json{{"type", "int"}, {"value", 3}});
    document["value"][4]["value"].push_back(json{{"name", "added"}, {"type", "string"}, {"value", "new"}});
    document["value"].erase(document["value"].begin() + 1);
    const auto changed = replaced(packet, "content", document);

    require(changed.payload.back() == byte{1} && packet.payload == bytes, "A full NBT replacement must preserve following packet bytes and the original.");
    require(read(changed, "content") == document, "Structural changes must round-trip, including list lengths and compound members.");

    const auto named = read(changed, "content.value[0]");

    require(named["name"] == "duplicate" && named["value"] == "changed", "Named tags must open as complete typed documents.");
}

void test_nested_item_document() {
    vector<byte> bytes{byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{1}, byte{1}, byte{5}, byte{8}};
    append_nbt_text(bytes, "test");
    append_big_endian(bytes, 2, 1);
    append_big_endian(bytes, 0, 1);
    const MinecraftPacket packet{identifier("window_items"), bytes};
    const string path = "items[0].anonymous.components[0].data";
    const auto paths = m1tmc::packet_document_paths(packet, S2C);

    require(paths && *paths == vector<string>{path}, "Document discovery must reach NBT inside dependent item-component arrays.");

    auto value = read(packet, path);

    require(value["type"] == "string" && value["value"] == "test", "The complete item-name NBT must load.");

    value["value"] = "longer custom name";
    const auto changed = replaced(packet, path, value);

    require(read(changed, path) == value, "A resized nested item NBT document must round-trip.");
    require(std::equal(bytes.begin(), bytes.begin() + 8, changed.payload.begin()) && changed.payload[changed.payload.size() - 2] == byte{2} &&
            changed.payload.back() == byte{0},
        "Item counts, removed components and the carried item must remain unchanged.");
    require(packet.payload == bytes && replaced(packet, path, read(packet, path)).payload == bytes,
        "Opening and saving an unchanged item document must preserve every original byte.");

    const MinecraftPacket click{identifier("window_click", PacketDirection::ClientToServer),
        {byte{1}, byte{1}, byte{0}, byte{16}, byte{0}, byte{0}, byte{1}, byte{0}, byte{16}, byte{0}, byte{1}, byte{0x90}, byte{7}, byte{2}, byte{0}, byte{0}}};
    const auto click_paths = m1tmc::packet_document_paths(click, C2S);

    require(click_paths && click_paths->empty(), "A hashed inventory-click payload without text or NBT must not invent a document.");
}

void test_scalar_types_and_unicode() {
    constexpr size_t SCALAR_BYTE_COUNTS[]{0, 1, 2, 4, 8, 4, 8};
    for (unsigned type = 0; type <= 12; ++type) {
        vector<byte> bytes{static_cast<byte>(type)};
        if (type <= 6 && type) {
            append_big_endian(bytes, 0, SCALAR_BYTE_COUNTS[type]);
        } else if (type == 8) {
            append_nbt_text(bytes, "x");
        } else if (type == 10) {
            append_big_endian(bytes, 0, 1);
        } else if (type != 0) {
            if (type == 9) {
                append_big_endian(bytes, 0, 1);
            }
            append_big_endian(bytes, 0, 4);
        }
        const MinecraftPacket packet{identifier("kick_disconnect"), bytes};
        const auto document = read(packet, "reason");

        require(replaced(packet, "reason", document).payload == bytes, "Every NBT type must support an exact unchanged round-trip.");
    }
    const MinecraftPacket packet{identifier("kick_disconnect"), {byte{8}, byte{0}, byte{1}, byte{'x'}}};
    const auto unicode = m1tmc::edit_packet_field(packet, S2C, "reason.value=\"\\u0000\\u00e9\\ud83d\\ude00\"");

    require(unicode.has_value(), "Unicode fixture must encode.");

    const MinecraftPacket fixture{packet.identifier, *unicode};
    auto document = read(fixture, "reason");
    document["value"] = document["value"].get<string>() + "more";
    const auto changed = replaced(fixture, "reason", document);

    require(read(changed, "reason") == document, "Modified UTF-8 must preserve NUL, BMP characters and surrogate pairs.");

    const MinecraftPacket unpaired{packet.identifier, {byte{8}, byte{0}, byte{3}, byte{0xed}, byte{0xa0}, byte{0x80}}};
    auto units = read(unpaired, "reason");

    require(units["value"]["utf16"][0] == 55296, "Unpaired UTF-16 must be retained without lossy replacement.");

    units["value"]["utf16"].push_back(65);

    require(read(replaced(unpaired, "reason", units), "reason") == units, "Explicit UTF-16 units must round-trip.");
}

void test_float_bits() {
    vector<byte> bytes{byte{10}};
    append_nbt_tag(bytes, 5, "nan");
    append_big_endian(bytes, 0x7fc01234, 4);
    append_nbt_tag(bytes, 6, "infinity");
    append_big_endian(bytes, 0x7ff0000000000000ULL, 8);
    append_nbt_tag(bytes, 5, "zero");
    append_big_endian(bytes, 0x80000000, 4);
    append_big_endian(bytes, 0, 1);
    const MinecraftPacket packet{identifier("kick_disconnect"), bytes};
    auto document = read(packet, "reason");

    require(document["value"][0]["value"] == "bits:0x7fc01234" && document["value"][1]["value"] == "bits:0x7ff0000000000000",
        "Nonfinite floats must expose exact bits.");

    document["value"][2]["value"] = 0.0;
    const auto changed = replaced(packet, "reason", document);

    require(changed.payload != bytes && std::equal(bytes.begin(), bytes.end() - 5, changed.payload.begin()),
        "Changing signed zero must preserve neighbouring NaN payloads and infinity.");
    require(read(changed, "reason")["value"][0]["value"] == "bits:0x7fc01234", "Nonfinite float bits must survive rebuilding.");
}

MinecraftPacket string_packet(string_view value) {
    vector<byte> bytes;
    for (size_t length = value.size();;) {
        bytes.push_back(static_cast<byte>((length & 127) | (length >= 128 ? 128 : 0)));
        length >>= 7;
        if (!length) {
            break;
        }
    }
    for (unsigned char item : value) {
        bytes.push_back(static_cast<byte>(item));
    }
    return {identifier("name_item", PacketDirection::ClientToServer), bytes};
}

void test_json_and_strings() {
    json value{{"long", string(9000, 'z')}, {"nested", json{{"coordinates", {1, 2, 3}}}}};
    const auto packet = string_packet(value.dump());
    const auto document = read_packet_document(packet, C2S, "name");

    require(document && document->format == m1tmc::PacketDocumentFormat::Json && json::parse(document->text) == value,
        "JSON fields must load the entire existing document, beyond the single-field edit limit.");

    value["nested"]["coordinates"][0] = 9;
    const auto changed = replaced(packet, "name", value, C2S);

    require(read(changed, "name", C2S) == value, "JSON edits must rebuild string byte lengths.");

    const string duplicate = "{\n \"same\": 1,\n \"same\": 2,\n \"spaced\": true\n}";
    const auto duplicate_packet = string_packet(duplicate);
    const auto duplicate_document = read_packet_document(duplicate_packet, C2S, "name");

    require(duplicate_document && duplicate_document->text == duplicate, "Complete JSON loading must preserve formatting and repeated keys.");

    const auto duplicate_edit = edit_packet_document(duplicate_packet, C2S, "name", "{\n \"same\": 1,\n \"same\": 3,\n \"spaced\": true\n}");

    require(duplicate_edit.has_value(), "Repeated JSON keys must remain editable.");

    const auto duplicate_result = read_packet_document({duplicate_packet.identifier, *duplicate_edit}, C2S, "name");

    require(duplicate_result && duplicate_result->text.contains("\"same\": 1") && duplicate_result->text.contains("\"same\": 3"),
        "JSON apply must preserve the edited text rather than collapsing repeated keys.");

    const auto plain = string_packet(string(10000, 'a'));
    const auto opened = read_packet_document(plain, C2S, "name");

    require(opened && opened->format == m1tmc::PacketDocumentFormat::String && json::parse(opened->text) == string(10000, 'a'),
        "Plain strings must open fully with JSON quoting.");
    require(!edit_packet_document(packet, C2S, "name", "{invalid") && !edit_packet_document(plain, C2S, "name", "123"),
        "Invalid JSON and unquoted string edits must be rejected.");
}

void test_rejections() {
    const MinecraftPacket packet{identifier("kick_disconnect"), {byte{10}, byte{0}}};
    for (const auto& value : {R"({"type":"unknown","value":0})", R"({"type":"byte","value":128})", R"({"type":"long","value":9223372036854775808})",
             R"({"type":"end","value":1})", R"({"type":"string","value":1})", R"({"type":"list","element":"int","value":[{"type":"string","value":"wrong"}]})",
             R"({"type":"compound","value":[{"type":"int","value":1}]})", R"({"type":"byte_array","value":[1.5]})",
             R"({"type":"compound","value":[],"typo":1})"})
        require(!edit_packet_document(packet, S2C, "reason", value), "Invalid NBT documents must not apply.");
    require(!read_packet_document(packet, S2C, "missing") && !read_packet_document({32767, {}}, S2C, "reason"),
        "Unknown layouts and paths must not invent a document.");

    const auto huge = json{{"type", "string"}, {"value", string(65536, 'x')}};

    require(!edit_packet_document(packet, S2C, "reason", huge.dump()), "Oversized NBT values must not apply.");
    require(!edit_packet_document(packet, S2C, "reason", string(4194305, ' ')), "Editor input size must remain bounded.");

    const auto deep = string(300, '[') + "0" + string(300, ']');

    require(!edit_packet_document(packet, S2C, "reason", deep), "JSON depth limits must stop excessive nesting before building the whole tree.");
}

MinecraftPacket block_dig_packet() {
    vector<byte> bytes{byte{0}};
    append_big_endian(bytes, (std::uint64_t{915} << 38) | (std::uint64_t{419} << 12) | 114, 8);
    append_big_endian(bytes, 1, 1);
    append_big_endian(bytes, 1, 1);
    return {identifier("block_dig", PacketDirection::ClientToServer), bytes};
}

json packet_json(const MinecraftPacket& packet, const PacketContext& context = C2S) {
    const auto text = m1tmc::read_packet_json(packet, context);

    require(text.has_value(), text ? "" : text.error());

    return json::parse(*text);
}

void test_packet_json_coordinates() {
    const auto packet = block_dig_packet();
    auto value = packet_json(packet);

    require(value == json{{"status", 0}, {"location", {{"x", 915}, {"y", 114}, {"z", 419}}}, {"face", 1}, {"sequence", 1}},
        "Binary packed coordinates must open as a complete, readable packet JSON object.");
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
    require(packet_json({packet.identifier, *edited}) == value && packet.payload == block_dig_packet().payload,
        "All edited fields must round-trip while the original packet stays unchanged.");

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
    require(!m1tmc::edit_packet_json(packet, C2S, R"({"status":0,"location":{"x":915,"x":916,"y":114,"z":419},"face":1,"sequence":1})"),
        "Repeated packet JSON keys must be rejected rather than silently collapsed.");
    require(!m1tmc::edit_packet_json(packet, C2S, "{invalid") && !m1tmc::edit_packet_json(packet, C2S, string(4194305, ' ')),
        "Malformed and oversized packet JSON input must be rejected.");
    require(!m1tmc::edit_packet_json(packet, C2S, string(300, '[') + "0" + string(300, ']')), "Packet JSON parsing must enforce its nesting limit.");
    require(!m1tmc::read_packet_json({32767, {}}, C2S) && !m1tmc::read_packet_json({packet.identifier, {byte{0}}}, C2S) &&
            !m1tmc::read_packet_json(packet, {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, PacketDirection::ClientToServer}),
        "Unknown, malformed and unsupported packet layouts must remain unavailable for JSON editing.");
}

void test_packet_json_flags_and_numbers() {
    vector<byte> bytes;
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(1.25), 8);
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(64.0), 8);
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(-2.5), 8);
    append_big_endian(bytes, 0xa2, 1);
    const MinecraftPacket position{identifier("position", PacketDirection::ClientToServer), bytes};
    auto value = packet_json(position);

    require(value["flags"] == json{{"onGround", false}, {"hasHorizontalCollision", true}},
        "Known flags must be readable booleans without a conflicting raw field.");

    value["x"] = 0.1;
    value["flags"]["onGround"] = true;
    value["flags"]["hasHorizontalCollision"] = false;
    const auto edited = m1tmc::edit_packet_json(position, C2S, value.dump());

    require(edited && edited->back() == byte{0xa1} && packet_json({position.identifier, *edited}) == value,
        "Editing known flag bits must merge changes and preserve reserved bits.");

    value["flags"]["onGround"] = 1;

    require(!m1tmc::edit_packet_json(position, C2S, value.dump()), "Boolean flags must reject integers.");

    bytes.clear();
    append_big_endian(bytes, 0x7fc00123, 4);
    append_big_endian(bytes, 0, 4);
    append_big_endian(bytes, 0, 1);
    const MinecraftPacket look{identifier("look", PacketDirection::ClientToServer), bytes};
    value = packet_json(look);

    require(value["yaw"].is_string() && m1tmc::edit_packet_json(look, C2S, value.dump()) == bytes,
        "Non-finite floats must keep their exact original bits when unchanged.");

    value["pitch"] = 0.1;
    const auto rounded = m1tmc::edit_packet_json(look, C2S, value.dump());
    vector<byte> expected(bytes.begin(), bytes.begin() + 4);
    append_big_endian(expected, std::bit_cast<std::uint32_t>(0.1f), 4);
    append_big_endian(expected, 0, 1);

    require(rounded && *rounded == expected, "Float edits must accept normal f32 rounding without altering another field's NaN bits.");

    bytes.clear();
    append_big_endian(bytes, 0x7fffffffffffffffULL, 8);
    const MinecraftPacket keep_alive{identifier("keep_alive", PacketDirection::ClientToServer), bytes};
    value = packet_json(keep_alive);

    require(value["keepAliveId"] == 9223372036854775807LL, "Packet JSON must preserve exact integers larger than double precision.");

    value["keepAliveId"] = -9223372036854775807LL;
    const auto negative = m1tmc::edit_packet_json(keep_alive, C2S, value.dump());

    require(negative && packet_json({keep_alive.identifier, *negative}) == value, "Signed 64-bit edits must round-trip without losing precision.");

    const MinecraftPacket noncanonical{identifier("close_window", PacketDirection::ClientToServer), {byte{0x81}, byte{0}}};

    require(m1tmc::edit_packet_json(noncanonical, C2S, packet_json(noncanonical).dump()) == noncanonical.payload,
        "Untouched noncanonical VarInts must pass byte-for-byte.");

    const MinecraftPacket empty{identifier("tick_end", PacketDirection::ClientToServer), {}};

    require(packet_json(empty) == json::object() && m1tmc::edit_packet_json(empty, C2S, "{}") == empty.payload,
        "Empty known packets must open as empty JSON objects.");
}

void test_packet_json_arrays() {
    const MinecraftPacket packet{identifier("window_click", PacketDirection::ClientToServer),
        {byte{1}, byte{1}, byte{0}, byte{16}, byte{0}, byte{0}, byte{1}, byte{0}, byte{16}, byte{0}, byte{1}, byte{0x90}, byte{7}, byte{2}, byte{0}, byte{0}}};
    auto value = packet_json(packet);

    require(value["changedSlots"].is_array() && value["changedSlots"].size() == 1 && value["cursorItem"]["value"]["itemId"] == 912,
        "Nested container and option values must be readable without synthetic length fields.");

    value["slot"] = 17;
    value["changedSlots"][0]["location"] = 17;
    value["cursorItem"]["value"]["itemCount"] = 3;
    const auto edited = m1tmc::edit_packet_json(packet, C2S, value.dump());
    auto expected = packet.payload;
    expected[3] = expected[8] = byte{17};
    expected[13] = byte{3};

    require(edited && *edited == expected && packet_json({packet.identifier, *edited}) == value,
        "Nested array and option scalar edits must rewrite only their encoded bytes.");

    value["changedSlots"].push_back(value["changedSlots"][0]);

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Array size changes must be rejected until structural packet editing is supported.");

    value = packet_json(packet);
    value["cursorItem"]["present"] = false;

    require(!m1tmc::edit_packet_json(packet, C2S, value.dump()), "Presence changes must not produce a different packet layout.");

    const auto named = string_packet("{\"text\":\"existing\"}");
    const auto text = packet_json(named);

    require(text["name"] == "{\"text\":\"existing\"}", "Packet JSON strings must come from their entire wire value rather than an inspection preview.");
}

void test_adjacent_string_edits_preserve_original_bytes() {
    vector<byte> bytes(8, byte{0});
    bytes.push_back(byte{1});
    bytes.insert(bytes.end(), {byte{0x81}, byte{0}, byte{'a'}, byte{0x81}, byte{0}, byte{'b'}, byte{0x80}, byte{0}, byte{3}, byte{'e'}, byte{'n'}, byte{'d'}});
    const MinecraftPacket packet{identifier("update_sign", PacketDirection::ClientToServer), bytes};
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
    require(packet_json({packet.identifier, *edited}) == value && packet.payload == bytes,
        "Unicode and NUL string edits must round-trip without changing the original packet.");
}

}

int main() {
    test_compound_round_trip();
    test_nested_item_document();
    test_scalar_types_and_unicode();
    test_float_bits();
    test_json_and_strings();
    test_rejections();
    test_packet_json_coordinates();
    test_packet_json_flags_and_numbers();
    test_packet_json_arrays();
    test_adjacent_string_edits_preserve_original_bytes();
}
