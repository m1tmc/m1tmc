// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <bit>
#include <limits>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::edit_packet_field;
using m1tmc::edit_packet_fields;
using m1tmc::encode_packet_field_value;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketFieldEncoding;
using m1tmc::ProtocolState;
using std::byte;
using std::numeric_limits;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
constexpr PacketContext S2C{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};

void test_float_bytes() {
    struct Sample {
        string kind;
        string_view text;
        std::uint64_t bits;
        size_t length;
    };

    for (const Sample& sample : {
        Sample{"f32", "-0", 0x80000000, 4},
        Sample{"f32", "1.25e2", 0x42fa0000, 4},
        Sample{"f32", "1.00000011920928955078125", 0x3f800001, 4},
        Sample{"f32", "3.4028234663852886e38", 0x7f7fffff, 4},
        Sample{"f32", "1.1754943508222875e-38", 0x00800000, 4},
        Sample{"f32", "1.401298464324817e-45", 1, 4},
        Sample{"f64", "-0.0", 0x8000000000000000ULL, 8},
        Sample{"f64", "1.25e2", 0x405f400000000000ULL, 8},
        Sample{"f64", "1.0000000000000002220446049250313080847263336181640625", 0x3ff0000000000001ULL, 8},
        Sample{"f64", "1.7976931348623157e308", 0x7fefffffffffffffULL, 8},
        Sample{"f64", "2.2250738585072014e-308", 0x0010000000000000ULL, 8},
        Sample{"f64", "4.9406564584124654e-324", 1, 8}
    }) {
        vector<byte> expected;
        m1tmc::test::append_big_endian(expected, sample.bits, sample.length);

        const PacketFieldEncoding encoding{sample.kind, 0, sample.length, 0, 0, {}};
        const auto encoded = encode_packet_field_value(encoding, sample.text, vector<byte>(sample.length));

        require(encoded == expected, "Float and double fields must preserve exact big-endian IEEE bytes, including precision, signed zero and finite boundaries.");
    }

    for (const string kind : {"f32", "f64"}) {
        const PacketFieldEncoding encoding{kind, 0, kind == "f32" ? size_t{4} : size_t{8}, 0, 0, {}};

        for (const string_view text : {"", "-", ".", "+1", "1junk", "1e", "1e+", "1,5", "nan", "inf", "-infinity", "1e9999", "1e-9999"}) {
            require(!encode_packet_field_value(encoding, text, vector<byte>(encoding.length)), "Fields must reject malformed, partial, nonfinite and out-of-range decimals.");
        }
    }
}

