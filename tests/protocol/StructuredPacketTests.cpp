// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/PacketFieldCapabilities.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <stdexcept>
#include <string_view>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::append_big_endian;
using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::find_field_in_anonymous_groups;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketField;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
constexpr PacketContext S2C{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};

void number(vector<byte>& bytes, double value) {
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(value), 8);
}

const PacketField& field(const vector<PacketField>& fields, string_view name) {
    for (const auto& item : fields) {
        if (item.name == name) {
            return item;
        }
    }

    throw std::runtime_error("Missing field: " + string(name));
}

void ranges(const vector<PacketField>& fields, size_t size) {
    for (const auto& item : fields) {
        require(item.offset <= size && item.length <= size - item.offset, "All field ranges must stay inside payload.");

        ranges(item.children, size);
    }
}

void test_field_capabilities() {
    using m1tmc::discover_packet_fields;

    const auto face = m1tmc::test::play_packet_identifier(S2C.protocol_version, S2C.direction, "face_player");
    const auto face_fields = discover_packet_fields(face, S2C);
    const auto selected = std::ranges::find_if(face_fields.fields, [](const auto& field) { return field.field_path() == "entityId"; });

    require(selected != face_fields.fields.end() && selected->conditional &&
        selected->availability == vector<vector<string>>{{"isEntity = true"}} &&
        selected->property_path() == "/fields/entityId" && selected->editing && selected->editing->kind == "varint",
        "A switch field must retain the decoder condition, exact paths, and its own encoder.");

    const auto collection = discover_packet_fields(0x46, S2C);
    const auto length = std::ranges::find_if(collection.fields, [](const auto& field) { return field.field_path() == "entityIds.length"; });
    const auto member = std::ranges::find_if(collection.fields, [](const auto& field) { return field.field_path() == "entityIds[0]"; });

    require(length != collection.fields.end() && length->type == "number" && !length->editing &&
        member != collection.fields.end() && member->conditional && member->editing &&
        member->indices_for("entityIds[7]") == vector<size_t>{7},
        "Count prefixes must be readable while only present entries have a writable encoder.");

    const PacketContext status{772, ProtocolState::Status, PacketDirection::ServerToClient};
    const auto ping = discover_packet_fields(1, status);
    const auto exact = std::ranges::find_if(ping.fields, [](const auto& field) { return field.exact_integer; });

    require(ping.has_layout && exact != ping.fields.end() && exact->property_path() == "/exactFields/payload" &&
        exact->type == "string" && !exact->editing,
        "An exact Status integer must be discoverable without a Play schema or sample.");
}

void test_field_paths() {
    vector<PacketField> fields(2);
    fields[0].name = "players";
    fields[0].children.resize(1);
    auto& entry = fields[0].children.front();
    entry.name = "[0]";
    entry.children.resize(1);
    entry.children.front().name = "id";
    fields[1].name = "id";

    require(m1tmc::find_packet_field(fields, "players[0].id") == &entry.children.front(), "Field lookup must resolve exact paths through arrays and nested fields.");
    require(m1tmc::find_packet_field(fields, "id") == &fields[1], "A top-level field must remain distinct from a nested field with the same name.");
    require(!m1tmc::find_packet_field(fields, "players.id") && !m1tmc::find_packet_field(fields, "players[1].id"), "Field lookup must reject missing paths without guessing array entries.");

    fields[1].name = "players[0].id";
    const auto ambiguous = m1tmc::find_packet_field(fields, "players[0].id");

    require(!ambiguous && ambiguous.error() == "Field path is ambiguous.", "A path shared by distinct fields must be rejected even after an exact match is found.");
}

