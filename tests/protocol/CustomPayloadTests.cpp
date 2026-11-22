// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::edit_packet_field;
using m1tmc::encode_varint;
using m1tmc::find_custom_payload_schema;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::int32_t;
using std::runtime_error;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::vector;

void text(vector<byte>& bytes, string_view value) {
    const auto length = encode_varint(static_cast<int32_t>(value.size()));
    bytes.insert(bytes.end(), length.begin(), length.end());
    for (unsigned char character : value) {
        bytes.push_back(static_cast<byte>(character));
    }
}

MinecraftPacket packet(PacketDirection direction, string_view channel, string_view value) {
    const auto names = direction == PacketDirection::ClientToServer ? span<const string_view>(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES)
                                                                    : span<const string_view>(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES);
    vector<byte> bytes;
    text(bytes, channel);
    text(bytes, value);
    for (size_t id = 0; id < names.size(); ++id) {
        if (names[id] == "custom_payload") {
            return {static_cast<int32_t>(id), bytes};
        }
    }
    throw runtime_error("Missing Custom Payload packet");
}

void test_known_channels() {
    for (auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, direction};
        const auto original = packet(direction, "minecraft:brand", "vanilla");
        const auto saved = original.payload;
        const auto decoded = decode_packet_structure(original, context);

        require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == original.payload.size(),
            "Brand must decode completely in both Play directions.");
        require(original.payload == saved, "Channel inspection must preserve input bytes.");
        require(decoded.fields.size() == 2 && decoded.fields[0].name == "channel" && decoded.fields[1].name == "data",
            "Custom Payload envelope paths must stay stable.");

        const auto& brand = decoded.fields[1].children.at(0);

        require(brand.name == "brand" && brand.value == "\"vanilla\"" && brand.offset == 16 && brand.length == 8,
            "Channel fields must retain packet-relative ranges.");
        require(!decoded.fields[0].encoding, "Channel discriminator must remain read-only.");
        require(!edit_packet_field(original, context, "channel=\"other:channel\""), "Typed edits must not switch decoder schemas.");

        const auto edited = edit_packet_field(original, context, "data.brand=\"test\"");
        const auto expected = packet(direction, "minecraft:brand", "test");

        require(edited && *edited == expected.payload, "Explicit brand edits must rebuild only the selected string.");

        for (size_t size = 0; size < original.payload.size(); ++size) {
            auto truncated = original;
            truncated.payload.resize(size);

            require(decode_packet_structure(truncated, context).status == StructuredDecodeStatus::Malformed,
                "Truncated envelope or brand data must fail explicitly.");
        }
        auto trailing = original;
        trailing.payload.push_back(byte{0});

        require(decode_packet_structure(trailing, context).status == StructuredDecodeStatus::Malformed, "Brand trailing data must not be silently consumed.");

        auto invalid = original;
        invalid.payload.back() = byte{0xff};

        require(decode_packet_structure(invalid, context).status == StructuredDecodeStatus::Malformed, "Brand strings require valid UTF-8.");
    }
}

void test_opaque_and_contexts() {
    const PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
    for (const auto& channel : vector<string>{"lab:test", "minecraft:brand_extra", "Minecraft:brand", string(130, 'x')}) {
        const auto value = packet(context.direction, channel, "opaque");
        const auto decoded = decode_packet_structure(value, context);

        require(decoded.status == StructuredDecodeStatus::Partial && decoded.consumed == value.payload.size(),
            "Unknown channels must remain opaque, including long and lookalike names.");
        require(!find_custom_payload_schema(context, channel), "Channel lookup must be exact.");
        require(!edit_packet_field(value, context, "data.brand=\"test\""), "Opaque channels must not acquire typed fields.");
    }
    auto empty = packet(context.direction, "lab:test", "");
    empty.payload.pop_back();

    require(decode_packet_structure(empty, context).status == StructuredDecodeStatus::Partial, "Unknown empty channel data is still opaque.");

    const auto brand = packet(context.direction, "minecraft:brand", "");

    require(decode_packet_structure(brand, context).status == StructuredDecodeStatus::Complete, "Empty brand strings must remain distinct from missing data.");

    for (auto other : {PacketContext{m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, context.direction},
             PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Configuration, context.direction},
             PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, static_cast<PacketDirection>(99)}}) {
        require(!find_custom_payload_schema(other, "minecraft:brand"), "Channel schemas must not leak to unsupported contexts.");
        require(decode_packet_structure(brand, other).status == StructuredDecodeStatus::Unknown, "Unsupported contexts must remain opaque.");
    }
}