void test_scalars_and_flags() {
    MinecraftPacket position{0x1d, vector<byte>(25)};
    position.payload[24] = byte{0x82};

    auto edited = edit_packet_field(position, C2S, "x=101.5");

    require(edited.has_value(), "Coordinate edits must work.");
    require((*edited)[0] == byte{0x40} && (*edited)[1] == byte{0x59} && (*edited)[2] == byte{0x60}, "Coordinate editing must encode big-endian IEEE doubles.");

    require(std::equal(edited->begin() + 8, edited->end(), position.payload.begin() + 8), "Unrelated bytes must remain exact.");

    auto decoded = decode_packet_structure({0x1d, *edited}, C2S);

    require(decoded.fields[0].value == "101.5", "Edited coordinates must round-trip.");

    for (const auto text : {"x=nan", "x=inf", "x=1e9999", "x=1junk", "missing=3", "x", "=1", "x="}) {
        require(!edit_packet_field(position, C2S, text), "Invalid scalar input must be rejected.");
    }

    edited = edit_packet_field(position, C2S, "flags.onGround=true");

    require(edited && edited->back() == byte{0x83}, "Bit edits must preserve other known and unknown bits.");

    edited = edit_packet_field(position, C2S, "flags.hasHorizontalCollision=false");

    require(edited && edited->back() == byte{0x80}, "Clearing a bit must preserve reserved bits.");
    require(!edit_packet_field(position, C2S, "flags.onGround=2"), "Boolean bit edits must be explicit.");

    MinecraftPacket slot{0x34, {byte{0}, byte{2}}};

    require(edit_packet_field(slot, C2S, "slotId=5") == vector<byte>{byte{0}, byte{5}}, "Signed short edits must encode the schema field.");
    require(!edit_packet_field(slot, C2S, "slotId=32768") && !edit_packet_field(slot, C2S, "slotId=-32769"), "Signed integer overflow must be rejected.");
    require(edit_packet_field(slot, C2S, "slotId=-32768") == vector<byte>{byte{0x80}, byte{0}}, "Signed short lower bound must encode correctly.");

    MinecraftPacket keep_alive{0x1b, vector<byte>(8)};

    edited = edit_packet_field(keep_alive, C2S, "keepAliveId=-9223372036854775808");

    require(edited && edited->front() == byte{0x80} && edited->back() == byte{0}, "Signed 64-bit minimum must encode without overflow.");

    require(!edit_packet_field(keep_alive, C2S, "keepAliveId=9223372036854775808"), "Signed 64-bit overflow must be rejected.");

    MinecraftPacket correction{0x41, vector<byte>(61)};

    edited = edit_packet_field(correction, S2C, "flags.raw=4294967295");

    require(edited && edited->back() == byte{0xff}, "Unsigned 32-bit maximum must remain editable.");
    require(
        !edit_packet_field(correction, S2C, "flags.raw=-1") &&
        !edit_packet_field(correction, S2C, "flags.raw=4294967296"),
        "Unsigned fields must reject negative values and overflow."
    );

    MinecraftPacket difficulty{0x0a, {byte{1}, byte{0}}};

    require(edit_packet_field(difficulty, S2C, "difficulty=hard") == vector<byte>{byte{3}, byte{0}}, "Enum labels must resolve to encoded values.");
    require(!edit_packet_field(difficulty, S2C, "difficulty=4"), "Unknown enum values must be rejected.");
    require(edit_packet_field(difficulty, S2C, "difficultyLocked=true") == vector<byte>{byte{1}, byte{1}}, "Boolean fields must encode one byte.");

    MinecraftPacket packed{8, vector<byte>(9)};
    packed.payload[7] = byte{10};
    packed.payload[8] = byte{7};

    edited = edit_packet_field(packed, S2C, "location.x=-1");

    require(
        edited &&
        (*edited)[0] == byte{0xff} &&
        (*edited)[3] == byte{0xc0} &&
        (*edited)[7] == byte{10} &&
        (*edited)[8] == byte{7},
        "Packed coordinates must preserve adjacent coordinates and trailing fields."
    );
    require(!edit_packet_field(packed, S2C, "location.x=33554432"), "Packed signed coordinate width must be enforced.");
}