void test_field_lookup_in_anonymous_groups() {
    vector<PacketField> fields(4);
    fields[0].name = "health";
    fields[1].name = "named";
    fields[1].children.resize(1);
    fields[1].children.front().name = "hidden";
    auto& group = fields[2];
    group.name = "anonymous";
    group.children.resize(3);
    group.children[0].name = "health";
    group.children[1].name = "yaw";
    auto& nested = group.children[2];
    nested.name = "anonymous";
    nested.children.resize(1);
    nested.children.front().name = "id";
    fields[3].name = "id";

    require(find_field_in_anonymous_groups(fields, "health") == &fields[0], "An earlier top-level match must win.");
    require(find_field_in_anonymous_groups(fields, "yaw") == &group.children[1], "Anonymous children must be searched.");
    require(find_field_in_anonymous_groups(fields, "id") == &nested.children.front(), "A deeply nested match must win over a later sibling.");
    require(find_field_in_anonymous_groups(fields, "hidden") == nullptr, "Named groups must be skipped.");
    require(find_field_in_anonymous_groups(fields, "missing") == nullptr, "A missing field must return nullptr.");
    require(find_field_in_anonymous_groups({}, "id") == nullptr, "An empty field collection must return nullptr.");
    require(find_field_in_anonymous_groups(fields, "anonymous") == &group, "An anonymous group must match its own name before its children are searched.");
}

void test_movement() {
    vector<byte> payload;
    number(payload, 100.0);
    number(payload, -64.5);
    number(payload, 12.25);
    payload.push_back(byte{3});

    auto result = decode_packet_structure({0x1d, payload}, C2S);

    require(result.status == StructuredDecodeStatus::Complete && result.consumed == 25, "Position should fully decode.");
    require(field(result.fields, "x").value == "100" && field(result.fields, "y").value == "-64.5", "Movement values must use big-endian doubles.");
    require(field(result.fields, "z").offset == 16 && field(result.fields, "z").length == 8, "Position byte ranges must exclude packet ID.");

    const auto& flags = field(result.fields, "flags");

    require(
        field(flags.children, "onGround").value == "true" &&
        field(flags.children, "hasHorizontalCollision").value == "true",
        "Movement flags are separate bits."
    );

    payload.pop_back();
    append_big_endian(payload, std::bit_cast<std::uint32_t>(90.0f), 4);
    append_big_endian(payload, std::bit_cast<std::uint32_t>(-45.0f), 4);
    payload.push_back(byte{0});

    result = decode_packet_structure({0x1e, payload}, C2S);

    require(
        result.status == StructuredDecodeStatus::Complete &&
        field(result.fields, "yaw").value == "90" &&
        field(result.fields, "pitch").value == "-45",
        "Position/look layout must decode rotation."
    );

    for (size_t size = 0; size < payload.size(); ++size) {
        const auto truncated = decode_packet_structure({0x1e, vector<byte>(payload.begin(), payload.begin() + size)}, C2S);

        require(truncated.status == StructuredDecodeStatus::Malformed, "Every truncated position/look payload must be malformed.");

        ranges(truncated.fields, size);
    }
    payload.push_back(byte{0});

    require(decode_packet_structure({0x1e, payload}, C2S).status == StructuredDecodeStatus::Malformed, "Trailing bytes must not be silently ignored.");

    vector<byte> correction{byte{7}};

    for (double value : {1.0, 2.0, 3.0, 0.1, 0.2, 0.3}) {
        number(correction, value);
    }
    append_big_endian(correction, std::bit_cast<std::uint32_t>(180.0f), 4);
    append_big_endian(correction, 0, 4);
    append_big_endian(correction, 0x101, 4);

    result = decode_packet_structure({0x41, correction}, S2C);

    require(result.status == StructuredDecodeStatus::Complete && field(result.fields, "teleportId").value == "7", "Clientbound position must use its own schema.");
    require(
        field(field(result.fields, "flags").children, "x").value == "true" &&
        field(field(result.fields, "flags").children, "yawDelta").value == "true",
        "Relative flags must be visible rather than presented as absolute positions."
    );
}

