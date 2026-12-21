// SPDX-License-Identifier: MPL-2.0

#include "protocol/InterfacePackets.hpp"

#include "codec/Binary.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/data/DisplayBlocks.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace m1tmc {

using std::byte;
using std::string_view;

namespace {

int display_type(int protocol, bool text) {
    const auto registry = get_entity_type_registry(protocol);
    const auto name = text ? "text_display" : "block_display";
    for (const auto& [id, type] : registry) {
        if (type == name) {
            return id;
        }
    }
    throw std::invalid_argument("No display entity mapping for this version.");
}

int block_state(int protocol, const std::string& block) {
    const auto states = std::ranges::find(display_block_states, protocol, &DisplayBlockStates::protocol);
    const auto material = std::ranges::find(visual_blocks, block);
    if (states == std::end(display_block_states) || material == std::end(visual_blocks)) {
        throw std::invalid_argument("No block state mapping for this display block and version.");
    }
    return states->ids[material - std::begin(visual_blocks)];
}

int vector_serializer(int protocol) {
    if (protocol >= 775) {
        return 39;
    }
    if (protocol >= 774) {
        return 35;
    }
    if (protocol >= 773) {
        return 34;
    }
    if (protocol >= 770) {
        return 33;
    }
    return protocol >= 766 ? 29 : 26;
}

void coordinates(std::vector<byte>& bytes, const EffectPosition& position) {
    for (double value : position) {
        append_fixed_bytes(bytes, std::bit_cast<std::uint64_t>(value), 8);
    }
}

EffectPosition corner(const WorldDisplay& display) {
    const auto& [x, y, z, w] = display.rotation;
    const auto& [a, b, c] = display.scale;
    const auto u = y * c - z * b;
    const auto v = z * a - x * c;
    const auto t = x * b - y * a;
    return {
        -a / 2 - w * u - y * t + z * v,
        -b / 2 - w * v - z * u + x * t,
        -c / 2 - w * t - x * v + y * u
    };
}

}

void InterfacePackets::spawn_display(std::int32_t id, string_view uuid, bool text, const EffectPosition& position) {
    packet("spawn_entity");
    integer(id);
    auto& bytes = packets.back().payload;
    const auto data = std::as_bytes(std::span(uuid));
    bytes.insert(bytes.end(), data.begin(), data.end());
    integer(display_type(protocol, text));
    coordinates(bytes, position);
    bytes.insert(bytes.end(), protocol >= 773 ? 5 : 10, byte{});
}

void InterfacePackets::move_display(std::int32_t id, const EffectPosition& position) {
    packet("entity_teleport");
    integer(id);
    auto& bytes = packets.back().payload;
    coordinates(bytes, position);
    bytes.insert(bytes.end(), protocol >= 768 ? 37 : 3, byte{});
}

void InterfacePackets::style_display(std::int32_t id, const WorldDisplay& display, const WorldDisplay* previous) {
    packet("entity_metadata");
    integer(id);
    auto& bytes = packets.back().payload;
    const auto field = [&](int index, int serializer) {
        bytes.push_back(static_cast<byte>(index));
        integer(serializer);
    };
    const auto vector = [&](const auto& values) {
        for (double value : values) {
            append_fixed_bytes(bytes, std::bit_cast<std::uint32_t>(static_cast<float>(value)), 4);
        }
    };

    const int translation = protocol >= 764 ? 11 : 10;
    const int vector_type = vector_serializer(protocol);
    if (display.glow != (previous && previous->glow)) {
        field(0, 0);
        bytes.push_back(display.glow ? byte{0x40} : byte{});
        if (display.glow) {
            field(translation + 11, 1);
            integer(0x71ffff);
        }
    }
    if (previous && (display.smooth || previous->smooth)) {
        field(8, 1);
        integer(0);
        field(9, 1);
        integer(display.smooth ? 2 : 0);
    }
    if (!previous && protocol >= 764) {
        field(10, 1);
        integer(2);
    }
    if (!display.block.empty()) {
        field(translation, vector_type);
        vector(corner(display));
        field(translation + 2, vector_type + 1);
        vector(display.rotation);
    }
    field(translation + 1, vector_type);
    vector(display.scale);
    field(translation + 5, 1);
    integer((15 << 4) | (15 << 20));

    const int content = translation + 12;
    if (display.block.empty()) {
        field(translation + 4, 0);
        bytes.push_back(byte{3});
        field(content, 5);
        component(display.text);
        field(content + 4, 0);
        bytes.push_back(display.through ? byte{3} : byte{1});
    } else if (!previous || display.block != previous->block) {
        field(content, 14);
        integer(block_state(protocol, display.block));
    }
    bytes.push_back(byte{255});
}

void InterfacePackets::destroy_displays(std::span<const std::int32_t> ids) {
    if (ids.empty()) {
        return;
    }
    packet("entity_destroy");
    integer(static_cast<int>(ids.size()));
    for (const auto id : ids) {
        integer(id);
    }
}

}
