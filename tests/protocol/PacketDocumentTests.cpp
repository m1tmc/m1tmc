// SPDX-License-Identifier: MPL-2.0

#include "ProtocolTestSupport.hpp"
#include "PacketJsonTests.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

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
    return m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, direction, name);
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

    require(m1tmc::decode_packet_structure(packet, S2C).status == m1tmc::StructuredDecodeStatus::Partial, "Normal inspection must retain its small preview budget.");

    const auto paths = m1tmc::packet_document_paths(packet, S2C);

    require(paths && *paths == vector<string>{"content"}, "Discovery must select the whole NBT tree rather than its descendant strings.");

    auto document = read(packet, "content");

    require(
        document["value"][0]["value"] == string(400, 'x') &&
        document["value"][1]["value"] == 9223372036854775807LL &&
        document["value"][2]["value"].size() == 200,
        "Full documents must preserve long strings, exact longs, duplicate names and arrays beyond the preview limit."
    );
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
    require(
        std::equal(bytes.begin(), bytes.begin() + 8, changed.payload.begin()) &&
        changed.payload[changed.payload.size() - 2] == byte{2} &&
        changed.payload.back() == byte{0},
        "Item counts, removed components and the carried item must remain unchanged."
    );
    require(packet.payload == bytes && replaced(packet, path, read(packet, path)).payload == bytes, "Opening and saving an unchanged item document must preserve every original byte.");

    const auto click = m1tmc::test::v772::window_click_packet();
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

    require(
        document["value"][0]["value"] == "bits:0x7fc01234" &&
        document["value"][1]["value"] == "bits:0x7ff0000000000000",
        "Nonfinite floats must expose exact bits."
    );

    document["value"][2]["value"] = 0.0;

    const auto changed = replaced(packet, "reason", document);

    require(changed.payload != bytes && std::equal(bytes.begin(), bytes.end() - 5, changed.payload.begin()), "Changing signed zero must preserve neighbouring NaN payloads and infinity.");
    require(read(changed, "reason")["value"][0]["value"] == "bits:0x7fc01234", "Nonfinite float bits must survive rebuilding.");
}

void test_json_and_strings() {
    json value{{"long", string(9000, 'z')}, {"nested", json{{"coordinates", {1, 2, 3}}}}};
    const auto packet = m1tmc::test::v772::name_item_packet(value.dump());
    const auto document = read_packet_document(packet, C2S, "name");

    require(document && document->format == m1tmc::PacketDocumentFormat::Json && json::parse(document->text) == value, "JSON fields must load the entire existing document, beyond the single-field edit limit.");

    value["nested"]["coordinates"][0] = 9;

    const auto changed = replaced(packet, "name", value, C2S);

    require(read(changed, "name", C2S) == value, "JSON edits must rebuild string byte lengths.");

    const string duplicate = "{\n \"same\": 1,\n \"same\": 2,\n \"spaced\": true\n}";
    const auto duplicate_packet = m1tmc::test::v772::name_item_packet(duplicate);
    const auto duplicate_document = read_packet_document(duplicate_packet, C2S, "name");

    require(duplicate_document && duplicate_document->text == duplicate, "Complete JSON loading must preserve formatting and repeated keys.");

    const auto duplicate_edit = edit_packet_document(duplicate_packet, C2S, "name", "{\n \"same\": 1,\n \"same\": 3,\n \"spaced\": true\n}");

    require(duplicate_edit.has_value(), "Repeated JSON keys must remain editable.");

    const auto duplicate_result = read_packet_document({duplicate_packet.identifier, *duplicate_edit}, C2S, "name");

    require(
        duplicate_result &&
        duplicate_result->text.contains("\"same\": 1") &&
        duplicate_result->text.contains("\"same\": 3"),
        "JSON apply must preserve the edited text rather than collapsing repeated keys."
    );

    const auto plain = m1tmc::test::v772::name_item_packet(string(10000, 'a'));
    const auto opened = read_packet_document(plain, C2S, "name");

    require(
        opened &&
        opened->format == m1tmc::PacketDocumentFormat::String &&
        json::parse(opened->text) == string(10000, 'a'),
        "Plain strings must open fully with JSON quoting."
    );
    require(!edit_packet_document(packet, C2S, "name", "{invalid") && !edit_packet_document(plain, C2S, "name", "123"), "Invalid JSON and unquoted string edits must be rejected.");
}

void test_rejections() {
    const MinecraftPacket packet{identifier("kick_disconnect"), {byte{10}, byte{0}}};

    for (const auto& value : {
        R"({"type":"unknown","value":0})",
        R"({"type":"byte","value":128})",
        R"({"type":"long","value":9223372036854775808})",
        R"({"type":"end","value":1})",
        R"({"type":"string","value":1})",
        R"({"type":"list","element":"int","value":[{"type":"string","value":"wrong"}]})",
        R"({"type":"compound","value":[{"type":"int","value":1}]})",
        R"({"type":"byte_array","value":[1.5]})",
        R"({"type":"compound","value":[],"typo":1})"
    }) {
        require(!edit_packet_document(packet, S2C, "reason", value), "Invalid NBT documents must not apply.");
    }

    require(!read_packet_document(packet, S2C, "missing") && !read_packet_document({32767, {}}, S2C, "reason"), "Unknown layouts and paths must not invent a document.");

    const auto huge = json{{"type", "string"}, {"value", string(65536, 'x')}};

    require(!edit_packet_document(packet, S2C, "reason", huge.dump()), "Oversized NBT values must not apply.");
    require(!edit_packet_document(packet, S2C, "reason", string(4194305, ' ')), "Editor input size must remain bounded.");

    const auto deep = string(300, '[') + "0" + string(300, ']');

    require(!edit_packet_document(packet, S2C, "reason", deep), "JSON depth limits must stop excessive nesting before building the whole tree.");
}

}

int main() {
    using namespace m1tmc::test;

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
