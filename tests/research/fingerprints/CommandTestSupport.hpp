// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "research/ResearchPacketTestSupport.hpp"

namespace m1tmc::test::commands {

using m1tmc::test::research::append_string;
using m1tmc::test::research::append_varint;
using m1tmc::test::v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER;
using m1tmc::test::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
using std::byte;
using std::int32_t;
using std::string;
using std::vector;

struct CommandNode {
    unsigned char flags = 0;
    vector<int32_t> children;
    string name;
    int32_t redirect = 0;
    int32_t parser = 0;
    vector<byte> properties;
    string suggestion_type;
};

inline CommandNode root(vector<int32_t> children) {
    CommandNode node;
    node.children = std::move(children);

    return node;
}

inline CommandNode literal(string name, vector<int32_t> children = {}) {
    CommandNode node;
    node.flags = 1;
    node.name = std::move(name);
    node.children = std::move(children);

    return node;
}

inline CommandNode argument(int32_t parser, vector<byte> properties = {}) {
    CommandNode node;
    node.flags = 2;
    node.name = "value";
    node.parser = parser;
    node.properties = std::move(properties);

    return node;
}

inline MinecraftPacket tree(const vector<CommandNode>& nodes, int32_t root_index = 0) {
    MinecraftPacket packet{CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, static_cast<int32_t>(nodes.size()));

    for (const auto& node : nodes) {
        packet.payload.push_back(static_cast<byte>(node.flags));
        append_varint(packet.payload, static_cast<int32_t>(node.children.size()));

        for (const auto child : node.children) {
            append_varint(packet.payload, child);
        }

        if (node.flags & 8) {
            append_varint(packet.payload, node.redirect);
        }

        if ((node.flags & 3) != 0) {
            append_string(packet.payload, node.name);
        }

        if ((node.flags & 3) == 2) {
            append_varint(packet.payload, node.parser);
            packet.payload.insert(packet.payload.end(), node.properties.begin(), node.properties.end());

            if (node.flags & 16) {
                append_string(packet.payload, node.suggestion_type);
            }
        }
    }

    append_varint(packet.payload, root_index);

    return packet;
}

inline MinecraftPacket suggestions(const vector<string>& values, int32_t transaction = 7, bool tooltip = false, int32_t start = 1, int32_t length = 0) {
    MinecraftPacket packet{CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, transaction);
    append_varint(packet.payload, start);
    append_varint(packet.payload, length);
    append_varint(packet.payload, static_cast<int32_t>(values.size()));

    for (const auto& value : values) {
        append_string(packet.payload, value);
        packet.payload.push_back(tooltip ? byte{1} : byte{0});

        if (tooltip) {
            packet.payload.insert(packet.payload.end(), {byte{8}, byte{0}, byte{4}, byte{'h'}, byte{'i'}, byte{'n'}, byte{'t'}});
        }
    }

    return packet;
}

}