void test_registry_metadata() {
    using nlohmann::json;
    for (const auto& definition : m1tmc::supported_protocols()) {
        if (definition.version < 766) {
            continue;
        }

        const PacketContext context{definition.version, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto& mappings = m1tmc::get_play_packet_schema(definition.version)->at("types").at("entityMetadataEntry")[1][1]["type"][1]["mappings"];
        const auto variant = std::find_if(mappings.begin(), mappings.end(), [](const auto& name) { return name == "painting_variant"; });

        require(variant != mappings.end(), "The selected version must declare its metadata variant type.");

        const auto type = static_cast<byte>(std::stoi(variant.key()));
        const auto id = m1tmc::test::play_packet_identifier(definition.version, context.direction, "entity_metadata");
        const MinecraftPacket original{id, {byte{42}, byte{17}, type, byte{128}, byte{1}, byte{255}}};

        const auto mapped = m1tmc::make_packet_field_map(original, context);
        const string path = "metadata[0].value.variantId";
        const auto entry = std::find_if(mapped.fields.begin(), mapped.fields.end(), [&](const auto& field) { return field.path == path; });

        require(
            mapped.status == m1tmc::StructuredDecodeStatus::Complete &&
            entry != mapped.fields.end() &&
            entry->value == "127" &&
            entry->offset == 3 &&
            entry->length == 2,
            "Version-specific registry references must expose zero-based IDs and their complete VarInt byte range."
        );
        require(m1tmc::edit_packet_fields(original, context, {{path, 127}}) == original.payload, "Unchanged registry references must round-trip byte-for-byte.");

        const auto edited = m1tmc::edit_packet_fields(original, context, {{"entityId", 99}, {path, 300}});

        require(edited && *edited == vector<byte>{byte{99}, byte{17}, type, byte{173}, byte{2}, byte{255}}, "Atomic reference edits must encode the ID offset and preserve metadata key, type and terminator.");

        for (const json& invalid : {json(-1), json(2147483647), json(1.5), json(true)}) {
            require(!m1tmc::edit_packet_fields(original, context, {{path, invalid}}), "Registry IDs must reject negative, overflowing, fractional and incompatible values.");
        }

        MinecraftPacket inline_value{id, {byte{42}, byte{17}, type, byte{0}}};
        m1tmc::test::append_big_endian(inline_value.payload, 2, 4);
        m1tmc::test::append_big_endian(inline_value.payload, 3, 4);
        inline_value.payload.insert(inline_value.payload.end(), {byte{1}, byte{'x'}, byte{0}, byte{0}, byte{255}});
        const string inline_path = "metadata[0].value.variantData.";

        const auto fields = m1tmc::make_packet_field_map(inline_value, context);
        const auto asset = std::find_if(fields.fields.begin(), fields.fields.end(), [&](const auto& field) { return field.path == inline_path + "assetId"; });

        require(
            fields.status == m1tmc::StructuredDecodeStatus::Complete &&
            asset != fields.fields.end() &&
            asset->offset == 12 &&
            asset->length == 2,
            "Inline variants must retain exact string-prefix boundaries and all optional fields."
        );

        const auto changed = m1tmc::edit_packet_fields(inline_value, context, {{inline_path + "width", 7}, {inline_path + "assetId", "minecraft:art"}});

        require(
            changed &&
            changed->at(7) == byte{7} &&
            std::equal(inline_value.payload.begin() + 8, inline_value.payload.begin() + 12, changed->begin() + 8) &&
            vector<byte>(changed->end() - 3, changed->end()) == vector<byte>{byte{0}, byte{0}, byte{255}},
            "Numeric and string assignments must preserve untouched height, option tags and metadata terminator."
        );
        require(decode_packet_structure({id, *changed}, context).status == m1tmc::StructuredDecodeStatus::Complete, "Edited inline variants must decode completely again.");

        for (size_t size = 0; size < inline_value.payload.size(); ++size) {
            require(decode_packet_structure({id, vector<byte>(inline_value.payload.begin(), inline_value.payload.begin() + size)}, context).status == m1tmc::StructuredDecodeStatus::Malformed, "Every truncated inline metadata payload must fail safely.");
        }

        auto malformed = original;
        malformed.payload = {byte{42}, byte{17}, type, byte{255}, byte{255}, byte{255}, byte{255}, byte{15}, byte{255}};

        require(decode_packet_structure(malformed, context).status == m1tmc::StructuredDecodeStatus::Malformed, "Negative holder tags must not become registry IDs.");
        malformed = inline_value;
        malformed.payload.push_back(byte{0});

        require(!m1tmc::edit_packet_fields(malformed, context, {{inline_path + "width", 7}}), "Trailing unknown bytes must prevent structured reconstruction.");
        require(decode_packet_structure(original, {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, context.direction}).status == m1tmc::StructuredDecodeStatus::Unknown, "Unsupported versions must not borrow a known metadata layout.");
    }
}

void test_registry_sets_and_items() {
    const PacketContext context{766, ProtocolState::Play, PacketDirection::ServerToClient};
    const auto id = m1tmc::test::play_packet_identifier(766, context.direction, "entity_metadata");
    MinecraftPacket wolf{
        id,
        {byte{42}, byte{17}, byte{23}, byte{0}, byte{1}, byte{'w'}, byte{1}, byte{'t'}, byte{1}, byte{'a'}, byte{3}, byte{4}, byte{130}, byte{1}, byte{255}}
    };
    const string path = "metadata[0].value.variantData.biome.ids[1]";

    const auto fields = m1tmc::make_packet_field_map(wolf, context);
    const auto found = std::find_if(fields.fields.begin(), fields.fields.end(), [&](const auto& field) { return field.path == path; });

    require(
        fields.status == m1tmc::StructuredDecodeStatus::Complete &&
        found != fields.fields.end() &&
        found->offset == 12 &&
        found->length == 2 &&
        found->value == "130",
        "Registry sets must retain explicit element IDs without applying the holder's ID bias to them."
    );

    const auto edited = m1tmc::edit_packet_fields(wolf, context, {{path, 131}});

    require(edited && edited->at(12) == byte{131}, "Existing list entries must be editable through their scalar encoder.");

    const auto negative = m1tmc::edit_packet_fields(wolf, context, {{path, -1}});
    const auto structural = m1tmc::edit_packet_fields(wolf, context, {{"metadata[0].value.variantData.biome", 1}});

    require(!negative && !structural, "Invalid registry elements and structural tag/count changes must be rejected atomically.");

    for (size_t size = 0; size < wolf.payload.size(); ++size) {
        require(decode_packet_structure({id, vector<byte>(wolf.payload.begin(), wolf.payload.begin() + size)}, context).status == m1tmc::StructuredDecodeStatus::Malformed, "Truncated inline registry sets must never be treated as an empty collection.");
    }

    auto empty = wolf;
    empty.payload.resize(10);
    empty.payload.insert(empty.payload.end(), {byte{1}, byte{255}});

    require(decode_packet_structure(empty, context).status == m1tmc::StructuredDecodeStatus::Complete, "An explicitly encoded empty set must remain distinct from unavailable data.");
    auto limited = wolf;
    limited.payload[10] = byte{130};
    limited.payload[11] = byte{1};

    require(decode_packet_structure(limited, context).status == m1tmc::StructuredDecodeStatus::Partial, "Large registry sets must stop at existing inspection budgets.");
    auto tagged = wolf;
    tagged.payload.resize(10);
    tagged.payload.push_back(byte{0});

    const auto tag = m1tmc::test::encode_minecraft_string("minecraft:is_forest");
    tagged.payload.insert(tagged.payload.end(), tag.begin(), tag.end());
    tagged.payload.push_back(byte{255});

    const auto renamed = m1tmc::edit_packet_fields(tagged, context, {{"metadata[0].value.variantData.biome.name", "minecraft:is_taiga"}});

    require(
        decode_packet_structure(tagged, context).status == m1tmc::StructuredDecodeStatus::Complete &&
        renamed.has_value(),
        "Tag-named sets must reuse strict UTF-8 strings and their existing encoder."
    );
    tagged.payload[12] = byte{255};

    require(decode_packet_structure(tagged, context).status == m1tmc::StructuredDecodeStatus::Malformed, "Invalid registry tag UTF-8 must be rejected.");

    for (const auto protocol : {766, 769, 772, 775}) {
        const PacketContext item_context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto& types = m1tmc::get_play_packet_schema(protocol)->at("types");
        const auto& mappings = types.at("SlotComponentType")[1]["mappings"];
        const auto instrument = std::find_if(mappings.begin(), mappings.end(), [](const auto& name) { return name == "instrument"; });

        require(instrument != mappings.end(), "Selected item schemas must declare their own component identity.");

        MinecraftPacket item{
            m1tmc::test::play_packet_identifier(protocol, item_context.direction, "entity_equipment"),
            {byte{42}, byte{0}, byte{1}, byte{100}, byte{1}, byte{0}, static_cast<byte>(std::stoi(instrument.key()))}
        };
        const bool wrapped = types.at("SlotComponent")[1][1]["type"][1]["fields"]["instrument"][0] == "container";

        if (wrapped) {
            item.payload.push_back(byte{1});
        }
        item.payload.push_back(byte{3});

        const auto decoded = m1tmc::make_packet_field_map(item, item_context);
        const auto reference =
            std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& field) { return field.path.ends_with(".instrumentId"); });

        require(
            decoded.status == m1tmc::StructuredDecodeStatus::Complete &&
            reference != decoded.fields.end() &&
            reference->value == "2",
            "Equipment must resolve its versioned item-count, component ID and optional holder wrapper layouts."
        );

        const auto changed = m1tmc::edit_packet_fields(item, item_context, {{reference->path, 300}});

        require(
            changed &&
            std::equal(item.payload.begin(), item.payload.end() - 1, changed->begin()) &&
            changed->at(changed->size() - 2) == byte{173} &&
            changed->back() == byte{2},
            "Variable-length instrument edits must preserve every untouched equipment byte."
        );

        auto truncated = item;
        truncated.payload.pop_back();

        require(decode_packet_structure(truncated, item_context).status == m1tmc::StructuredDecodeStatus::Malformed, "Equipment must not accept a missing holder value.");

        if (protocol <= 769) {
            const PacketContext creative_context{protocol, ProtocolState::Play, PacketDirection::ClientToServer};
            auto creative = item;
            creative.identifier = m1tmc::test::play_packet_identifier(protocol, creative_context.direction, "set_creative_slot");
            creative.payload[0] = byte{0};
            creative.payload[1] = byte{5};

            const auto decoded = m1tmc::make_packet_field_map(creative, creative_context);
            const auto reference =
                std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& field) { return field.path.ends_with(".instrumentId"); });

            require(decoded.status == m1tmc::StructuredDecodeStatus::Complete && reference != decoded.fields.end(), "Serverbound creative slots must expose their declared structured instrument component.");

            const auto changed = m1tmc::edit_packet_fields(creative, creative_context, {{reference->path, 3}});

            require(changed.has_value(), "Clientbound equipment and serverbound creative slots must use their own packet identities and declared item schemas.");
        }
    }
}

