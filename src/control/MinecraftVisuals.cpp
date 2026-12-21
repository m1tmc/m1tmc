// SPDX-License-Identifier: MPL-2.0

#include "control/MinecraftInterface.hpp"

#include "codec/Binary.hpp"
#include "codec/PacketReader.hpp"

#include <algorithm>
#include <bit>
#include <random>
#include <stdexcept>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

constexpr int32_t last_visual_id = -65537;
constexpr std::size_t maximum_parts = 128;

string session_prefix() {
    std::random_device random;
    string prefix(12, '\0');
    for (auto& character : prefix) {
        character = static_cast<char>(random());
    }
    prefix[6] = static_cast<char>((prefix[6] & 15) | 64);
    prefix[8] = static_cast<char>((prefix[8] & 63) | 128);
    return prefix;
}

int32_t suffix(std::span<const byte> uuid) {
    return std::bit_cast<int32_t>(static_cast<std::uint32_t>(fixed_bits(uuid.last(4))));
}

}

string MinecraftInterface::visual_uuid(int32_t id) const {
    vector<byte> bytes;
    append_fixed_bytes(bytes, id, 4);
    return uuid_prefix + string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

string MinecraftInterface::visual(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now) {
    if (protocol < 762) {
        return "World visuals require Minecraft 1.19.4 or later. This step was skipped.";
    }

    const auto& options = request.options;
    const auto id = options.value("id", "");
    if (request.operation == "remove_visual" || request.operation == "clear_visuals") {
        remove_visuals(output, request.owner, id);
        return {};
    }

    const bool relative = options.value("relative", false);
    if (relative && !request.player) {
        remove_visuals(output, request.owner, id);
        return "The player position is unknown. The world visual was hidden.";
    }
    auto displays = world_visual_parts(request.operation, options, relative ? *request.player : EffectPosition{});
    if (!displays) {
        throw std::invalid_argument(displays.error());
    }

    const VisualKey key{request.owner, id};
    std::size_t count = displays->size();
    for (const auto& [other, parts] : visuals) {
        if (key != other) {
            count += parts.size();
        }
    }
    if (count > maximum_parts) {
        return "The client already has too many displays. Remove a visual to stay within 128 parts.";
    }
    if (uuid_prefix.empty()) {
        uuid_prefix = session_prefix();
    }
    auto next = next_visual;
    vector<Part> replacement;
    vector<int32_t> retired;
    const auto previous = visuals.find(key);
    if (previous != visuals.end()) {
        for (const auto& part : previous->second) {
            const auto index = replacement.size();
            if (index >= displays->size() || part.display.block.empty() != displays->at(index).block.empty()) {
                retired.push_back(part.id);
                if (index < displays->size()) {
                    replacement.push_back({});
                }
            } else {
                replacement.push_back(part);
            }
        }
    }
    output.destroy_displays(retired);
    replacement.resize(displays->size());

    for (std::size_t i = 0; i < displays->size(); ++i) {
        auto& part = replacement[i];
        auto& display = displays->at(i);
        if (!part.id) {
            while (next >= last_visual_id && (server_entities.contains(next) || server_uuids.contains(next))) {
                --next;
            }
            if (next < last_visual_id) {
                throw std::invalid_argument("No unused local display IDs remain. Reconnect before creating more visuals.");
            }
            part.id = next--;
            output.spawn_display(part.id, visual_uuid(part.id), display.block.empty(), display.position);
            output.style_display(part.id, display);
        } else {
            if (part.display.position != display.position) {
                output.move_display(part.id, display.position);
                part.display.position = display.position;
            }
            if (part.display != display) {
                output.style_display(part.id, display, &part.display);
            }
        }
        part.display = std::move(display);
    }

    if (now >= visual_window + std::chrono::seconds(1)) {
        visual_window = now;
        visual_packets = 0;
    }
    if (visual_packets + output.packets.size() > 256) {
        output.packets.clear();
        return "World visuals reached 256 packets in one second. Slow down updates.";
    }
    visual_packets += output.packets.size();
    next_visual = next;
    visuals.insert_or_assign(key, std::move(replacement));
    return {};
}

void MinecraftInterface::remove_visuals(InterfacePackets& output, std::uint64_t owner, string_view id) {
    vector<int32_t> retired;
    std::erase_if(visuals, [&](const auto& entry) {
        if ((owner && owner != entry.first.first) || (!id.empty() && id != entry.first.second)) {
            return false;
        }
        for (const auto& part : entry.second) {
            retired.push_back(part.id);
        }
        return true;
    });
    output.destroy_displays(retired);
}

void MinecraftInterface::observe_visuals(InterfacePackets& output, string_view name, std::span<const byte> payload) {
    if (name == "login" || name == "respawn") {
        remove_visuals(output, 0);
        if (name == "login" && payload.size() >= 4) {
            const auto player = suffix(payload.first(4));
            if (player <= -2 && player >= last_visual_id) {
                server_entities.insert(player);
            }
        }
        return;
    }
    if (name != "spawn_entity" && name != "named_entity_spawn" && name != "spawn_entity_experience_orb") {
        return;
    }
    PacketReader reader(payload);
    const auto id = reader.read_varint();
    if (!id) {
        return;
    }
    if (*id <= -2 && *id >= last_visual_id) {
        server_entities.insert(*id);
    }

    std::optional<int32_t> uuid;
    if (name != "spawn_entity_experience_orb") {
        if (uuid_prefix.empty()) {
            uuid_prefix = session_prefix();
        }
        const auto bytes = reader.read_span(16);
        if (bytes && std::ranges::equal(bytes->first(12), std::as_bytes(std::span(uuid_prefix)))) {
            uuid = suffix(*bytes);
            if (*uuid <= -2 && *uuid >= last_visual_id) {
                server_uuids.insert(*uuid);
            }
        }
    }
    if (*id >= 0 && !uuid) {
        return;
    }

    vector<int32_t> retired;
    std::erase_if(visuals, [&](const auto& entry) {
        if (std::ranges::none_of(entry.second, [&](const Part& part) { return part.id == *id || part.id == uuid; })) {
            return false;
        }
        for (const auto& part : entry.second) {
            retired.push_back(part.id);
        }
        return true;
    });
    output.destroy_displays(retired);
}

bool MinecraftInterface::local_interaction(string_view name, std::span<const byte> payload) const {
    if (next_visual == -2) {
        return false;
    }
    if (name == "spectate") {
        if (payload.size() != 16 || !std::ranges::equal(payload.first(12), std::as_bytes(std::span(uuid_prefix)))) {
            return false;
        }
        const auto id = suffix(payload);
        return id <= -2 && id > next_visual && !server_uuids.contains(id);
    }
    if (name != "use_entity" && name != "attack" && name != "pick_item_from_entity" &&
        name != "query_entity_nbt" && name != "spectate_entity" && name != "entity_action") {
        return false;
    }
    PacketReader reader(payload);
    if (name == "query_entity_nbt" && !reader.read_varint()) {
        return false;
    }
    const auto id = reader.read_varint();
    return id && *id <= -2 && *id > next_visual && !server_entities.contains(*id);
}

}