void test_packed_velocity() {
    const std::pair<vector<byte>, string> samples[]{
        {{byte{0}}, "0 / 0 / 0"},
        {{byte{241}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}}, "1 / 0 / -1"},
        {{byte{245}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}, byte{1}}, "5 / 0 / -5"},
        {{byte{247}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}, byte{255}, byte{255}, byte{255}, byte{255}, byte{15}}, "17179869183 / 0 / -17179869183"}
    };

    for (const auto protocol : {773, 774, 775}) {
        const PacketContext context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto id = m1tmc::test::play_packet_identifier(protocol, context.direction, "entity_velocity");

        for (const auto& [bytes, expected] : samples) {
            vector<byte> payload{byte{42}};
            payload.insert(payload.end(), bytes.begin(), bytes.end());

            const auto decoded = decode_packet_structure({id, payload}, context);
            const auto& velocity = field(decoded.fields, "velocity");

            require(
                decoded.status == StructuredDecodeStatus::Complete &&
                velocity.value == expected &&
                velocity.offset == 1 &&
                velocity.length == bytes.size() &&
                !velocity.encoding,
                "Packed velocity must decode zero, quantized and unsigned extended scales with one exact read-only envelope range."
            );

            const auto edited = m1tmc::edit_packet_field({id, payload}, context, "entityId=99");

            require(
                edited &&
                edited->front() == byte{99} &&
                std::equal(edited->begin() + 1, edited->end(), payload.begin() + 1) &&
                !m1tmc::edit_packet_field({id, payload}, context, "velocity=1"),
                "Scalar editing must preserve packed velocity bytes without inventing a vector encoder."
            );

            for (size_t size = 0; size < payload.size(); ++size) {
                const auto truncated = decode_packet_structure({id, vector<byte>(payload.begin(), payload.begin() + size)}, context);

                require(truncated.status == StructuredDecodeStatus::Malformed, "Every truncated velocity envelope must be rejected.");
                ranges(truncated.fields, size);
            }
            payload.push_back(byte{0});

            require(decode_packet_structure({id, payload}, context).status == StructuredDecodeStatus::Malformed, "Packed velocity must not hide unknown trailing bytes.");
        }

        auto overflow = samples[3].first;
        overflow.back() = byte{16};
        overflow.insert(overflow.begin(), byte{42});

        require(decode_packet_structure({id, overflow}, context).status == StructuredDecodeStatus::Malformed, "Extended scales must retain the existing strict VarInt overflow checks.");
    }
}

void test_other_layouts() {
    vector<byte> health;
    append_big_endian(health, std::bit_cast<std::uint32_t>(18.5f), 4);
    health.push_back(byte{20});
    append_big_endian(health, std::bit_cast<std::uint32_t>(5.0f), 4);

    auto result = decode_packet_structure({0x61, health}, S2C);

    require(result.status == StructuredDecodeStatus::Complete && field(result.fields, "health").value == "18.5", "Health must decode through the shared schema.");

    vector<byte> block;
    const auto packed = (std::uint64_t{0x3ffffff} << 38) | (std::uint64_t{2} << 12) | 0xfc0;
    append_big_endian(block, packed, 8);
    block.push_back(byte{1});

    result = decode_packet_structure({8, block}, S2C);
    const auto& location = field(result.fields, "location");

    require(
        result.status == StructuredDecodeStatus::Complete &&
        field(location.children, "x").value == "-1" &&
        field(location.children, "y").value == "-64" &&
        field(location.children, "z").value == "2",
        "Packed positions must sign-extend each field independently."
    );

    ranges(result.fields, block.size());

    result = decode_packet_structure({0x46, {byte{2}, byte{7}, byte{8}}}, S2C);

    require(result.status == StructuredDecodeStatus::Complete && field(result.fields, "entityIds").children.size() == 3, "Arrays must retain their count prefix and element fields.");

    result = decode_packet_structure({0x46, {byte{0x81}, byte{1}}}, S2C);

    require(result.status == StructuredDecodeStatus::Partial && result.message.find("128") != string::npos, "Large arrays must stop at a declared inspection limit.");

    result = decode_packet_structure({0x46, {byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}}}, S2C);

    require(result.status == StructuredDecodeStatus::Malformed, "Negative array lengths must be rejected.");

    result = decode_packet_structure({0x49, {byte{0}}}, S2C);

    require(result.status == StructuredDecodeStatus::Complete, "Absent optional UUID must consume only its presence byte.");

    result = decode_packet_structure({0x49, {byte{2}}}, S2C);

    require(result.status == StructuredDecodeStatus::Malformed, "Invalid boolean must not be treated as true.");

    result = decode_packet_structure({0x0c, {}}, C2S);

    require(result.status == StructuredDecodeStatus::Complete, "Known empty packet must be fully decoded.");
}