void test_variable_width_and_structure() {
    MinecraftPacket teleport{0, {byte{1}}};

    require(edit_packet_field(teleport, C2S, "teleportId=300") == vector<byte>{byte{0xac}, byte{2}}, "VarInt edits must rebuild variable-width encodings.");
    require(edit_packet_field(teleport, C2S, "teleportId=-1") == vector<byte>{byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}}, "Negative VarInt must use Minecraft encoding rather than ZigZag.");

    MinecraftPacket rename{0x2f, {byte{1}, byte{'a'}}};

    auto edited = edit_packet_field(rename, C2S, "name=\"hello world\"");

    require(edited && edited->size() == 12 && edited->front() == byte{11}, "String edits must rebuild their length prefix.");

    edited = edit_packet_field(rename, C2S, "name=\"" + string(128, 'x') + "\"");

    require(
        edited &&
        edited->size() == 130 &&
        (*edited)[0] == byte{0x80} &&
        (*edited)[1] == byte{1},
        "String growth must cross the one-byte length boundary correctly."
    );

    edited = edit_packet_field(rename, C2S, "name=\"\\u00e9\"");

    require(edited == vector<byte>{byte{2}, byte{0xc3}, byte{0xa9}}, "JSON escapes must produce UTF-8 byte lengths.");
    require(edit_packet_field(rename, C2S, "name=\"\"") == vector<byte>{byte{0}}, "Empty strings must remain editable.");
    require(!edit_packet_field(rename, C2S, "name=hello") && !edit_packet_field(rename, C2S, "name=\"\\ud800\""), "Malformed string input must be rejected.");
    require(!edit_packet_field(rename, C2S, "name.length=9"), "Generated string lengths must remain read-only.");

    MinecraftPacket entities{0x46, {byte{2}, byte{1}, byte{2}}};

    require(edit_packet_field(entities, S2C, "entityIds[0]=300") == vector<byte>{byte{2}, byte{0xac}, byte{2}, byte{2}}, "Array element edits must retain array count and subsequent values.");
    require(!edit_packet_field(entities, S2C, "entityIds.length=1"), "Array counts must remain read-only.");

    MinecraftPacket interaction{0x19, {byte{1}, byte{1}, byte{0}}};

    require(!edit_packet_field(interaction, C2S, "mouse=2"), "Changing a discriminator must not invent missing fields.");

    MinecraftPacket resource{0x49, vector<byte>(17)};
    resource.payload[0] = byte{1};

    edited = edit_packet_field(resource, S2C, "uuid.value=00112233-4455-6677-8899-aabbccddeeff");

    require(edited && (*edited)[1] == byte{0} && (*edited)[16] == byte{0xff}, "Optional UUID values must encode without altering presence.");

    require(!edit_packet_field(resource, S2C, "uuid.present=false"), "Optional presence must remain structural.");
    require(!edit_packet_field({0x7fff, {}}, C2S, "x=1"), "Unknown packets must reject typed edits.");
    require(!edit_packet_field({0x15, {byte{1}, byte{'x'}}}, C2S, "channel=\"y\""), "Partially decoded packets must reject typed edits.");
    require(!edit_packet_field({0x1d, {}}, C2S, "x=1"), "Malformed packets must reject typed edits.");
    require(!edit_packet_field(rename, C2S, string(8193, 'x')), "Field edit input must be bounded.");
}

