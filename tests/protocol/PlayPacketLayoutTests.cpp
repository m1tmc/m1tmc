// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldCapabilities.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "protocol/ProtocolCoverage.hpp"

#include <algorithm>
#include <limits>

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::SchemaCoverage;
using m1tmc::StructuredDecodeStatus;
using m1tmc::test::append_string;
using m1tmc::test::append_varint;
using m1tmc::test::require;
using std::byte;
using std::size_t;
using std::string_view;
using std::vector;

MinecraftPacket packet(PacketContext context, string_view name, string_view hex) {
    const auto id = m1tmc::test::play_packet_identifier(context.protocol_version, context.direction, name);
    return {id, m1tmc::decode_hex(hex, 65536).value()};
}

const m1tmc::PacketFieldRange& range(const m1tmc::PacketFieldMap& map, string_view path) {
    const auto found = std::ranges::find(map.fields, path, &m1tmc::PacketFieldRange::path);
    require(found != map.fields.end(), path);
    return *found;
}

void check_audit(int protocol) {
    const auto rows = m1tmc::audit_play_schema(protocol);
    size_t opaque = 0;
    for (const auto& row : rows) {
        require(row.status != SchemaCoverage::Missing, row.name);
        if (row.name == "custom_payload") {
            ++opaque;
            require(row.status == SchemaCoverage::Gaps, "Registered channels cannot cover arbitrary plugin data.");
        } else if (row.name == "recipe_book_add" && protocol >= 768 && protocol <= 774) {
            require(row.status == SchemaCoverage::Gaps, "Nested item predicates can exceed the normal depth limit.");
        } else {
            require(row.status != SchemaCoverage::Gaps, row.name);
        }
    }

    require(opaque == 2, "Both directions have channel-specific data.");
}

void check_legacy_items(PacketContext context) {
    auto item = packet(context, "set_slot", "000001010801000000211f8b08000000000000ffe36260606160cc6350600001460600fb237c3610000000");
    const auto original = item.payload;
    const auto map = m1tmc::make_packet_field_map(item, context);
    const auto path = "item.anonymous.nbtData";
    const auto& data = range(map, path);
    const auto& prefix = range(map, "item.anonymous.nbtData.compressedLength");

    require(map.status == StructuredDecodeStatus::Complete && map.consumed == original.size(), "A gzip compound must consume exactly the declared bytes.");
    require(prefix.offset == 8 && prefix.length == 2 && !prefix.encoding, "The signed byte count must remain structural.");
    require(data.offset == 10 && data.length == 33 && !data.encoding, "Inflated positions must never appear as wire offsets.");

    const auto document = m1tmc::read_packet_document(item, context, path);
    require(document && document->format == m1tmc::PacketDocumentFormat::Nbt, "Compressed items must open as typed NBT.");
    auto edited = nlohmann::json::parse(document->text);
    auto& value = edited.at("value").at(0).at("value");
    require(value == 9007199254740993LL, "Long values must survive inflation without conversion to floating point.");
    require(m1tmc::edit_packet_document(item, context, path, document->text) == original, "Unchanged edits must preserve the gzip header and stream.");

    value = std::numeric_limits<std::int64_t>::min();
    const auto replacement = m1tmc::edit_packet_document(item, context, path, edited.dump());
    require(replacement.has_value(), "An edited compound must be recompressed.");
    const auto reopened = m1tmc::read_packet_document({item.identifier, *replacement}, context, path);
    require(reopened && nlohmann::json::parse(reopened->text) == edited, "Reopening an edited item must retain exact signed longs.");

    item.payload.back() ^= byte{1};
    require(decode_packet_structure(item, context).status == StructuredDecodeStatus::Malformed, "An invalid gzip trailer must fail.");
    require(!m1tmc::read_packet_document(item, context, path), "Invalid gzip data cannot become an editable document.");
    item.payload = original;
    item.payload[9] = byte{34};
    item.payload.push_back(byte{0});
    require(decode_packet_structure(item, context).status == StructuredDecodeStatus::Malformed, "Trailing bytes inside compressed NBT must fail.");

    auto update = packet(context, "multi_block_change", "0000000000000000000100000004f1ee1234");
    require(decode_packet_structure(update, context).status == StructuredDecodeStatus::Complete, "A counted block record occupies four bytes.");
    update.payload[13] = byte{3};
    require(decode_packet_structure(update, context).status == StructuredDecodeStatus::Malformed, "The byte count must agree with the record count.");

    auto bulk = packet(context, "map_chunk_bulk", "ffff0000000000");
    require(decode_packet_structure(bulk, context).status == StructuredDecodeStatus::Malformed, "A negative column count must not allocate an array.");
}