void test_configuration_envelope() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const PacketContext context{definition.version, ProtocolState::Configuration, PacketDirection::ServerToClient};
        const auto identifier = m1tmc::get_configuration_custom_payload_identifier(context);
        if (!identifier) {
            require(decode_packet_structure({0, {}}, context).status == StructuredDecodeStatus::Unknown,
                "Versions without a Configuration custom payload definition must not borrow another layout.");
            continue;
        }
        for (const auto& channel : {string("example:opaque"), string("minecraft:brand"), string(130, 'x')}) {
            vector<byte> payload;
            text(payload, channel);
            const auto offset = payload.size();
            payload.insert(payload.end(), {byte{0}, byte{255}, byte{0x80}, byte{7}});
            const MinecraftPacket original{*identifier, payload};
            const auto decoded = decode_packet_structure(original, context);
            require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == payload.size() && decoded.fields.size() == 2,
                "Configuration envelopes must decode completely without interpreting plugin bytes, including brand data.");
            require(decoded.fields[0].name == "channel" && decoded.fields[0].encoding->kind == "string" && decoded.fields[1].name == "data" &&
                    decoded.fields[1].offset == offset && decoded.fields[1].length == 4 && decoded.fields[1].children.empty() && !decoded.fields[1].encoding,
                "Opaque data must start immediately after the observed channel prefix and remain read-only.");
            require(original.payload == payload, "Inspection must preserve the original payload.");
            require(!edit_packet_field(original, context, "data=1"), "Adding byte inspection must not enable opaque-field editing.");
            for (size_t size = 0; size < offset; ++size) {
                const MinecraftPacket truncated{*identifier, vector<byte>(payload.begin(), payload.begin() + size)};
                require(decode_packet_structure(truncated, context).status == StructuredDecodeStatus::Malformed,
                    "Truncated channel lengths and identifiers must never be accepted as opaque data.");
            }
            const auto empty = decode_packet_structure({*identifier, vector<byte>(payload.begin(), payload.begin() + offset)}, context);
            require(empty.status == StructuredDecodeStatus::Complete && empty.fields.at(1).length == 0, "An empty data body must remain a valid byte value.");
            require(decode_packet_structure(original, {definition.version, ProtocolState::Configuration, PacketDirection::ClientToServer}).status ==
                    StructuredDecodeStatus::Unknown,
                "The registered S2C ID must not be reused for C2S decoding.");
        }
        for (const auto& malformed : {vector<byte>{byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}}, vector<byte>{byte{2}, byte{0xc0}, byte{0x80}},
                 vector<byte>{byte{1}, byte{0xff}}}) {
            require(decode_packet_structure({*identifier, malformed}, context).status == StructuredDecodeStatus::Malformed,
                "Negative lengths and invalid UTF-8 must never produce valid envelopes.");
        }
        require(decode_packet_structure({*identifier, {byte{0}}}, context, {.nodes = 0}).status == StructuredDecodeStatus::Partial,
            "Configuration field reads must retain the shared inspection budget.");
    }
    require(decode_packet_structure({1, {byte{0}}}, {999999, ProtocolState::Configuration, PacketDirection::ServerToClient}).status ==
            StructuredDecodeStatus::Unknown,
        "Unregistered versions must not acquire a Configuration layout.");
}

void test_legacy_brand_edits_rebuild_outer_lengths() {
    const auto legacy_packet = [](PacketDirection direction, string_view value) {
        auto payload = m1tmc::test::encode_minecraft_string("MC|Brand");
        const auto data = m1tmc::test::encode_minecraft_string(value);
        m1tmc::test::append_big_endian(payload, data.size(), 2);
        payload.insert(payload.end(), data.begin(), data.end());
        return MinecraftPacket{m1tmc::test::play_packet_identifier(5, direction, "custom_payload"), payload};
    };
    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const PacketContext context{5, ProtocolState::Play, direction};
        const auto original = legacy_packet(direction, "vanilla");
        for (const auto& value : vector<string>{"", "x", string(128, 'a'), string(300, 'b')}) {
            const auto edited = edit_packet_field(original, context, "data.brand=\"" + value + "\"");
            const auto expected = legacy_packet(direction, value);

            require(edited && *edited == expected.payload,
                "Resized legacy brand edits must rebuild the outer signed-short byte count and inner VarInt string length.");
            require(m1tmc::edit_packet_fields(original, context, {{"data.brand", value}}) == expected.payload,
                "Structured legacy brand edits must rebuild both lengths and produce the same bytes as text edits.");
            require(decode_packet_structure({original.identifier, *edited}, context).status == StructuredDecodeStatus::Complete,
                "Resized legacy payloads must remain fully inspectable in both directions.");
        }

        require(original.payload == legacy_packet(direction, "vanilla").payload, "Typed edits must preserve the original captured packet.");
        require(!edit_packet_field(original, context, "data_length.length=1"), "The automatically rebuilt outer count must remain read-only.");
    }
}

}

int main() {
    test_known_channels();
    test_opaque_and_contexts();
    test_configuration_envelope();
    test_legacy_brand_edits_rebuild_outer_lengths();
}