void test_item_component_counts() {
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "window_items");
    const vector<byte> bytes{
        byte{1},
        byte{0},
        byte{1},
        byte{1},
        byte{1},
        byte{1},
        byte{1},
        byte{5},
        byte{8},
        byte{0},
        byte{4},
        byte{'t'},
        byte{'e'},
        byte{'s'},
        byte{'t'},
        byte{2},
        byte{0}
    };

    auto result = decode_packet_structure({id, bytes}, S2C);

    require(result.status == StructuredDecodeStatus::Complete && result.consumed == bytes.size(), "Item components must resolve counts from the preceding fields.");

    const auto& item = field(field(result.fields, "items").children, "[0]");
    const auto& contents = field(item.children, "anonymous");
    const auto& components = field(contents.children, "components");
    const auto& removed = field(contents.children, "removeComponents");

    require(components.children.size() == 1 && removed.children.size() == 1, "Dependent arrays must contain only their entries, with no invented length prefix.");
    require(field(field(components.children, "[0]").children, "data").type == "NBT anonymous tag", "A custom item name must expose its complete NBT tag.");
    require(field(field(removed.children, "[0]").children, "type").value.contains("max_damage"), "Removed components must use their own declared count.");

    ranges(result.fields, bytes.size());

    for (size_t size = 0; size < bytes.size(); ++size) {
        result = decode_packet_structure({id, vector<byte>(bytes.begin(), bytes.begin() + size)}, S2C);

        require(result.status == StructuredDecodeStatus::Malformed, "Truncated dependent component arrays must be rejected.");

        ranges(result.fields, size);
    }

    require(decode_packet_structure({id, {byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{0}, byte{0}, byte{0}}}, S2C).status == StructuredDecodeStatus::Complete, "Empty component arrays must consume no entries.");

    result =
        decode_packet_structure({id, {byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}, byte{0}}}, S2C);

    require(result.status == StructuredDecodeStatus::Malformed && result.message.contains("dependent length"), "Negative dependent counts must be rejected.");

    result = decode_packet_structure({id, {byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{0x81}, byte{1}, byte{0}}}, S2C);

    require(result.status == StructuredDecodeStatus::Partial && result.message.contains("128"), "Dependent counts must obey the inspection budget.");
}

void test_custom_payload_and_unknown() {
    const string channel = "lab:test";
    auto bytes = m1tmc::test::encode_minecraft_string(channel);
    bytes.push_back(byte{0x1b});

    auto result = decode_packet_structure({0x15, bytes}, C2S);

    require(result.status == StructuredDecodeStatus::Partial && result.consumed == bytes.size(), "Custom Payload envelope must decode while its channel data stays opaque.");
    require(field(result.fields, "channel").value == "\"lab:test\"" && field(result.fields, "data").offset == 9, "Channel name and opaque-data range must be accurate.");

    result = decode_packet_structure({0x15, {byte{2}, byte{0xc0}, byte{0x80}}}, C2S);

    require(result.status == StructuredDecodeStatus::Malformed, "Overlong UTF-8 must not be silently accepted.");

    const auto unknown = decode_packet_structure({0x7fff, bytes}, C2S);

    require(unknown.status == StructuredDecodeStatus::Unknown && unknown.consumed == 0, "Unknown IDs must remain opaque.");

    auto context = C2S;
    context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

    require(decode_packet_structure({0x15, bytes}, context).status == StructuredDecodeStatus::Unknown, "Schemas must never bleed into another protocol version.");

    context = C2S;
    context.state = ProtocolState::Login;

    require(decode_packet_structure({0x15, bytes}, context).status == StructuredDecodeStatus::Unknown, "Play schemas must not decode Login packets.");

    result = decode_packet_structure({0x1c, {byte{0}}}, S2C);

    require(result.status == StructuredDecodeStatus::Complete, "Root NBT End must consume its tag without guessing a root name.");
}

