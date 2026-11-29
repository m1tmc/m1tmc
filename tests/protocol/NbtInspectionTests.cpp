// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <bit>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::append_big_endian;
using m1tmc::test::append_nbt_tag;
using m1tmc::test::append_nbt_text;
using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::PacketField;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

auto decode(const vector<byte>& bytes, string_view name = "kick_disconnect") {
    const auto identifier = m1tmc::test::play_packet_identifier(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::PacketDirection::ServerToClient, name);

    return decode_packet_structure({identifier, bytes}, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ServerToClient});
}

void ranges(const vector<PacketField>& fields, size_t size) {
    for (const auto& field : fields) {
        require(field.offset <= size && field.length <= size - field.offset, "NBT ranges must remain inside the payload.");

        if (field.name == "tag" || field.name == "name" || field.name == "length" || field.name == "element_type") {
            require(!field.encoding, "NBT structural fields must remain read-only.");
        }

        ranges(field.children, size);
    }
}

const PacketField& child(const PacketField& field, string_view name) {
    for (const auto& value : field.children) {
        if (value.name == name) {
            return value;
        }
    }

    throw std::runtime_error("Missing NBT field " + string(name));
}

vector<byte> all_tag_types_fixture() {
    vector<byte> bytes{byte{10}};

    append_nbt_tag(bytes, 1, "byte");
    append_big_endian(bytes, 255, 1);

    append_nbt_tag(bytes, 2, "short");
    append_big_endian(bytes, 65534, 2);

    append_nbt_tag(bytes, 3, "int");
    append_big_endian(bytes, 42, 4);

    append_nbt_tag(bytes, 4, "long");
    append_big_endian(bytes, 0xffffffffffffffffULL, 8);

    append_nbt_tag(bytes, 5, "float");
    append_big_endian(bytes, std::bit_cast<std::uint32_t>(1.5f), 4);

    append_nbt_tag(bytes, 6, "double");
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(-2.25), 8);

    append_nbt_tag(bytes, 7, "bytes");
    append_big_endian(bytes, 2, 4);
    append_big_endian(bytes, 0x7fff, 2);

    append_nbt_tag(bytes, 8, "text");
    append_nbt_text(bytes, "hello");

    append_nbt_tag(bytes, 9, "list");
    append_big_endian(bytes, 3, 1);
    append_big_endian(bytes, 2, 4);
    append_big_endian(bytes, 5, 4);
    append_big_endian(bytes, 6, 4);

    append_nbt_tag(bytes, 10, "nested");

    append_nbt_tag(bytes, 8, "name");
    append_nbt_text(bytes, "inside");

    append_nbt_tag(bytes, 0, "");

    append_nbt_tag(bytes, 11, "ints");
    append_big_endian(bytes, 1, 4);
    append_big_endian(bytes, 0x80000000, 4);

    append_nbt_tag(bytes, 12, "longs");
    append_big_endian(bytes, 1, 4);
    append_big_endian(bytes, 9, 8);

    append_nbt_tag(bytes, 0, "");

    return bytes;
}

void test_all_nbt_tag_values_and_ranges() {
    const auto bytes = all_tag_types_fixture();
    const auto saved = bytes;

    auto decoded = decode(bytes);

    require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == bytes.size() && bytes == saved, "All NBT tag types must decode without modifying input.");

    ranges(decoded.fields, bytes.size());
    const auto& root = child(decoded.fields.at(0), "value");

    require(child(child(root, "[0]"), "value").value == "-1", "NBT bytes must be signed.");
    require(child(child(root, "[1]"), "value").value == "-2", "NBT shorts must be signed.");
    require(child(child(root, "[3]"), "value").value == "-1", "NBT longs must preserve signed values.");
    require(child(child(root, "[4]"), "value").value == "1.5", "NBT floats must use big-endian encoding.");
    require(child(child(root, "[5]"), "value").value == "-2.25", "NBT doubles must decode.");
    require(child(child(root, "[7]"), "name").value == "\"text\"", "Compound names must be readable fields.");
    require(child(child(root, "[7]"), "value").value == "\"hello\"", "Strings must consume unsigned-short lengths.");
    require(child(child(root, "[8]"), "value").children.size() == 4, "NBT lists must show type, count and elements.");
    require(child(child(child(root, "[10]"), "value"), "[0]").value == "-2147483648", "NBT integer arrays must preserve signed values.");
}