void check_legacy_bulk() {
    constexpr PacketContext context{47, ProtocolState::Play, PacketDirection::ServerToClient};
    auto bulk = packet(context, "map_chunk_bulk", "01020000000100000002000800000003000000040000");
    bulk.payload.resize(22 + 12544 + 256);
    const auto map = m1tmc::make_packet_field_map(bulk, context);
    const auto& first = range(map, "data[0]");
    const auto& second = range(map, "data[1]");
    require(map.status == StructuredDecodeStatus::Complete && first.offset == 22 && first.length == 12544, "One lit section includes both light planes and biomes.");
    require(second.offset == 12566 && second.length == 256, "The following empty column must retain its biome data.");
    bulk.payload.pop_back();
    require(decode_packet_structure(bulk, context).status == StructuredDecodeStatus::Malformed, "Truncated columns must not consume the remainder as opaque data.");
}

void check_section(PacketContext context) {
    auto update = packet(context, "multi_block_change", "ffffffffffffffff");
    if (context.protocol_version <= 762) {
        update.payload.push_back(byte{0});
    }
    update.payload.push_back(byte{1});
    const auto offset = update.payload.size();
    const auto record = m1tmc::encode_varlong(9007199254740993LL);
    update.payload.insert(update.payload.end(), record.begin(), record.end());

    const auto map = m1tmc::make_packet_field_map(update, context);
    const auto& y = range(map, "chunkCoordinates.y");
    const auto& value = range(map, "records[0]");
    require(y.value == "-1" && y.offset == 5 && y.length == 3 && m1tmc::packet_field_byte_mask(y, 5) == 15, "The low 20 bits are signed and share a byte with Z.");
    require(value.offset == offset && value.length == 8 && value.value == "9007199254740993", "The packed state and position use one exact VarLong.");
    require(m1tmc::edit_packet_field(update, context, "records[0]=9007199254740993") == update.payload, "An unchanged VarLong must retain every byte.");

    update.payload.resize(offset);
    update.payload.insert(update.payload.end(), 10, byte{0x80});
    require(decode_packet_structure(update, context).status == StructuredDecodeStatus::Malformed, "An unterminated ten-byte record must fail.");
}

void check_lighting(PacketContext context) {
    const auto version = context.protocol_version;
    auto light = packet(context, "update_light", "0000");
    auto& data = light.payload;
    if (version >= 735 && version <= 762) {
        data.push_back(byte{0});
    }

    const auto mask = data.size();
    if (version < 755) {
        data.insert(data.end(), {byte{1}, byte{0}, byte{0}, byte{0}});
    } else {
        data.push_back(byte{1});
        m1tmc::test::append_big_endian(data, 1, version < 777 ? 8 : 1);
        data.insert(data.end(), {byte{0}, byte{0}, byte{0}, byte{1}});
    }
    append_varint(data, 2048);
    const auto offset = data.size();
    data.insert(data.end(), 2048, byte{0x3a});
    if (version >= 755) {
        data.push_back(byte{0});
    }

    const auto decoded = decode_packet_structure(light, context);
    require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == data.size(), "A full light section must fit normal inspection limits.");
    const auto map = m1tmc::make_packet_field_map(light, context);
    const auto& section = range(map, "skyLight[0]");
    const auto& length = range(map, "skyLight[0].length");
    require(section.offset == offset && section.length == 2048 && !section.encoding, "Section bytes must exclude the length prefix.");
    require(length.offset == offset - 2 && length.length == 2 && !length.encoding, "The byte count must remain read-only.");

    if (version < 755) {
        data[mask + 2] = byte{1};
        require(decode_packet_structure(light, context).status == StructuredDecodeStatus::Malformed, "Light and empty masks cannot overlap.");
        data[mask + 2] = byte{0};
    }
    data[offset - 2] = byte{0xff};
    data[offset - 1] = byte{0x0f};
    data.erase(data.begin() + offset);
    require(decode_packet_structure(light, context).status == StructuredDecodeStatus::Malformed, "A self-consistent short buffer is still an invalid light section.");
}