void test_structured_assignments() {
    MinecraftPacket position{m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "position"), vector<byte>(25)};
    position.payload.back() = byte{0x82};

    const auto edited = m1tmc::edit_packet_fields(position, C2S, {{"x", 101.5}, {"flags.onGround", true}, {"flags.hasHorizontalCollision", false}});

    require(
        edited &&
        edited->back() == byte{0x81} &&
        std::equal(edited->begin() + 8, edited->end() - 1, position.payload.begin() + 8),
        "Multiple numeric and disjoint Boolean bit edits must preserve every unedited byte and reserved bit."
    );
    require(decode_packet_structure({position.identifier, *edited}, C2S).fields.front().value == "101.5", "The complete edited packet must decode to its assigned value.");
    require(!m1tmc::edit_packet_fields(position, C2S, {{"x", 1}, {"x", 2}}), "Duplicate field writes must be rejected.");
    require(!m1tmc::edit_packet_fields(position, C2S, {{"flags.raw", 0}, {"flags.onGround", true}}), "A whole flag word and one of its bits must not be assigned together.");

    const auto invalid_type = m1tmc::edit_packet_fields(position, C2S, {{"x", 1}, {"flags.onGround", 1}});

    require(!invalid_type && position.payload.back() == byte{0x82}, "A later incompatible assignment must reject the entire edit without mutating the original packet.");
    const MinecraftPacket rename{m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "name_item"), {byte{1}, byte{'a'}}};
    const string name = string(128, 'x') + "\"\n\xc3\xa9";

    require(m1tmc::edit_packet_fields(rename, C2S, {{"name", name}}) == m1tmc::test::encode_minecraft_string(name), "Typed strings must retain exact UTF-8 and escaping while rebuilding variable-width length prefixes.");
    const PacketContext older{47, ProtocolState::Play, PacketDirection::ClientToServer};
    MinecraftPacket settings{
        m1tmc::test::play_packet_identifier(47, PacketDirection::ClientToServer, "settings"),
        m1tmc::test::encode_minecraft_string("en_US")
    };
    settings.payload.insert(settings.payload.end(), {byte{8}, byte{0}, byte{1}, byte{0xa5}});
    const string locale(128, 'x');

    auto expected_settings = m1tmc::test::encode_minecraft_string(locale);
    expected_settings.insert(expected_settings.end(), {byte{4}, byte{0}, byte{0}, byte{0xa5}});

    require(m1tmc::edit_packet_fields(settings, older, {{"locale", locale}, {"chatColors", false}, {"viewDistance", 4}}) == expected_settings, "String growth must relocate later numeric and Boolean edits while retaining untouched fields under the selected version's schema.");
    require(!m1tmc::edit_packet_fields(rename, C2S, {{"name", string(1, static_cast<char>(0xff))}}), "Invalid UTF-8 must return a validation error rather than escaping the host API.");
    require(!m1tmc::edit_packet_fields(rename, C2S, {{"name", string(128, 'x')}}, 32), "Intermediate structured payloads must respect the caller's bounded payload budget.");
    MinecraftPacket keep_alive{m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "keep_alive"), vector<byte>(8)};

    const auto exact = m1tmc::edit_packet_fields(keep_alive, C2S, {{"keepAliveId", numeric_limits<std::int64_t>::min()}});

    require(exact && exact->front() == byte{0x80} && exact->back() == byte{0}, "Integer assignments must preserve full-width JSON integers without floating-point conversion.");

    require(!m1tmc::edit_packet_fields(keep_alive, C2S, {{"keepAliveId", 1.5}}), "Fractional values must not be truncated into integer fields.");

    const auto unknown = m1tmc::edit_packet_fields({0x7fff, {}}, C2S, {{"x", 1}});
    const auto malformed = m1tmc::edit_packet_fields({position.identifier, {}}, C2S, {{"x", 1}});

    require(!unknown && !malformed, "Unknown and malformed layouts must reject structured assignment.");
}