void test_nbt_rejects_truncated_and_trailing_bytes() {
    const auto bytes = all_tag_types_fixture();

    for (size_t size = 0; size < bytes.size(); ++size) {
        const auto truncated = decode(vector<byte>(bytes.begin(), bytes.begin() + size));

        require(truncated.status == StructuredDecodeStatus::Malformed, "Every truncated valid NBT fixture must be malformed.");

        ranges(truncated.fields, size);
    }

    auto trailing = bytes;
    trailing.push_back(byte{0});

    require(decode(trailing).status == StructuredDecodeStatus::Malformed, "Trailing bytes must not be swallowed by NBT.");
}

void test_nbt_stops_before_subsequent_packet_fields() {
    vector<byte> chat{byte{8}};
    append_nbt_text(chat, "hello");
    chat.push_back(byte{1});

    const auto decoded = decode(chat, "system_chat");

    require(
        decoded.status == StructuredDecodeStatus::Complete &&
        decoded.fields.back().name == "isActionBar" &&
        decoded.fields.back().value == "true",
        "NBT must stop before subsequent packet fields."
    );
}

void test_optional_nbt_root() {
    const auto bytes = all_tag_types_fixture();

    require(decode({byte{7}, byte{0}}, "nbt_query_response").status == StructuredDecodeStatus::Complete, "Optional NBT End must represent absence.");

    vector<byte> query{byte{7}};
    query.insert(query.end(), bytes.begin(), bytes.end());

    require(decode(query, "nbt_query_response").status == StructuredDecodeStatus::Complete, "Present optional NBT must decode identically to anonymous NBT.");
}

void test_modified_utf8_display_escapes_terminal_controls() {
    vector<byte> encoded{byte{8}};
    append_nbt_text(encoded, string("\xc0\x80\xed\xa0\xbd\xed\xb8\x80\x1b", 9));

    auto decoded = decode(encoded);

    require(decoded.status == StructuredDecodeStatus::Complete, "Modified UTF-8 NUL and surrogate code units must be accepted.");

    const auto description = m1tmc::describe_packet_structure(decoded, encoded.size());

    require(
        description.contains("\\u0000") &&
        description.contains("\\ud83d\\ude00") &&
        description.find('\x1b') == string::npos,
        "Unicode and terminal controls must be escaped safely."
    );
}

void test_nbt_rejects_invalid_tags_strings_and_collection_headers() {
    const vector<vector<byte>> malformed_packets{
        {byte{13}},
        {byte{8}, byte{0}, byte{1}, byte{0x80}},
        {byte{8}, byte{0}, byte{2}, byte{0xc2}, byte{0x20}},
        {byte{8}, byte{0}, byte{4}, byte{0xf0}, byte{0x9f}, byte{0x98}, byte{0x80}},
        {byte{7}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}},
        {byte{9}, byte{0}, byte{0}, byte{0}, byte{0}, byte{1}},
        {byte{9}, byte{13}, byte{0}, byte{0}, byte{0}, byte{0}}
    };

    for (const auto& value : malformed_packets) {
        require(decode(value).status == StructuredDecodeStatus::Malformed, "Invalid NBT tags, lengths and strings must fail explicitly.");
    }

    require(decode({byte{9}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}}).status == StructuredDecodeStatus::Complete, "Empty End-typed lists must consume their headers.");
}

void test_nbt_inspection_budgets() {
    vector<byte> large{byte{11}};
    append_big_endian(large, 129, 4);

    require(decode(large).status == StructuredDecodeStatus::Partial, "Large collections must stop at an inspection limit.");

    vector<byte> nested{byte{10}};

    for (size_t index = 0; index < 40; ++index) {
        append_nbt_tag(nested, 10, "");
    }

    for (size_t index = 0; index < 41; ++index) {
        append_nbt_tag(nested, 0, "");
    }

    auto decoded = decode(nested);

    require(decoded.status == StructuredDecodeStatus::Partial && decoded.message.contains("depth"), "Deep NBT must stop at the shared depth budget.");

    ranges(decoded.fields, nested.size());
    vector<byte> many{byte{10}};

    for (size_t index = 0; index < 128; ++index) {
        append_nbt_tag(many, 1, "");
        append_big_endian(many, 1, 1);
    }

    append_nbt_tag(many, 0, "");

    decoded = decode(many);

    require(decoded.status == StructuredDecodeStatus::Partial && decoded.message.contains("node"), "NBT must share the global node budget.");

    ranges(decoded.fields, many.size());
}

