// SPDX-License-Identifier: MPL-2.0

#include "protocol/InterfacePackets.hpp"

#include "codec/Binary.hpp"
#include "protocol/data/EffectChoices.hpp"

#include <nlohmann/json.hpp>

#include <bit>
#include <cmath>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::string_view;

namespace {

void real(std::vector<byte>& payload, float value) {
    append_fixed_bytes(payload, std::bit_cast<std::uint32_t>(value), 4);
}

}

void InterfacePackets::sound(string_view resource, int category, const EffectPosition& position, const json& options) {
    packet(protocol < 761 ? "named_sound_effect" : "sound_effect");
    if (protocol >= 761) {
        integer(0);
    }
    string(resource);
    if (protocol >= 761) {
        integer(0);
    }
    if (protocol >= 107) {
        integer(category);
    }

    auto& payload = packets.back().payload;
    for (double coordinate : position) {
        append_fixed_bytes(payload, static_cast<std::int32_t>(coordinate * 8), 4);
    }
    real(payload, options.value("volume", 1.0f));
    const auto pitch = options.value("pitch", 1.0f);
    if (protocol < 210) {
        payload.push_back(static_cast<byte>(std::lround(pitch * 63)));
    } else {
        real(payload, pitch);
    }
    if (protocol >= 759) {
        append_fixed_bytes(payload, 0, 8);
    }
}

void InterfacePackets::stop_sound(string_view resource, int category) {
    if (protocol < 393) {
        packet("custom_payload");
        string("MC|StopSound");
        string(sound_categories[category]);
    } else {
        packet("stop_sound");
        integer(3);
        integer(category);
    }
    string(resource);
}

void InterfacePackets::particles(const ParticleChoice& particle, int id, const EffectPosition& position, const json& options) {
    packet("world_particles");
    auto& payload = packets.back().payload;
    const auto properties = [&] {
        const bool transition = particle.name == "dust_color_transition";
        if (protocol < 393 || (particle.name != "dust" && !transition)) {
            return;
        }

        const auto color = [&](const char* key, const char* fallback) {
            const auto rgb = std::stoul(options.value(key, fallback).substr(1), nullptr, 16);
            if (protocol < 768) {
                for (const int shift : {16, 8, 0}) {
                    real(payload, ((rgb >> shift) & 255) / 255.0f);
                }
            } else {
                append_fixed_bytes(payload, rgb, 4);
            }
        };
        color("color", "#ff3030");
        if (transition && protocol >= 768) {
            color("end_color", "#55ccff");
        }
        real(payload, options.value("size", 1.0f));
        if (transition && protocol < 768) {
            color("end_color", "#55ccff");
        }
    };

    if (protocol < 47) {
        string(particle.legacy);
    } else {
        if (protocol < 759) {
            append_fixed_bytes(payload, id, 4);
        } else if (protocol < 766 || protocol >= 777) {
            integer(id);
            if (protocol >= 777) {
                properties();
            }
        }
        integer(0);
        if (protocol >= 769) {
            integer(0);
        }
    }

    for (double coordinate : position) {
        if (protocol < 573) {
            real(payload, static_cast<float>(coordinate));
        } else {
            append_fixed_bytes(payload, std::bit_cast<std::uint64_t>(coordinate), 8);
        }
    }
    for (const auto key : {"spread_x", "spread_y", "spread_z"}) {
        real(payload, options.value(key, 0.0f));
    }
    const auto velocity = options.value("velocity", 0.0f);
    real(payload, velocity);
    const auto count = options.value("count", 1);
    if (protocol >= 777) {
        real(payload, velocity);
        real(payload, velocity);
        integer(count);
        integer(0);
    } else {
        append_fixed_bytes(payload, count, 4);
        if (protocol >= 766) {
            integer(id);
        }
        properties();
    }
}

void InterfacePackets::weather(bool raining, float rain, float thunder) {
    const auto change = [&](int reason, float value) {
        packet("game_state_change");
        integer(reason);
        real(packets.back().payload, value);
    };
    change(raining ? 1 : 2, 0);
    change(7, rain);
    change(8, thunder);
}

void InterfacePackets::time(std::span<const byte> payload) {
    packet("update_time");
    packets.back().payload.assign(payload.begin(), payload.end());
}

}
