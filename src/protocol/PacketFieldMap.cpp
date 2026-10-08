#include "protocol/PacketFieldMap.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::min;
using std::move;
using std::size_t;
using std::string;
using std::uint8_t;
using std::uint64_t;
using std::vector;

uint8_t packet_field_byte_mask(const PacketFieldRange& field, size_t offset) {
    if (offset < field.offset || offset - field.offset >= field.length) return 0;
    if (!field.encoding || !field.encoding->bits) return 255;
    const auto& encoding = *field.encoding;
    if (encoding.length == 0 || encoding.length > 8 || encoding.bits > 64 || encoding.shift > 64 - encoding.bits || encoding.shift + encoding.bits > encoding.length * 8) return 0;
    if (offset < encoding.offset || offset - encoding.offset >= encoding.length) return 0;
    const auto bits = encoding.bits == 64 ? ~uint64_t{0} : (uint64_t{1} << encoding.bits) - 1;
    const auto shift = (encoding.length - 1 - (offset - encoding.offset)) * 8;
    return static_cast<uint8_t>((bits << encoding.shift) >> shift);
}

namespace {

void flatten(const vector<PacketField>& fields, const string& prefix, size_t payload_size, vector<PacketFieldRange>& ranges) {
    for (const auto& field : fields) {
        const auto path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        const bool flags = field.type == "bitflags" || field.type.ends_with(" / bitflags");
        const bool string_field = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");
        if ((field.children.empty() || string_field) && field.length && !field.value.empty() && field.offset < payload_size && field.length <= payload_size - field.offset) {
            PacketFieldRange range{path, field.type, field.value, field.offset, field.length, field.encoding};
            if (range.encoding && range.encoding->bits) {
                const auto& encoding = *range.encoding;
                if (encoding.offset >= payload_size || encoding.length > payload_size - encoding.offset) continue;
                range.offset = encoding.offset;
                range.length = encoding.length;
                while (range.length && !packet_field_byte_mask(range, range.offset)) { ++range.offset; --range.length; }
                while (range.length && !packet_field_byte_mask(range, range.offset + range.length - 1)) --range.length;
            }
            if (range.length) ranges.push_back(move(range));
        }
        if (flags && field.children.size() > 1) {
            for (const auto& child : field.children) if (child.name != "raw") flatten({child}, path, payload_size, ranges);
        } else flatten(field.children, path, payload_size, ranges);
    }
}

}

PacketFieldMap make_packet_field_map(const MinecraftPacket& packet, const PacketContext& context) {
    const auto decoded = decode_packet_structure(packet, context, {8192, 64, 4096});
    PacketFieldMap map{decoded.status, decoded.consumed, decoded.message, {}};
    flatten(decoded.fields, {}, packet.payload.size(), map.fields);
    return map;
}

vector<size_t> packet_fields_overlapping(const PacketFieldMap& map, size_t offset, size_t length) {
    vector<size_t> matches;
    if (!length) return matches;
    for (size_t index = 0; index < map.fields.size(); ++index) {
        const auto& field = map.fields[index];
        if (!field.length) continue;
        if (field.offset >= offset ? field.offset - offset < length : offset - field.offset < field.length) matches.push_back(index);
    }
    return matches;
}

}
