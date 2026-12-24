// SPDX-License-Identifier: MPL-2.0

#include "control/MinecraftInterface.hpp"

#include "codec/Binary.hpp"
#include "codec/Hex.hpp"
#include "codec/PacketReader.hpp"

#include <algorithm>
#include <bit>
#include <random>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::string;
using std::string_view;
using std::unexpected;
using namespace std::chrono_literals;

namespace {

string identifier(const std::set<string>& reserved, bool uuid) {
    std::random_device random;
    for (int attempt = 0; attempt < 8; ++attempt) {
        std::vector<byte> bytes;
        for (int i = 0; i < 4; ++i) {
            append_fixed_bytes(bytes, random(), 4);
        }
        bytes[6] = (bytes[6] & byte{15}) | byte{64};
        bytes[8] = (bytes[8] & byte{63}) | byte{128};
        string id;
        if (uuid) {
            id.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        } else {
            append_hex(id, std::span(bytes).first(8));
        }
        if (!reserved.contains(id)) {
            return id;
        }
    }
    throw std::invalid_argument("No unused Minecraft interface ID was available.");
}

auto duration(const InterfacePackets::Timing& ticks) {
    return 50ms * (std::int64_t(ticks[0]) + ticks[1] + ticks[2]);
}

}

std::expected<InterfaceUpdate, string> MinecraftInterface::apply(std::int32_t protocol, const InterfaceRequest& request, Clock::time_point now) {
    const auto owner = request.owner;
    const auto& operation = request.operation;
    const auto& settings = request.options;
    const bool release = operation.empty();
    if (!owner || (!release && (!request.permission || !request.permission->load()))) {
        return unexpected("Minecraft interface update cancelled.");
    }
    if (!release) {
        if (const auto valid = validate_minecraft_options(operation, settings); !valid) {
            return unexpected(valid.error());
        }
    }

    InterfacePackets output(protocol);
    string notice;
    const auto skip = [](string reason) { return InterfaceUpdate{{}, std::move(reason)}; };
    try {
        if (release || menu_operation(operation)) {
            notice = menu.apply(output, protocol, request, now);
        }
        if (release) {
            remove_visuals(output, owner);
        } else if (world_visual_operation(operation)) {
            notice = visual(output, protocol, request, now);
        }
        if (release || operation == "restore_weather" || operation == "restore_time") {
            restore(output, owner, operation);
        } else if (operation == "play_sound" || operation == "stop_sound" || operation == "particles" ||
            operation == "set_time" || operation == "set_weather") {
            notice = effect(output, protocol, request, now);
        }

        if (operation == "sidebar") {
            if (!server_sidebar.empty()) {
                return skip("The server is using the sidebar. The local sidebar was skipped.");
            }
            if (sidebar.owner && sidebar.owner != owner) {
                return skip("Another program is using the sidebar.");
            }
            if (!sidebar.owner) {
                if (identifiers_full) {
                    return unexpected("Too many server interface IDs to safely add a sidebar.");
                }
                sidebar = {owner, identifier(objectives, false), {}};
            }
            output.sidebar(sidebar.id, sidebar.content, settings);
            sidebar.content = settings;
            if (protocol < InterfacePackets::binary_components) {
                notice = "This version shows values beside the label and a separate numeric order score.";
                if (output.shortened) {
                    notice += " Some formatting or text was shortened to fit.";
                }
            }
        }
        if ((operation == "remove_sidebar" || release) && sidebar.owner == owner) {
            output.sidebar(sidebar.id, sidebar.content, {});
            sidebar = {};
        }

        if (operation == "boss_bar" || operation == "remove_boss_bar") {
            if (protocol < InterfacePackets::boss_bars) {
                return skip("Boss bars require Minecraft 1.9 or later. This step was skipped.");
            }
            const auto key = std::pair{owner, settings.at("id").get<string>()};
            auto bar = bars.find(key);
            if (operation == "boss_bar") {
                if (bar == bars.end()) {
                    if (bars.size() >= 16 || identifiers_full) {
                        return unexpected("No boss bar slot is available. Remove an existing local bar or reconnect if the server ID limit was reached.");
                    }
                    auto reserved = boss_ids;
                    for (const auto& [name, existing] : bars) {
                        reserved.insert(existing.id);
                    }
                    bar = bars.emplace(key, Element{owner, identifier(reserved, true), {}}).first;
                }

                auto& element = bar->second;
                output.boss_bar(element.id, element.content, settings);
                element.content = settings;
            } else if (bar != bars.end()) {
                output.boss_bar(bar->second.id, bar->second.content, {});
                bars.erase(bar);
            }
        }
        if (release) {
            std::erase_if(bars, [&](const auto& entry) {
                if (entry.second.owner != owner) {
                    return false;
                }
                output.boss_bar(entry.second.id, entry.second.content, {});
                return true;
            });
        }

        if (operation == "action_bar" || operation == "title") {
            if (protocol < InterfacePackets::titles) {
                return skip("Titles and action bars require Minecraft 1.8 or later. This step was skipped.");
            }

            const bool overlay = operation == "action_bar";
            auto& element = overlay ? action : title;
            if (element.expires > now && element.owner != owner) {
                return skip("The server or another program is using this message area. The message was skipped.");
            }
            if (element.owner == owner && element.content == settings && element.expires > now + (overlay ? 1s : 0s)) {
                return {};
            }

            if (overlay) {
                output.action_bar(settings.at("text"));
                element = {owner, {}, settings, now + 3s};
            } else {
                output.title(settings);
                const auto ticks = duration({settings.value("fade_in", 10), settings.value("stay", 70), settings.value("fade_out", 20)});
                element = {owner, {}, settings, now + ticks};
            }
        }

        const bool interrupt = release && !request.let_messages_expire;
        if ((interrupt || operation == "clear_action_bar") && action.owner == owner) {
            if (action.expires > now) {
                output.action_bar("");
            }
            action = {};
        }
        if ((interrupt || operation == "clear_title") && title.owner == owner) {
            output.clear_title();
            output.title_time(timing);
            title = {};
        }
    } catch (const std::exception& error) {
        return unexpected(error.what());
    }

    InterfaceUpdate update{std::move(output.packets), std::move(notice)};
    if (operation == "open_menu" && update.notice.empty()) {
        update.opened_menu = menu.opening();
    }
    return update;
}

