// SPDX-License-Identifier: MPL-2.0

#include "control/MinecraftInterface.hpp"

#include "codec/Binary.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/data/EffectChoices.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::string;
using std::string_view;
using std::vector;

namespace {

string sound_resource(string name, int protocol) {
    if (name.starts_with("minecraft:")) {
        name.erase(0, 10);
    }
    const auto choice = std::ranges::find(minecraft_sounds, name, &SoundChoice::name);
    if (choice != std::end(minecraft_sounds)) {
        if (protocol < choice->first) {
            return {};
        }
        if (protocol < 107) {
            return string(choice->legacy);
        }
        if (protocol < 393 && !choice->flattened_from.empty()) {
            name = choice->flattened_from;
        }
    }
    return name.contains(':') ? name : "minecraft:" + name;
}

}

string MinecraftInterface::effect(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now) {
    const auto& operation = request.operation;
    const auto& settings = request.options;
    const auto owner = request.owner;
    if (now >= window + std::chrono::seconds(1)) {
        window = now;
        effects = 0;
        particles = 0;
    }
    const auto amount = operation == "particles" ? std::max(1, settings.value("count", 1)) : 0;
    if (effects >= 64 || particles + amount > 1024) {
        return "The client reached its one second limit of 64 effects or 1024 particles. Slow down the pattern.";
    }

    string notice;
    if (operation == "set_time" || operation == "set_weather") {
        const bool clock = operation == "set_time";
        auto& current = clock ? local_clock : local_weather;
        if (current.owner && current.owner != owner) {
            return clock ? "Another program controls the time of day." : "Another program controls the weather.";
        }
        if (current.content == settings) {
            return {};
        }
        if (clock) {
            if (!time) {
                return "Wait for a server time update. Minecraft 26.1 and later also need the Overworld clock registry.";
            }
            current = {owner, {}, settings};
            output.time(local_time(protocol));
        } else {
            if (!weather) {
                return "Wait for server weather before changing it locally.";
            }
            current = {owner, {}, settings};
            const auto type = settings.at("weather").get<string>();
            output.weather(type != "clear", type != "clear", type == "thunder");
        }
    } else {
        EffectPosition position{settings.value("x", 0.0), settings.value("y", 0.0), settings.value("z", 0.0)};
        if (operation != "stop_sound" && settings.value("relative", true)) {
            if (!request.player) {
                return "Wait for the local player position or choose absolute coordinates.";
            }
            for (std::size_t i = 0; i < position.size(); ++i) {
                position[i] += (*request.player)[i];
                if (!std::isfinite(position[i]) || std::abs(position[i]) > 30000000) {
                    return "The requested position is outside the Minecraft world.";
                }
            }
        }

        if (operation == "particles") {
            auto name = settings.at("particle").get<string>();
            if (name == "dust_color_transition" && protocol < 755) {
                name = "dust";
                notice = "Color transitions require Minecraft 1.17. Using dust in the starting color.";
            }
            const auto particle = std::ranges::find(minecraft_particles, name, &ParticleChoice::name);
            const auto version = std::ranges::upper_bound(particle_versions, protocol);
            const auto index = version == std::begin(particle_versions) ? 0 : version - std::begin(particle_versions) - 1;
            const auto id = particle->ids[index];
            if (id < 0 || (protocol < 47 && particle->legacy.empty())) {
                return "This release lacks the selected particle. Try flame, heart or note.";
            }
            if (protocol < 393 && name == "dust") {
                notice = "This release uses classic red dust. Custom dust color and size require Minecraft 1.13.";
            }
            output.particles(*particle, id, position, settings);
        } else {
            const auto resource = sound_resource(settings.at("sound").get<string>(), protocol);
            if (resource.empty()) {
                return "This release lacks the selected sound. Try block.note_block.harp.";
            }
            const auto source = settings.value("category", "player");
            const int category = static_cast<int>(std::ranges::find(sound_categories, source) - std::begin(sound_categories));
            if (protocol < 107 || (category == 10 && protocol < 771)) {
                notice = "This sound category is unavailable. The client will use its default volume controls.";
            }
            const int channel = category == 10 && protocol < 771 ? 0 : category;
            const auto key = std::pair{resource, channel};
            if (operation == "stop_sound") {
                if (protocol < 110) {
                    return "Stopping sounds requires Minecraft 1.9.3 or later.";
                }
                const auto found = sounds.find(key);
                if (found == sounds.end() || found->second != owner) {
                    return "Only an unshared sound played by this program in this category can be stopped.";
                }
                output.stop_sound(resource, channel);
                sounds.erase(found);
                notice = "Minecraft also stops matching server sounds in this category.";
            } else {
                if (protocol >= 110) {
                    if (auto found = sounds.find(key); found != sounds.end()) {
                        if (found->second != owner) {
                            found->second = 0;
                        }
                    } else if (sounds.size() < 64) {
                        sounds.emplace(key, owner);
                    } else {
                        notice = "Sound tracking is full. This sound cannot be stopped early.";
                    }
                }
                output.sound(resource, channel, position, settings);
            }
        }
    }

    ++effects;
    particles += amount;
    return notice;
}