void test_versioned_entity_metadata() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const auto protocol = definition.version;
        const PacketContext context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto identifier = m1tmc::test::play_packet_identifier(protocol, context.direction, "entity_metadata");
        vector<byte> payload{byte{42}};

        if (protocol <= 5) {
            payload.insert(payload.begin(), 3, byte{0});
        }
        payload.push_back(byte{2});

        if (protocol > 47) {
            payload.push_back(byte{0});
        }
        payload.push_back(byte{7});
        payload.push_back(protocol <= 47 ? byte{127} : byte{255});

        const auto decoded = decode_packet_structure({identifier, payload}, context);

        require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == payload.size(), "Every supported protocol must decode its byte-metadata entry and terminator.");

        const auto& metadata = field(decoded.fields, "metadata");

        require(
            field(metadata.children.front().children, "value").integer == 7 &&
            metadata.children.back().name == "terminator",
            "Parameterized and mapped metadata types must preserve their values and terminator boundaries."
        );

        ranges(decoded.fields, payload.size());

        for (size_t size = 0; size < payload.size(); ++size) {
            const auto truncated = decode_packet_structure({identifier, vector<byte>(payload.begin(), payload.begin() + size)}, context);

            require(truncated.status == StructuredDecodeStatus::Malformed, "A metadata entry requires its full value and terminating byte.");

            ranges(truncated.fields, size);
        }

        const auto limited = decode_packet_structure({identifier, payload}, context, {.entries = 0});

        require(limited.status == StructuredDecodeStatus::Partial, "Metadata inspection must honor the collection budget.");

        payload.push_back(byte{0});

        require(decode_packet_structure({identifier, payload}, context).status == StructuredDecodeStatus::Malformed, "Bytes following the metadata terminator must not be silently accepted.");
    }
}

void test_schema_bounds() {
    std::uint32_t random = 12345;

    for (const auto& definition : m1tmc::supported_protocols()) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const PacketContext context{definition.version, ProtocolState::Play, direction};
            const auto names = m1tmc::get_play_packet_names(context);

            for (size_t id = 0; id < names.size(); ++id) {
                if (names[id].empty()) {
                    continue;
                }

                const size_t samples = definition.version == 772 ? 24 : 8;

                for (size_t sample = 0; sample < samples; ++sample) {
                    vector<byte> payload(sample * 3);

                    for (auto& item : payload) {
                        random = random * 1664525 + 1013904223;
                        item = static_cast<byte>(sample % 3 == 0 ? 0 : random >> 24);
                    }

                    const auto saved = payload;

                    const auto result = decode_packet_structure({static_cast<std::int32_t>(id), payload}, context);

                    require(result.status != StructuredDecodeStatus::Unknown, "All registered Play packet names must have a schema lookup.");
                    require(payload == saved && result.consumed <= payload.size(), "Inspection must preserve input and bound consumption.");

                    ranges(result.fields, payload.size());

                    require(!m1tmc::describe_packet_structure(result, payload.size()).empty(), "Every result must provide a readable status.");
                }
            }
        }
    }
}