std::vector<MinecraftPacket> MinecraftInterface::reset(std::int32_t protocol) {
    InterfacePackets output(protocol);
    menu.reset(output);
    remove_visuals(output, 0);
    restore(output, 0, {});
    if (sidebar.owner) {
        output.sidebar(sidebar.id, sidebar.content, {});
    }
    for (const auto& [key, bar] : bars) {
        output.boss_bar(bar.id, bar.content, {});
    }
    if (action.owner) {
        output.action_bar("");
    }
    if (title.owner) {
        output.clear_title();
        output.title_time(timing);
    }
    MinecraftInterface fresh;
    fresh.menu = std::move(menu);
    fresh.next_visual = next_visual;
    fresh.uuid_prefix = std::move(uuid_prefix);
    fresh.server_entities = std::move(server_entities);
    fresh.server_uuids = std::move(server_uuids);
    *this = std::move(fresh);
    return std::move(output.packets);
}

std::vector<MinecraftPacket> MinecraftInterface::observe(std::int32_t protocol, string_view name, std::span<const byte> payload, Clock::time_point now) {
    InterfacePackets before(protocol);
    menu.observe(before, protocol, name, payload);
    if (protocol >= 762) {
        observe_visuals(before, name, payload);
    }
    PacketReader reader(payload);
    const auto remember = [&](auto& ids, const string& id, bool remove) {
        if (remove) {
            ids.erase(id);
        } else if (ids.size() < 1024 || ids.contains(id)) {
            ids.insert(id);
        } else {
            identifiers_full = true;
        }
    };

    if (name == "login" || name == "respawn") {
        restore(before, 0, {});
        weather = Weather{};
        time.reset();
    } else if (name == "scoreboard_objective") {
        const auto id = reader.read_string(32767);
        if (protocol < InterfacePackets::titles && !reader.read_string(128)) {
            return {};
        }
        const auto mode = reader.read_varint();
        if (id && mode) {
            if (sidebar.owner && sidebar.id == *id) {
                if (*mode == 0) {
                    before.sidebar(sidebar.id, sidebar.content, {});
                }
                sidebar = {};
            }
            if (id->size() == 16 && id->find_first_not_of("0123456789abcdef") == string::npos) {
                remember(objectives, *id, *mode == 1);
            }
            if (*mode == 1 && server_sidebar == *id) {
                server_sidebar.clear();
            }
        }
    } else if (name == "scoreboard_display_objective" && reader.read_varint().value_or(-1) == 1) {
        server_sidebar = reader.read_string(32767).value_or("");
        if (sidebar.owner) {
            before.sidebar(sidebar.id, sidebar.content, {});
            sidebar = {};
        }
    } else if (name == "boss_bar" && payload.size() >= 17) {
        const string id(reinterpret_cast<const char*>(payload.data()), 16);
        const auto mode = payload[16];
        if (mode == byte{0} || mode == byte{1}) {
            remember(boss_ids, id, mode == byte{1});
            std::erase_if(bars, [&](const auto& entry) {
                if (entry.second.id != id) {
                    return false;
                }
                if (mode == byte{0}) {
                    before.boss_bar(id, entry.second.content, {});
                }
                return true;
            });
        }
    } else {
        const auto mode = name == "title" ? reader.read_varint().value_or(-1) : -1;
        const int time_mode = protocol < InterfacePackets::title_overlay ? 2 : 3;
        const bool legacy_overlay = name == "chat" && protocol >= InterfacePackets::titles && reader.read_string(131068) && reader.read_varint().value_or(-1) == 2;
        const bool system_overlay = name == "system_chat" && !payload.empty() && payload.back() == (protocol == 759 ? byte{2} : byte{1});
        if (name == "action_bar" || (mode == 2 && protocol >= InterfacePackets::title_overlay) || legacy_overlay || system_overlay) {
            action = {0, {}, {}, now + 3s};
        } else if (name == "clear_titles" || mode == time_mode + 1 || mode == time_mode + 2) {
            const bool reset = mode == time_mode + 2 || (name == "clear_titles" && reader.read_boolean().value_or(false));
            if (reset) {
                timing = {10, 70, 20};
            } else if (title.owner) {
                before.title_time(timing);
            }
            title = {};
        } else if (name == "set_title_time" || mode == time_mode) {
            if (title.owner) {
                before.clear_title();
                before.title_time(timing);
                title = {};
            }
            for (auto& ticks : timing) {
                const auto field = reader.read_span(4);
                if (field) {
                    const auto value = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(fixed_bits(*field)));
                    if (value >= 0) {
                        ticks = value;
                    }
                }
            }
            if (title.expires > now) {
                title.expires = now + duration(timing);
            }
        } else if (name == "set_title_text" || name == "set_title_subtitle" || mode == 0 || mode == 1) {
            if (title.owner) {
                before.clear_title();
                before.title_time(timing);
            }
            title = {0, {}, {}, now + duration(timing)};
        }
    }

    return std::move(before.packets);
}

}