void test_nbt_modified_utf8_boundaries() {
    struct InvalidString {
        string_view name;
        vector<byte> bytes;
        size_t consumed;
        string_view message;
    };
    const vector<InvalidString> invalid{
        {"truncated length", {byte{8}, byte{0}}, 1, "Truncated field"},
        {"truncated content", {byte{8}, byte{0}, byte{2}, byte{'a'}}, 3, "Truncated field"},
        {"isolated continuation", {byte{8}, byte{0}, byte{1}, byte{0x80}}, 4, "Invalid NBT modified UTF-8"},
        {"truncated two-byte unit", {byte{8}, byte{0}, byte{1}, byte{0xc0}}, 4, "Invalid NBT modified UTF-8"},
        {"invalid continuation", {byte{8}, byte{0}, byte{2}, byte{0xc3}, byte{'a'}}, 5, "Invalid NBT modified UTF-8 continuation"},
        {"truncated three-byte unit", {byte{8}, byte{0}, byte{2}, byte{0xe2}, byte{0x82}}, 4, "Invalid NBT modified UTF-8"},
        {"four-byte UTF-8 unit", {byte{8}, byte{0}, byte{4}, byte{0xf0}, byte{0x9f}, byte{0x98}, byte{0x80}}, 4, "Invalid NBT modified UTF-8"}
    };

    for (const auto& example : invalid) {
        const auto decoded = m1tmc::decode_nbt_structure(example.bytes);
        const auto context = string(example.name) + ": ";

        require(decoded.status == StructuredDecodeStatus::Malformed, context + "An incomplete or invalid modified UTF-8 string must be malformed.");
        require(decoded.consumed == example.consumed, context + "A string failure must preserve the first failing byte boundary.");
        require(decoded.message.starts_with(example.message), context + "A string failure must identify its bounds or encoding error.");
        ranges(decoded.fields, example.bytes.size());
    }

    const vector<byte> encoded{
        byte{8},
        byte{0},
        byte{11},
        byte{'a'},
        byte{0xc0},
        byte{0x80},
        byte{0xc3},
        byte{0xa9},
        byte{0xed},
        byte{0xa0},
        byte{0xbd},
        byte{0xed},
        byte{0xb8},
        byte{0x80}
    };

    const auto decoded = m1tmc::decode_nbt_structure(encoded);

    require(decoded.status == StructuredDecodeStatus::Complete, "Modified UTF-8 must accept encoded NUL and UTF-16 surrogate code units.");
    require(decoded.consumed == encoded.size(), "A valid NBT string must consume its exact byte length.");

    const auto& value = child(decoded.fields.front(), "value");

    require(value.value == "\"a\\u0000\\u00e9\\ud83d\\ude00\"", "A string preview must escape non-ASCII UTF-16 code units independently.");
    require(value.encoding && value.encoding->offset == 1 && value.encoding->length == encoded.size() - 1, "Editable string evidence must retain the length prefix and all encoded bytes.");
}

void test_nbt_string_preview_still_validates_remaining_bytes() {
    vector<byte> bytes{byte{8}};
    m1tmc::test::append_nbt_text(bytes, string(300, 'a'));

    const auto complete = m1tmc::decode_nbt_structure(bytes);

    require(complete.status == StructuredDecodeStatus::Complete, "Truncating a display preview must not truncate the decoded string.");
    require(complete.consumed == bytes.size(), "A preview must consume bytes beyond its display limit.");
    require(child(complete.fields.front(), "value").value.ends_with("... (preview)\""), "Long strings must identify their display truncation.");

    bytes.back() = byte{0x80};

    const auto malformed = m1tmc::decode_nbt_structure(bytes);

    require(malformed.status == StructuredDecodeStatus::Malformed, "Invalid bytes beyond the display limit must still fail decoding.");
    require(!child(malformed.fields.front(), "value").encoding, "A malformed preview must not expose an editable string encoding.");
}

}

int main() {
    test_all_nbt_tag_values_and_ranges();
    test_nbt_rejects_truncated_and_trailing_bytes();
    test_nbt_stops_before_subsequent_packet_fields();
    test_optional_nbt_root();
    test_modified_utf8_display_escapes_terminal_controls();
    test_nbt_rejects_invalid_tags_strings_and_collection_headers();
    test_nbt_inspection_budgets();
    test_nbt_modified_utf8_boundaries();
    test_nbt_string_preview_still_validates_remaining_bytes();
}
