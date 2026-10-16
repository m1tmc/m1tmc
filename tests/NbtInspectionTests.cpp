#include "TestSupport.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <bit>
#include <stdexcept>

using m1tmc::test::append_big_endian;
using m1tmc::test::append_nbt_tag;
using m1tmc::test::append_nbt_text;
using m1tmc::test::require;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::PacketField;
using m1tmc::StructuredDecodeStatus;
using m1tmc::decode_packet_structure;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

auto decode(const vector<byte>& bytes, string_view name = "kick_disconnect") {
    const auto& names = m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
    for (size_t id = 0; id < names.size(); ++id) {
        if (names[id] == name) {
            return decode_packet_structure({static_cast<std::int32_t>(id), bytes},
                {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ServerToClient});
        }
    }
    throw std::runtime_error("Missing fixture packet");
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

vector<byte> fixture() {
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

void test_tags_and_ranges() {
    const auto bytes = fixture();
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

    for (size_t size = 0; size < bytes.size(); ++size) {
        const auto truncated = decode(vector<byte>(bytes.begin(), bytes.begin() + size));

        require(truncated.status == StructuredDecodeStatus::Malformed, "Every truncated valid NBT fixture must be malformed.");

        ranges(truncated.fields, size);
    }
    auto trailing = bytes;
    trailing.push_back(byte{0});

    require(decode(trailing).status == StructuredDecodeStatus::Malformed, "Trailing bytes must not be swallowed by NBT.");

    vector<byte> chat{byte{8}};
    append_nbt_text(chat, "hello");
    chat.push_back(byte{1});
    decoded = decode(chat, "system_chat");

    require(decoded.status == StructuredDecodeStatus::Complete && decoded.fields.back().name == "isActionBar" && decoded.fields.back().value == "true",
        "NBT must stop before subsequent packet fields.");
    require(decode({byte{7}, byte{0}}, "nbt_query_response").status == StructuredDecodeStatus::Complete, "Optional NBT End must represent absence.");

    vector<byte> query{byte{7}};
    query.insert(query.end(), bytes.begin(), bytes.end());

    require(decode(query, "nbt_query_response").status == StructuredDecodeStatus::Complete, "Present optional NBT must decode identically to anonymous NBT.");
}

void test_strings_and_limits() {
    vector<byte> encoded{byte{8}};
    append_nbt_text(encoded, string("\xc0\x80\xed\xa0\xbd\xed\xb8\x80\x1b", 9));
    auto decoded = decode(encoded);

    require(decoded.status == StructuredDecodeStatus::Complete, "Modified UTF-8 NUL and surrogate code units must be accepted.");

    const auto description = m1tmc::describe_packet_structure(decoded, encoded.size());

    require(description.contains("\\u0000") && description.contains("\\ud83d\\ude00") && description.find('\x1b') == string::npos,
        "Unicode and terminal controls must be escaped safely.");

    const vector<vector<byte>> malformed_packets{{byte{13}},
        {byte{8}, byte{0}, byte{1}, byte{0x80}},
        {byte{8}, byte{0}, byte{2}, byte{0xc2}, byte{0x20}},
        {byte{8}, byte{0}, byte{4}, byte{0xf0}, byte{0x9f}, byte{0x98}, byte{0x80}},
        {byte{7}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}},
        {byte{9}, byte{0}, byte{0}, byte{0}, byte{0}, byte{1}},
        {byte{9}, byte{13}, byte{0}, byte{0}, byte{0}, byte{0}}};
    for (const auto& value : malformed_packets) {
        require(decode(value).status == StructuredDecodeStatus::Malformed, "Invalid NBT tags, lengths and strings must fail explicitly.");
    }

    require(decode({byte{9}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}}).status == StructuredDecodeStatus::Complete, "Empty End-typed lists must consume their headers.");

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
    decoded = decode(nested);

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

}

int main() {
    test_tags_and_ranges();
    test_strings_and_limits();
}