void test_non_play_layouts() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const PacketContext handshake{definition.version, ProtocolState::Handshake, PacketDirection::ClientToServer};
        auto packet =
            *m1tmc::decode_minecraft_packet(*m1tmc::encode_handshake_packet({definition.version, "local.example", 25565, m1tmc::HandshakeIntent::Login}));

        auto decoded = decode_packet_structure(packet, handshake);

        require(
            decoded.status == StructuredDecodeStatus::Complete &&
            field(decoded.fields, "protocol_version").integer == definition.version &&
            field(decoded.fields, "server_address").value == "\"local.example\"" &&
            field(decoded.fields, "server_port").integer == 25565 &&
            field(decoded.fields, "next_state").integer == 2,
            "Handshake fields must reuse the validated wire layout for each supported protocol."
        );
        ranges(decoded.fields, packet.payload.size());
        packet.payload.back() = byte{9};

        require(decode_packet_structure(packet, handshake).status == StructuredDecodeStatus::Malformed, "An invalid Handshake intent must not produce plausible fields.");
        packet.payload.back() = byte{0x82};
        packet.payload.push_back(byte{0});

        decoded = decode_packet_structure(packet, handshake);

        require(
            decoded.status == StructuredDecodeStatus::Complete &&
            field(decoded.fields, "next_state").integer == 2 &&
            field(decoded.fields, "next_state").length == 2,
            "Field ranges must use observed VarInt widths, not re-encoded canonical widths."
        );

        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const PacketContext status{definition.version, ProtocolState::Status, direction};
            vector<byte> ping;
            append_big_endian(ping, 42, 8);

            decoded = decode_packet_structure({1, ping}, status);

            require(
                decoded.status == StructuredDecodeStatus::Complete &&
                field(decoded.fields, "payload").integer == 42 &&
                field(decoded.fields, "payload").offset == 0 &&
                field(decoded.fields, "payload").length == 8,
                "Ping and pong fields must refer to the same eight payload bytes in either direction."
            );
            ping.pop_back();

            require(decode_packet_structure({1, ping}, status).status == StructuredDecodeStatus::Malformed, "Truncated ping values must be malformed.");
            require(decode_packet_structure({127, {}}, status).status == StructuredDecodeStatus::Unknown, "Unsupported Status IDs must remain opaque.");
        }

        const PacketContext status{definition.version, ProtocolState::Status, PacketDirection::ServerToClient};

        const auto text = m1tmc::test::encode_minecraft_string("{\"online\":3}");

        decoded = decode_packet_structure({0, text}, status);

        require(
            decoded.status == StructuredDecodeStatus::Complete &&
            field(decoded.fields, "response_json").encoding->kind == "string" &&
            field(decoded.fields, "response_json").length == text.size(),
            "Status JSON must remain an exact string with a payload-relative range."
        );

        const PacketContext login{definition.version, ProtocolState::Login, PacketDirection::ServerToClient};
        const auto compression = definition.login.set_compression.value_or(3);

        decoded = decode_packet_structure({compression, m1tmc::encode_varint(-1)}, login);

        require(decoded.status == (definition.login.set_compression ? StructuredDecodeStatus::Complete : StructuredDecodeStatus::Unknown), "Compression schemas must exist only in versions that actually have Set Compression.");

        if (definition.login.set_compression) {
            require(field(decoded.fields, "threshold").integer == -1, "Negative compression thresholds must retain their disabling meaning.");
            require(decode_packet_structure({compression, {byte{0}, byte{0}}}, login).status == StructuredDecodeStatus::Malformed, "Trailing compression bytes must fail validation.");
        }
    }

    require(decode_packet_structure({1, vector<byte>(8)}, {999999, ProtocolState::Status, PacketDirection::ServerToClient}).status == StructuredDecodeStatus::Unknown, "Unknown protocols must not borrow supported layouts.");

    require(decode_packet_structure({1, vector<byte>(8)}, {772, ProtocolState::Status, PacketDirection::ServerToClient}, {.nodes = 0}).status == StructuredDecodeStatus::Partial, "Non-Play inspection must honor the existing field budget.");
}

}

int main() {
    test_field_capabilities();
    test_field_paths();
    test_field_lookup_in_anonymous_groups();
    test_movement();
    test_packed_velocity();
    test_other_layouts();
    test_item_component_counts();
    test_custom_payload_and_unknown();
    test_versioned_entity_metadata();
    test_schema_bounds();
    test_non_play_layouts();
    std::cout << "Structured packet tests passed.\n";
}