void test_length_changing_assignment_order() {
    const vector<byte> original{byte{3}, byte{1}, byte{0xac}, byte{2}, byte{0x82}, byte{0}};
    const MinecraftPacket entities{0x46, original};
    const vector<byte> expected{byte{3}, byte{0xac}, byte{2}, byte{1}, byte{0x82}, byte{0}};
    const vector<m1tmc::PacketFieldAssignment> grow_first{{"entityIds[0]", 300}, {"entityIds[1]", 1}};

    require(edit_packet_fields(entities, S2C, grow_first) == expected, "Both resizing edits must use the current field offsets and preserve the untouched noncanonical VarInt.");

    const auto grown = edit_packet_field(entities, S2C, "entityIds[0]=300");

    require(grown && edit_packet_field({entities.identifier, *grown}, S2C, "entityIds[1]=1") == expected, "Structured assignments must produce the same bytes as the equivalent ordered text edits.");

    const auto over_limit = edit_packet_fields(entities, S2C, grow_first, original.size());

    require(
        !over_limit &&
        over_limit.error() == "Structured assignment exceeds its payload limit." &&
        entities.payload == original,
        "An oversized intermediate edit must reject the batch even if a later edit would bring it within the budget."
    );
    require(edit_packet_fields(entities, S2C, {{"entityIds[1]", 1}, {"entityIds[0]", 300}}, original.size()) == expected, "Shrinking first must allow the same edits within the smaller budget.");
}

