// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketFieldMap.hpp"

#include <utility>

namespace m1tmc {

using std::size_t;
using std::string;
using std::uint64_t;
using std::uint8_t;
using std::vector;

namespace {

constexpr StructuredDecodeLimits FIELD_MAP_LIMITS{.nodes = 8192, .depth = 64, .entries = 4096};

void add_field_range(const PacketField& field, const string& path, size_t payload_size, vector<PacketFieldRange>& ranges) {
    const bool string_field = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");

    const bool buffer = field.read_encoding && field.read_encoding->kind == "buffer";
    if (!field.children.empty() && !string_field && !buffer) {
        return;
    }

    if (
        field.length == 0 ||
        field.value.empty() ||
        field.offset >= payload_size ||
        field.length > payload_size - field.offset
    ) {
        return;
    }

    PacketFieldRange range{path, field.type, field.value, field.offset, field.length, field.encoding};

    if (buffer) {
        range.offset = field.read_encoding->offset;
        range.length = field.read_encoding->length;
    } else if (range.encoding && range.encoding->bits != 0) {
        const auto& encoding = *range.encoding;

        if (encoding.offset >= payload_size || encoding.length > payload_size - encoding.offset) {
            return;
        }

        range.offset = encoding.offset;
        range.length = encoding.length;

        while (range.length != 0 && packet_field_byte_mask(range, range.offset) == 0) {
            ++range.offset;
            --range.length;
        }

        while (range.length != 0 && packet_field_byte_mask(range, range.offset + range.length - 1) == 0) {
            --range.length;
        }
    }

    if (range.length != 0) {
        ranges.push_back(std::move(range));
    }
}

void flatten_field(const PacketField& field, const string& prefix, size_t payload_size, vector<PacketFieldRange>& ranges) {
    const string path = packet_field_path(prefix, field.name);
    add_field_range(field, path, payload_size, ranges);

    const bool flags = field.type == "bitflags" || field.type.ends_with(" / bitflags");

    for (const auto& child : field.children) {
        if (flags && field.children.size() > 1 && child.name == "raw") {
            continue;
        }

        flatten_field(child, path, payload_size, ranges);
    }
}

}

PacketFieldMap make_packet_field_map(const MinecraftPacket& packet, const PacketContext& context) {
    const auto decoded = decode_packet_structure(packet, context, FIELD_MAP_LIMITS);
    PacketFieldMap map{decoded.status, decoded.consumed, decoded.message, {}};

    for (const auto& field : decoded.fields) {
        flatten_field(field, {}, packet.payload.size(), map.fields);
    }

    return map;
}

uint8_t packet_field_byte_mask(const PacketFieldRange& field, size_t offset) {
    if (offset < field.offset || offset - field.offset >= field.length) {
        return 0;
    }

    if (!field.encoding || field.encoding->bits == 0) {
        return 255;
    }

    const auto& encoding = *field.encoding;

    if (
        encoding.length == 0 ||
        encoding.length > 8 ||
        encoding.bits > 64 ||
        encoding.shift > 64 - encoding.bits ||
        encoding.shift + encoding.bits > encoding.length * 8
    ) {
        return 0;
    }

    if (offset < encoding.offset || offset - encoding.offset >= encoding.length) {
        return 0;
    }

    const uint64_t bits = encoding.bits == 64 ? ~uint64_t{0} : (uint64_t{1} << encoding.bits) - 1;
    const size_t byte_index = offset - encoding.offset;
    const size_t byte_shift = (encoding.length - 1 - byte_index) * 8;

    return static_cast<uint8_t>((bits << encoding.shift) >> byte_shift);
}

vector<size_t> packet_fields_overlapping(const PacketFieldMap& map, size_t offset, size_t length) {
    vector<size_t> matches;

    if (length == 0) {
        return matches;
    }

    for (size_t index = 0; index < map.fields.size(); ++index) {
        const auto& field = map.fields[index];

        if (field.length == 0) {
            continue;
        }

        bool overlaps;

        if (field.offset >= offset) {
            overlaps = field.offset - offset < length;
        } else {
            overlaps = offset - field.offset < field.length;
        }

        if (overlaps) {
            matches.push_back(index);
        }
    }

    return matches;
}

}