void MinecraftInterface::restore(InterfacePackets& output, std::uint64_t owner, string_view operation) {
    if (local_weather.owner && (!owner || local_weather.owner == owner) && operation != "restore_time") {
        if (weather) {
            output.weather(weather->raining, weather->rain, weather->thunder);
        }
        local_weather = {};
    }
    if (local_clock.owner && (!owner || local_clock.owner == owner) && operation != "restore_weather") {
        if (time) {
            output.time(time->payload);
        }
        local_clock = {};
    }
    if (operation.empty()) {
        std::erase_if(sounds, [owner](const auto& entry) { return !owner || entry.second == owner; });
    }
}

void MinecraftInterface::observe_clocks(std::span<const byte> payload) {
    if (decode_configuration_registry_identifier(payload) != "minecraft:world_clock") {
        return;
    }
    overworld_clock.reset();
    if (const auto names = decode_configuration_registry_names(payload)) {
        const auto found = std::ranges::find(names->entries, "minecraft:overworld");
        if (found != names->entries.end() && std::ranges::count(names->entries, "minecraft:overworld") == 1) {
            overworld_clock = static_cast<int>(found - names->entries.begin());
        }
    }
}

std::optional<MinecraftInterface::Time> MinecraftInterface::read_time(int protocol, std::span<const byte> payload) const {
    if (protocol < 775) {
        if (payload.size() != (protocol < 768 ? 16 : 17) || (protocol >= 768 && payload.back() > byte{1})) {
            return {};
        }
        return Time{{payload.begin(), payload.end()}, 8, payload.size()};
    }
    if (!overworld_clock || payload.size() > 8192) {
        return {};
    }

    PacketReader reader(payload);
    if (!reader.read_span(8)) {
        return {};
    }
    const auto count = reader.read_varint();
    if (!count || *count < 0 || *count > 256) {
        return {};
    }
    Time result;
    for (int i = 0; i < *count; ++i) {
        const auto id = reader.read_varint();
        const auto start = payload.size() - reader.remaining().size();
        const auto ticks = decode_varlong(reader.remaining());
        if (!id || *id < 0 || !ticks || !*ticks || !reader.read_span((**ticks).encoded_byte_count + 8)) {
            return {};
        }
        if (*id == *overworld_clock) {
            if (result.start) {
                return {};
            }
            result.start = start;
            result.end = payload.size() - reader.remaining().size();
        }
    }
    if (reader.has_remaining_data()) {
        return {};
    }
    if (result.start) {
        result.payload.assign(payload.begin(), payload.end());
    }
    return result;
}

vector<byte> MinecraftInterface::local_time(int protocol) const {
    const auto ticks = local_clock.content.at("ticks").get<int>();
    const auto& server = time->payload;
    vector<byte> result(server.begin(), server.begin() + time->start);
    if (protocol >= 775) {
        const auto encoded = encode_varlong(ticks);
        result.insert(result.end(), encoded.begin(), encoded.end());
        append_fixed_bytes(result, 0, 8);
        result.insert(result.end(), server.begin() + time->end, server.end());
    } else if (protocol >= 768) {
        append_fixed_bytes(result, ticks, 8);
        result.push_back(byte{0});
    } else {
        append_fixed_bytes(result, -std::max(1, ticks), 8);
    }
    return result;
}

std::optional<MinecraftPacket> MinecraftInterface::atmosphere(int protocol, string_view name, std::span<const byte> payload) {
    InterfacePackets output(protocol);
    if (name == "update_time") {
        auto sample = read_time(protocol, payload);
        if (!sample) {
            return {};
        }
        if (!sample->start) {
            if (time) {
                std::copy_n(payload.begin(), 8, time->payload.begin());
            }
            return {};
        }

        time = std::move(sample);
        if (local_clock.owner) {
            output.time(local_time(protocol));
        }
        if (protocol >= 775) {
            auto& saved = time->payload;
            saved.resize(8);
            saved.push_back(byte{1});
            const auto id = encode_varint(*overworld_clock);
            saved.insert(saved.end(), id.begin(), id.end());
            const auto entry = payload.subspan(time->start, time->end - time->start);
            time->start = saved.size();
            saved.insert(saved.end(), entry.begin(), entry.end());
            time->end = saved.size();
        }
        if (local_clock.owner) {
            return std::move(output.packets.front());
        }
    } else if (name == "game_state_change" && payload.size() == 5) {
        const auto reason = std::to_integer<int>(payload.front());
        const auto value = std::bit_cast<float>(static_cast<std::uint32_t>(fixed_bits(payload.subspan(1))));
        if (!std::isfinite(value) || value < 0 || value > 1) {
            return {};
        }
        if (reason == 1 || reason == 2) {
            if (!weather) {
                weather = Weather{};
            }
            weather->raining = reason == 1;
            weather->rain = reason == 1 ? 0 : 1;
        } else if (reason == 7 && weather) {
            weather->rain = value;
        } else if (reason == 8 && weather) {
            weather->thunder = value;
        } else {
            return {};
        }
        if (local_weather.owner) {
            const auto type = local_weather.content.at("weather").get<string>();
            output.weather(type != "clear", type != "clear", type == "thunder");
            return std::move(output.packets[reason == 8 ? 2 : 1]);
        }
    }
    return {};
}

}