void test_structured_validation_errors() {
    const MinecraftPacket interaction{0x19, {byte{1}, byte{1}, byte{0}}};

    const auto missing = edit_packet_fields(interaction, C2S, {{"mouse", 2}, {"missing", 1}});

    require(!missing && missing.error() == "Structured assignment requires an existing unambiguous writable field.", "Original-layout assignment errors must take precedence over failures while applying earlier edits.");

    const auto layout = edit_packet_fields(interaction, C2S, {{"mouse", 2}});

    require(
        !layout &&
        layout == edit_packet_field(interaction, C2S, "mouse=2") &&
        layout.error() == "Edit changes the packet layout or makes it undecodable; the draft was not changed.",
        "Both editing paths must retain the same layout-change error."
    );

    const MinecraftPacket slot{0x34, {byte{0}, byte{2}}};

    require(edit_packet_field(slot, C2S, "slotId=9") == vector<byte>{byte{0}, byte{9}}, "A text edit may preserve the layout while violating a Play rule.");

    const auto invalid_slot = edit_packet_fields(slot, C2S, {{"slotId", 9}});

    require(!invalid_slot && invalid_slot.error() == "Structured assignments failed packet validation.", "Structured editing must still check Play rules after validating the final layout.");
}

void test_invalid_encoding_descriptors() {
    const vector<byte> payload(9, byte{0xaa});
    const vector<PacketFieldEncoding> encodings{
        {"packed_u", 0, 1, 1, numeric_limits<size_t>::max(), {}},
        {"bit", 0, 1, 1, numeric_limits<size_t>::max(), {}},
        {"bool", 0, 9, 0, 0, {}}
    };

    for (const auto& encoding : encodings) {
        const string_view value = encoding.kind == "packed_u" ? "0" : "true";

        const auto encoded = encode_packet_field_value(encoding, value, payload);

        require(!encoded, "Invalid bit shifts and oversized fixed fields must fail before byte encoding.");
        require(encoded.error().contains("Unsupported"), "Invalid encodings must return a useful error.");
    }
}