void check_switches(PacketContext context) {
    auto window = packet(context, "open_window", "01");
    append_string(window.payload, "EntityHorse");
    append_string(window.payload, "{}");
    window.payload.push_back(byte{2});
    m1tmc::test::append_big_endian(window.payload, 42, 4);
    const auto decoded = decode_packet_structure(window, context);
    const auto entity = m1tmc::find_packet_field(decoded.fields, "entityId");
    require(decoded.status == StructuredDecodeStatus::Complete && entity && (*entity)->offset == 17 && (*entity)->integer == 42, "Selectors must use the wire string without display quotes.");
    window.payload.pop_back();
    require(decode_packet_structure(window, context).status == StructuredDecodeStatus::Malformed, "A selected branch cannot silently drop a missing byte.");
}

void check_score_format(PacketContext context) {
    auto score = packet(context, "scoreboard_score", "0000000001010a00");
    auto objective = packet(context, "scoreboard_objective", "00000a000001020a00");
    for (auto* sample : {&score, &objective}) {
        const auto decoded = decode_packet_structure(*sample, context);
        const auto style = m1tmc::find_packet_field(decoded.fields, "styling");
        require(decoded.status == StructuredDecodeStatus::Complete && style && (*style)->length == 2, "A present number format must select the matching NBT branch.");
        sample->payload.pop_back();
        require(decode_packet_structure(*sample, context).status == StructuredDecodeStatus::Malformed, "An incomplete style must not be treated as absent.");
    }
}

void check_particles(PacketContext context) {
    const auto version = context.protocol_version;
    const auto& particle = m1tmc::get_play_packet_schema(version)->at("types").at("Particle")[1];
    const auto& cases = particle[1].at("type")[1].at("fields");
    auto packet_with_type = [&](int id) {
        auto event = packet(context, "world_particles", "00");
        event.payload.resize(version == 777 ? 0 : version < 769 ? 45 : 46);
        append_varint(event.payload, id);
        if (version == 777) {
            event.payload.insert(event.payload.end(), 52, byte{0});
        }
        return event;
    };

    for (const auto& [id, label] : particle[0].at("type")[1].at("mappings").items()) {
        const auto name = label.get<std::string>();
        if (cases.contains(name) && cases.at(name) != "void") {
            continue;
        }
        const auto event = packet_with_type(std::stoi(id));
        require(decode_packet_structure(event, context).status == StructuredDecodeStatus::Complete, name);
    }

    const auto unknown = packet_with_type(2000);
    require(decode_packet_structure(unknown, context).status == StructuredDecodeStatus::Partial, "An unknown particle cannot inherit an empty payload.");
}

void check_equipment(PacketContext context) {
    const auto equipment = packet(context, "entity_equipment", "0182000300");
    const auto map = m1tmc::make_packet_field_map(equipment, context);
    const auto& slot = range(map, "equipments[0].slot");
    require(slot.value == "2" && m1tmc::packet_field_byte_mask(slot, 1) == 127, "The continuation bit is outside the slot.");
    const auto edited = m1tmc::edit_packet_field(equipment, context, "equipments[0].slot=5");
    require(edited && *edited == *m1tmc::decode_hex("0185000300", 5), "Editing a slot must retain the next item.");

    const auto fields = m1tmc::discover_packet_fields(equipment.identifier, context);
    const auto field = std::ranges::find_if(fields.fields, [&](const auto& candidate) { return candidate.field_path() == slot.path; });
    require(field != fields.fields.end() && field->editing && field->editing->bits == 7, "Field discovery must apply the same unsigned seven-bit limit as live editing.");
    require(!m1tmc::validate_packet_field_literal(*field->editing, "-1"), "A negative slot cannot be offered as a valid edit.");
}

}

int main() {
    return m1tmc::test::run([] {
        check_legacy_bulk();
        for (const auto& definition : m1tmc::supported_protocols()) {
            const int version = definition.version;
            const PacketContext context{version, ProtocolState::Play, PacketDirection::ServerToClient};
            check_audit(version);
            if (version <= 5) {
                check_legacy_items(context);
            } else if (version < 477) {
                check_switches(context);
            } else {
                check_lighting(context);
            }

            if (version >= 735) {
                check_equipment(context);
            }
            if (version >= 751) {
                check_section(context);
            }
            if (version >= 765) {
                check_score_format(context);
            }
            if (version >= 766) {
                check_particles(context);
            }
        }

        return 0;
    });
}