void test_field_conditions() {
    const MinecraftPacket slot{0x34, {byte{0}, byte{5}}};
    const auto original = slot.payload;

    for (const auto condition : {"slotId=5", "slotId = 5", "slotId=0x05"}) {
        const auto match = m1tmc::matches_packet_field_condition(slot, C2S, condition);

        require(match && *match && slot.payload == original, "Typed equalities must match without modifying the original payload.");
    }

    const auto different = m1tmc::matches_packet_field_condition(slot, C2S, "slotId=4");

    require(different && !*different, "A different field value must be a nonmatch.");

    for (const auto condition : {"missing=5", "slotId=32768", "slotId=\"5\"", "slotId==5", "slotId=", "slotId"}) {
        require(!m1tmc::matches_packet_field_condition(slot, C2S, condition), "Missing fields and invalid typed conditions must return errors, never matches.");
    }

    MinecraftPacket position{0x1d, vector<byte>(25)};
    position.payload.back() = byte{0x81};
    const auto flag = m1tmc::matches_packet_field_condition(position, C2S, "flags.onGround=true");

    require(flag && *flag && position.payload.back() == byte{0x81}, "Nested bit conditions must preserve adjacent and reserved bits.");

    const MinecraftPacket rename{0x2f, {byte{3}, byte{'a'}, byte{'='}, byte{'b'}}};
    const auto text = m1tmc::matches_packet_field_condition(rename, C2S, "name=\"a=b\"");

    require(text && *text, "Quoted string equalities must retain embedded equals signs.");

    const auto enumeration = m1tmc::matches_packet_field_condition({0x0a, {byte{3}, byte{0}}}, S2C, "difficulty=hard");

    require(enumeration && *enumeration, "Enum labels must use the schema's existing typed encoding.");

    for (const auto& packet : {
        MinecraftPacket{0x34, {byte{0}}},
        MinecraftPacket{0x34, {byte{0}, byte{5}, byte{0}}},
        MinecraftPacket{0x7fff, {}},
        MinecraftPacket{0x15, {byte{1}, byte{'x'}}}
    }) {
        require(!m1tmc::matches_packet_field_condition(packet, C2S, "slotId=5"), "Malformed, trailing, unknown and partial layouts must fail closed.");
    }

    require(!m1tmc::matches_packet_field_condition(slot, {m1tmc::test::UNREGISTERED_PROTOCOL, ProtocolState::Play, PacketDirection::ClientToServer}, "slotId=5"), "Unsupported protocols must not reuse another protocol's layout.");

    require(!m1tmc::matches_packet_field_condition(slot, S2C, "slotId=5"), "Direction must select the proper schema.");
}

}

int main() {
    test_float_bytes();
    test_scalars_and_flags();
    test_registry_metadata();
    test_registry_sets_and_items();
    test_variable_width_and_structure();
    test_structured_assignments();
    test_length_changing_assignment_order();
    test_structured_validation_errors();
    test_invalid_encoding_descriptors();
    test_field_conditions();
}
