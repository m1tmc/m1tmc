// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "codec/PacketReader.hpp"
#include "control/MinecraftInterface.hpp"
#include "control/PacketInjection.hpp"
#include "control/ProgramRunner.hpp"
#include "control/ProgramEvents.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/InterfacePackets.hpp"
#include "protocol/data/EffectChoices.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <iostream>

namespace {

using namespace m1tmc;
using test::require;
using nlohmann::json;
using std::byte;
using std::string;
using std::vector;
using namespace std::chrono_literals;

const json sidebar{
    {"title", {{"text", "Stats"}, {"bold", true}}},
    {"lines", json::array({json{{"text", "HP"}, {"value", 8}, {"color", "red"}}, "HP"})}
};
const json bar{{"id", "course"}, {"text", "Race"}, {"progress", 0.5}, {"color", "blue"}, {"style", "notched_10"}};
const auto permission = std::make_shared<std::atomic<bool>>(true);
const auto now = MinecraftInterface::Clock::now();

void menus() {
    const json item{{"slot", 4}, {"item", "compass"}, {"count", 2}, {"name", {{"text", "Camp"}, {"color", "gold"}}}, {"description", {"Near the lake", "Click to mark"}}, {"action", "home"}};
    const json settings{{"id", "map"}, {"title", "Destinations"}, {"rows", 2}, {"items", {item}}};
    auto invalid = settings;
    invalid["items"].push_back(item);
    require(!validate_minecraft_options("open_menu", invalid), "Reject two items in the same slot.");
    invalid["items"][1]["page"] = 2;
    require(validate_minecraft_options("open_menu", invalid).has_value(), "Allow the same slot on a second page.");
    invalid["items"][1]["slot"] = 18;
    require(!validate_minecraft_options("open_menu", invalid), "Reject slots outside the top inventory.");

    for (const auto& version : supported_protocols()) {
        const auto protocol = version.version;
        const auto prefix = std::to_string(protocol) + " ";
        const PacketContext context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        MinecraftInterface client;
        InterfaceRequest request{1, "open_menu", settings, permission};
        std::vector<MenuClick> received;
        request.menu_click = [&](MenuClick click) { received.push_back(std::move(click)); };
        require(client.apply(protocol, request, now)->packets.empty(), "Wait for the real inventory.");

        const auto slots = protocol >= 107 ? 46 : 45;
        vector<byte> inventory{byte{0}, byte{0}, byte(slots)};
        inventory.resize(3 + slots * (protocol < 404 ? 2 : 1), protocol < 404 ? byte{255} : byte{0});
        if (protocol >= 756) {
            inventory.push_back(byte{0});
        }
        client.observe(protocol, "window_items", inventory, now);
        const auto opened = client.apply(protocol, request, now);
        require(opened && opened->packets.size() >= 2, prefix + (opened ? opened->notice : opened.error()));
        for (const auto& packet : opened->packets) {
            const auto decoded = decode_packet_structure(packet, context, {8192});
            require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == packet.payload.size(),
                prefix + string(*get_play_packet_name(packet.identifier, context)) + " " + decoded.message);
            require(encode_injected_packet(packet, context, {}).has_value(), prefix + "Admit menu packets.");
        }
        const char* click = protocol >= 768 ? "c0843d01000400000000" :
            protocol >= 756 ? "6501000400000000" :
            protocol == 755 ? "65000400000000" :
            protocol >= 404 ? "6500040000010000" : "65000400000100ffff";
        InterfacePackets reply(protocol);
        const auto input = *decode_hex(click, 16);
        require(client.menu.receive(reply, protocol, "window_click", input), prefix + "Consume the local click.");
        require(received.size() == 1 && received.front().value.at("action") == "home", prefix + "Deliver the selected item action.");
        require(reply.packets.front().payload == opened->packets[1].payload, prefix + "Restore the client prediction.");
        const auto changed = client.apply(protocol, {1, "update_menu", {{"id", "map"}, {"page", 2}}, permission}, now);
        require(changed && !changed->packets.empty(), prefix + "Display another page.");
        require(client.menu.receive(reply, protocol, "window_click", input) && received.size() == 1, prefix + "Retire the old page.");
        const auto other = client.apply(protocol, {2, "close_menu", {{"id", "map"}}, permission}, now);
        require(other && other->packets.empty(), "A second owner cannot close this menu.");
        const auto closed = client.apply(protocol, {1, {}, {}, {}}, now);
        require(closed && closed->packets.size() >= 2 && closed->packets[1].payload == inventory, prefix + "Restore the exact player inventory.");
    }
}

void menu_ownership() {
    const json item{{"slot", 1}, {"item", "apple"}, {"action", "eat"}, {"value", "snack"}};
    const json settings{{"id", "food"}, {"rows", 1}, {"title", "Food"}, {"items", {item}}};
    InterfaceRequest request{1, "open_menu", settings, permission};
    std::vector<MenuClick> received;
    request.menu_click = [&](MenuClick click) { received.push_back(std::move(click)); };
    vector<byte> inventory{byte{0}, byte{4}, byte{46}};
    inventory.resize(50);
    MinecraftInterface client;
    MinecraftInterface other;
    client.observe(772, "window_items", inventory, now);
    const auto held = *decode_hex("03010000", 4);
    client.observe(772, "set_cursor_item", held, now);
    require(client.apply(772, request, now)->packets.empty(), "Never replace an occupied cursor.");
    client.observe(772, "set_cursor_item", *decode_hex("00", 1), now);
    const auto opened = client.apply(772, request, now);
    require(opened && opened->packets.size() == 2 && !opened->opened_menu.expired(), "Open only after a clear cursor.");
    require(client.apply(772, {2, "open_menu", settings, permission}, now)->packets.empty(), "A second workflow cannot take the menu.");
    const auto click = *decode_hex("c0843d01000101000000", 10);
    InterfacePackets response(772);
    require(!other.menu.receive(response, 772, "window_click", click), "A second client has its own window IDs.");
    require(client.menu.receive(response, 772, "window_click", click) && response.packets.size() == 2, "Repair the inventory and offhand.");
    require(received.size() == 1 && received.front().value.at("action") == "eat" && received.front().value.at("button") == "right", "Identify the actual action and button.");
    require(received.front().value.at("value") == "snack", "Use the click value from the displayed item.");
    require(!received.front().revision.expired(), "Keep a click valid for the displayed revision.");
    const auto changed = client.apply(772, {1, "update_menu", {{"id", "food"}, {"page", 2}}, permission}, now);
    require(changed && changed->packets.size() == 1 && received.front().revision.expired(), "Invalidate queued clicks when changing pages.");
    require(!opened->opened_menu.expired(), "Changing pages keeps the same timer.");
    require(client.menu.receive(response, 772, "window_click", click) && received.size() == 1, "Consume old page input before event dispatch.");
    client.observe(772, "set_player_inventory", *decode_hex("0003010000", 5), now);
    const auto restored = client.observe(772, "set_cursor_item", held, now);
    inventory.erase(inventory.begin() + 39);
    inventory.insert(inventory.begin() + 39, held.begin(), held.end());
    require(restored.size() == 2 && restored.back().payload == inventory, "Retain the latest hotbar changes before delivering a server cursor.");
    require(opened->opened_menu.expired(), "Relinquish the menu timer when the server takes over.");
    require(client.menu.receive(response, 772, "close_window", *decode_hex("c0843d", 3)), "Absorb a late close after server takeover.");
    client.observe(772, "open_window", *decode_hex("0400", 2), now);
    client.observe(772, "window_items", inventory, now);
    require(client.apply(772, request, now)->packets.empty(), "A server container always has priority.");
}

void menu_timers() {
    const auto script = parse_program(R"(every 1s menu "echo" as beat
    show beat.tick
end)");
    require(script && program_requires_session(*script), "A menu timer needs a session.");
    require(!parse_program("every 1s menu \"bad id\"\nshow 1\nend"), "Check timer menu IDs.");
    require(!validate_minecraft_options("open_menu", json::parse(R"({"id":"echo","rows":1,"title":"Test","items":[{"slot":1,"item":"apple","value":"key"}]})")),
        "A click value needs an action.");

    ProgramEvents events(*script);
    auto other = std::make_shared<const string>("other");
    events.menu_opened(other);
    events.poll(ProgramEvents::Clock::now() + 1500ms);
    require(!events.pending(), "Ignore unrelated menus.");

    auto first = std::make_shared<const string>("echo");
    events.menu_opened(first);
    events.poll(ProgramEvents::Clock::now() + 1500ms);
    require(events.pending(), "Queue a beat for the first opening.");
    first.reset();
    auto second = std::make_shared<const string>("echo");
    events.menu_opened(second);
    require(!events.next() && events.stats.front().dropped == 1, "Never deliver an old beat to a reopened menu.");
    events.poll(ProgramEvents::Clock::now() + 1500ms);
    const auto beat = events.next();
    require(beat && beat->tick == 1, "Start a new phrase at tick one.");
}

void world_visuals() {
    for (const auto name : minecraft_operations) {
        if (world_visual_operation(name)) {
            const auto settings = world_visual_defaults(name);
            require(validate_minecraft_options(name, settings).has_value(), name);
        }
    }
    const auto region = world_visual_parts("region", {{"id", "one"}, {"minimum", {0, 0, 0}}, {"maximum", {0, 0, 0}}});
    require(region && region->size() == 12 && region->front().position == EffectPosition{0.5, 0, 0}, "A single block has twelve edges around its volume.");
    require(!validate_minecraft_options("path", {{"id", "line"}, {"points", {{0, 0, 0}, {513, 0, 0}}}}), "Reject oversized lines.");
    require(!validate_minecraft_options("ghost", {{"id", "pb"}, {"frames", {{0, 1, 2, 3}, {0, 3, 5, 7}}}}), "Reject ambiguous frame times.");
    const auto frames = record_movement(json::array({{0, 1, 2, 3}}), 200, {3, 6, 9});
    require(movement_at(frames, 50) == EffectPosition{1.5, 3, 4.5} && movement_at(frames, 250, true) == movement_at(frames, 50), "Interpolate by time and wrap explicitly.");
    require(movement_at(frames, 250) == EffectPosition{3, 6, 9}, "Hold the final position after playback.");

    json stride{{"id", "runner"}, {"frames", {{0, 0, 0, 0}, {1000, 0, 0, 5}, {1500, 0, 0, 5}}}, {"time_ms", 200}};
    const auto pose = world_visual_parts("ghost", stride);
    require(pose && pose->size() == 6 && pose->front().glow, "The runner starts with a visible outline.");
    require(pose->at(2).rotation[0] > 0 && pose->at(3).rotation[0] < 0 && pose->at(4).rotation[0] < 0 && pose->at(5).rotation[0] > 0,
        "Swing opposite arms and legs together.");
    stride["time_ms"] = 1250;
    const auto idle = world_visual_parts("ghost", stride);
    require(idle && idle->at(2).rotation[0] == 0 && idle->at(3).position[2] == 5, "Settle the limbs during a measured stop.");
    stride["frames"] = {{0, 0, 0, 0}, {1000, 5, 0, 0}};
    const auto finish = world_visual_parts("ghost", stride);
    require(finish && finish->front().rotation[1] > 0.7 && finish->front().position[0] == 5, "Face the final direction after playback ends.");

    MinecraftInterface client;
    const auto options = world_visual_defaults("ghost");
    const auto first = client.apply(772, {1, "ghost", options, permission}, now);
    require(first && first->packets.size() == 12, "One complete six part ghost.");
    require(client.apply(772, {1, "ghost", options, permission}, now)->packets.empty(), "An unchanged frame is silent.");
    auto unlit = options;
    unlit["glow"] = false;
    const auto faded = client.apply(772, {1, "ghost", unlit, permission}, now);
    require(faded && faded->packets.size() == 6, "Change the outline in place without moving or spawning.");
    const auto& flags = first->packets[1].payload;
    const auto& cleared = faded->packets[0].payload;
    require(flags.size() > 8 && flags[5] == byte{} && flags[6] == byte{} && flags[7] == byte{0x40} && flags[8] == byte{22},
        "Enable glowing and specify the display outline color after the five byte ID.");
    require(cleared.size() > 13 && cleared[5] == byte{} && cleared[7] == byte{} && cleared[8] == byte{8} && cleared[11] == byte{9} && cleared[13] == byte{2},
        "Clear the glowing bit and interpolate changed poses over two ticks.");

    const auto other = client.apply(772, {2, "ghost", options, permission}, now);
    require(other && other->packets.size() == 12, "A second owner can use the same name.");
    const auto& spawn = first->packets.front().payload;
    require(client.local_interaction("attack", spawn) && client.local_interaction("spectate", std::span(spawn).subspan(5, 16)), "Suppress ID and UUID targeting.");
    const auto collision = client.observe(772, "spawn_entity", spawn, now);
    require(collision.size() == 1 && collision.front().payload.front() == byte{6}, "Retire the whole conflicting visual before a genuine spawn.");
    require(!client.local_interaction("attack", spawn) && client.apply(772, {1, {}, {}, {}}, now)->packets.empty(), "Never block or destroy a replacement server entity.");
    require(client.observe(772, "respawn", {}, now).size() == 1 && client.reset(772).empty(), "Retire the remaining owner once on world change.");
    require(!client.local_interaction("attack", spawn), "Changing protocol state must preserve the server claim.");

    MinecraftInterface reserved;
    reserved.observe(772, "spawn_entity", spawn, now);
    const auto allocated = reserved.apply(772, {1, "virtual_entity", {{"id", "probe"}}, permission}, now);
    require(allocated && allocated->packets.size() == 2 && allocated->packets[0].payload.front() == byte{0xfd}, "Skip the server's negative entity ID.");
    auto takeover = allocated->packets[0].payload;
    takeover.erase(takeover.begin(), takeover.begin() + 4);
    takeover.front() = byte{42};
    require(reserved.observe(772, "spawn_entity", takeover, now).size() == 1, "Retire a matching UUID even when the server chooses a different ID.");
    require(!reserved.local_interaction("spectate", std::span(takeover).subspan(1, 16)), "The server owns the genuine spectate target.");
    require(reserved.local_interaction("pick_item_from_entity", allocated->packets[0].payload), "Reject delayed interaction with the retired local ID.");

    MinecraftInterface busy;
    for (int i = 0; i < 128; ++i) {
        const auto created = busy.apply(772, {1, "virtual_entity", {{"id", std::to_string(i)}}, permission}, now);
        require(created && created->packets.size() == 2, "Allow the bounded client capacity.");
    }
    const auto extra = busy.apply(772, {2, "marker", {{"id", "extra"}}, permission}, now);
    require(extra && extra->packets.empty() && extra->notice.contains("128"), "Enforce capacity across owners.");
    const InterfaceRequest move{1, "virtual_entity", {{"id", "0"}, {"position", {5, 6, 7}}}, permission};
    const auto limited = busy.apply(772, move, now);
    require(limited && limited->packets.empty() && limited->notice.contains("256"), "Do not advance the cached position when rate limited.");
    require(busy.apply(772, move, now + 1s)->packets.size() == 1, "Retry only the outstanding movement.");
    require(busy.apply(772, {1, {}, {}, {}}, now + 1s)->packets.size() == 1, "One release removes all 128 parts.");
}

void wire_examples() {
    const json options{
        {"title", "T"},
        {"lines", json::array({json{{"text", "L"}, {"value", 42}}, "L"})}
    };
    InterfacePackets old(4);
    old.sidebar("a", {}, options);
    require(old.packets[0].payload == *decode_hex("0161015400", 5), "1.7 places mode after the display name.");
    require(old.packets[1].payload == *decode_hex("074c203432c2a7300001610000000f", 15), "1.7 writes a unique legacy entry and a fixed-width score.");
    InterfacePackets numeric(47);
    numeric.sidebar("a", {}, options);
    require(numeric.packets[0].payload == *decode_hex("016100015407696e7465676572", 13), "1.8 places mode first and includes the render type.");

    InterfacePackets modern(765);
    modern.sidebar("a", {}, options);
    require(modern.packets[1].payload == *decode_hex("03615f3001610f010a0800047465787400014c0001020a080004746578740002343200", 35), "1.20.3 uses a separate label, fixed value and independent sort score.");
    require(modern.packets[2].payload == *decode_hex("03615f3101610e010a0800047465787400014c000100", 22), "A missing value selects the blank number format.");
    modern.action_bar({{"text", "A"}, {"color", "red"}, {"bold", true}});
    require(modern.packets.back().payload == *decode_hex("0a010004626f6c6401080005636f6c6f7200037265640800047465787400014100", 33), "Encode bold as an NBT byte and color as a string.");

    auto long_line = options;
    long_line["lines"][0] = {{"text", "Binary"}, {"color", "gray"}, {"value", {{"text", "01000001"}, {"color", "aqua"}}}};
    InterfacePackets short_names(5);
    short_names.sidebar("a", {}, long_line);
    PacketReader first(short_names.packets[1].payload);
    require(short_names.shortened && first.read_string(32) == "Binar 01000001\xc2\xa7""0", "Preserve the complete value when a formatted 1.7 line is too long.");
    long_line["lines"][0] = "1234567890123\xf0\x9f\x8e\xae";
    InterfacePackets unicode(5);
    unicode.sidebar("a", {}, long_line);
    PacketReader second(unicode.packets[1].payload);
    require(unicode.shortened && second.read_string(32) == "1234567890123\xc2\xa7""0", "Never split a supplementary Unicode character at the entry limit.");
}

void inventory() {
    const auto mapping = builtin_block_states();
    require(mapping != nullptr, "Load the full release tables for independent display palette checks.");
    std::size_t releases = 0;
    for (const auto& definition : supported_protocols()) {
        const auto protocol = definition.version;
        releases += definition.minecraft_releases.size();
        const PacketContext context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        MinecraftInterface client;
        auto instant = now;
        const auto apply = [&](string operation, json settings = json::object()) {
            auto result = client.apply(protocol, {1, operation, settings, permission}, instant);
            require(result.has_value(), result ? "" : result.error());
            for (const auto& packet : result->packets) {
                const auto decoded = decode_packet_structure(packet, context);
                const auto name = get_play_packet_name(packet.identifier, context).value_or("unknown");
                require(encode_injected_packet(packet, context, {}).has_value(), "Packet must pass live injection checks.");
                if (name == "custom_payload") {
                    PacketReader reader(packet.payload);
                    require(reader.read_string(20) == "MC|StopSound" && reader.read_string(16) == "player" &&
                        reader.read_string(128) == "minecraft:block.note.harp" && !reader.has_remaining_data(), "Check both legacy stop filters inside the opaque channel.");
                    continue;
                }
                require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == packet.payload.size(),
                    std::to_string(protocol) + " " + string(name) + " " + decoded.message);
            }
            return std::move(*result);
        };

        const auto sign = apply("waypoint", {{"id", "finish"}, {"text", "Finish"}, {"position", {-1, 64, 2}}});
        if (protocol >= 762) {
            const auto palette = std::ranges::find(display_block_states, protocol, &DisplayBlockStates::protocol);
            require(palette != std::end(display_block_states), "Each supported display version has a palette.");
            for (const auto& release : definition.minecraft_releases) {
                for (std::size_t i = 0; i < std::size(visual_blocks); ++i) {
                    const auto* state = mapping->find(protocol, palette->ids[i], release);
                    require(state && state->name == "minecraft:" + string(visual_blocks[i]) &&
                        std::ranges::all_of(state->properties, [](const auto& property) { return property.second == "false"; }),
                        string(release) + " display block " + string(visual_blocks[i]));
                }
            }
            auto recording = world_visual_defaults("ghost");
            const auto runner = apply("ghost", recording);
            const auto& pose = runner.packets.at(1).payload;
            require(pose.at(8) == static_cast<byte>(protocol >= 764 ? 22 : 21), "Account for teleport duration in the glow color index.");
            recording["time_ms"] = 400;
            const auto moving = apply("ghost", recording);
            require(moving.packets.size() > 6, "Send both movement and changed limb rotations.");
            apply("remove_visual", {{"id", "ghost"}});
            require(sign.packets.size() == 6, "Spawn two block displays and one text display with metadata.");
            const auto update = apply("waypoint", {{"id", "finish"}, {"text", "Start"}, {"position", {1, 64, 2}}});
            require(update.packets.size() == 4, "Move three parts and update one label.");
            require(apply("remove_visual", {{"id", "finish"}}).packets.size() == 1, "Release all parts together.");
        } else {
            require(sign.packets.empty() && sign.notice.contains("1.19.4"), "Older clients receive no display entities.");
        }

        const json sound{{"sound", "block.note_block.harp"}, {"relative", false}, {"x", -1.5}, {"pitch", 1.0}};
        const auto played = apply("play_sound", sound);
        require(played.packets.size() == 1, "Named sound or inline sound holder on every release.");
        if (protocol <= 47) {
            require(played.packets[0].payload == *decode_hex("096e6f74652e68617270fffffff400000000000000003f8000003f", 27), "Legacy harp, signed eighth blocks and byte pitch.");
        }
        const auto stopped = apply("stop_sound", {{"sound", "block.note_block.harp"}});
        require(stopped.packets.size() == (protocol >= 110 ? 1 : 0), "Targeted sound stop availability.");
        if (protocol >= 110) {
            const auto name = get_play_packet_name(stopped.packets.front().identifier, context);
            require(name == (protocol < 393 ? "custom_payload" : "stop_sound"), "Use the correct stop channel.");
        }
        for (const auto particle : {"flame", "dust", "note", "heart", "firework"}) {
            auto batch = apply("particles", {{"relative", false}, {"particle", particle}, {"count", 12}, {"color", "#0080ff"}, {"size", 2}});
            require(batch.packets.size() == 1, "One batch per particle request.");
            if (protocol == 777 && string(particle) == "dust") {
                const auto& bytes = batch.packets.front().payload;
                require(bytes.size() == 61 && vector<byte>(bytes.begin(), bytes.begin() + 9) == *decode_hex("15000080ff40000000", 9) &&
                    bytes[59] == byte{12} && bytes[60] == byte{0}, "26.3 dust precedes coordinates, three speeds and variable count.");
            }
        }
        const auto blend = apply("particles", {
            {"relative", false},
            {"particle", "dust_color_transition"},
            {"color", "#ff0000"},
            {"end_color", "#0000ff"},
            {"size", 2}
        });
        require(blend.packets.size() == 1 && blend.notice.empty() == (protocol >= 755), "Fall back to dust before Minecraft 1.17.");
        const auto& colors = blend.packets.front().payload;
        if (protocol >= 755 && protocol < 768) {
            require(colors.size() >= 28 && vector<byte>(colors.end() - 28, colors.end()) == *decode_hex("3f80000000000000000000004000000000000000000000003f800000", 28),
                "Place scale between the two float colors.");
        } else if (protocol >= 768) {
            require(colors.size() >= 13, "Include both dust colors and scale.");
            const auto start = protocol >= 777 ? colors.begin() + 1 : colors.end() - 12;
            require(vector<byte>(start, start + 12) == *decode_hex("00ff0000000000ff40000000", 12), "Place scale after both packed colors.");
        }
        for (const auto& particle : minecraft_particles) {
            instant += 1s;
            const auto batch = apply("particles", {{"relative", false}, {"particle", particle.name}, {"count", 0}, {"velocity", 1}});
            require(batch.packets.size() == 1 || !batch.notice.empty(), "Explain unavailable particles.");
        }
        for (const auto& sound : minecraft_sounds) {
            instant += 1s;
            const auto result = apply("play_sound", {{"relative", false}, {"sound", sound.name}});
            require(result.packets.size() == (protocol >= sound.first ? 1 : 0), "Check the sound catalog against each release.");
        }
        client.observe(protocol, "login", {}, now);
        require(apply("set_weather", {{"weather", "rain"}}).packets.size() == 3, "Rain sends the toggle and both levels.");
        require(apply("restore_weather").packets.size() == 3, "Restore observed weather.");
        vector<byte> sample(protocol < 768 ? 16 : 17);
        if (protocol >= 775) {
            client.observe_clocks(*decode_hex("156d696e6563726166743a776f726c645f636c6f636b0203613a6200136d696e6563726166743a6f766572776f726c6400", 64));
            sample = *decode_hex("000000000000003c020001000000003f8000000102000000003f800000", 40);
        }
        client.atmosphere(protocol, "update_time", sample);
        const auto paused = apply("set_time", {{"ticks", 6000}});
        require(paused.packets.size() == 1, "Pause the observed clock on " + std::to_string(protocol) + " " + paused.notice);
        if (protocol >= 775) {
            require(paused.packets.front().payload == *decode_hex("000000000000003c0101f02e0000000000000000", 40), "Pause only the registered Overworld clock.");
            const auto update = client.atmosphere(protocol, "update_time", sample);
            require(update && update->payload == *decode_hex("000000000000003c020001000000003f80000001f02e0000000000000000", 40),
                "Preserve other clock entries in an incoming update.");
            const auto other = *decode_hex("000000000000004e010009000000003f800000", 40);
            require(!client.atmosphere(protocol, "update_time", other), "Let another clock advance independently.");
            require(apply("restore_time").packets.at(0).payload == *decode_hex("000000000000004e010102000000003f800000", 40),
                "Restore only the Overworld at the most recently observed age.");
        } else {
            require(apply("restore_time").packets.at(0).payload == sample, "Restore the server clock sample.");
        }

        const auto board = apply("sidebar", sidebar);
        require(board.packets.size() == 4 && board.packets[3].payload.front() == byte{1}, "Create two lines in the sidebar slot.");
        require(apply("sidebar", sidebar).packets.empty(), "Unchanged sidebar updates must be silent.");
        auto changed = sidebar;
        changed["lines"][0]["value"] = 10;
        const auto delta = apply("sidebar", changed);
        require(delta.packets.size() == (protocol < 47 ? 5 : protocol < 765 ? 2 : 1), "Use scoped score changes or rebuild a 1.7 objective without removing global scores.");
        changed["lines"].erase(1);
        require(apply("sidebar", changed).packets.size() == (protocol < 47 ? 4 : 1), "Remove only the obsolete score.");
        changed["title"] = "New";
        require(apply("sidebar", changed).packets.size() == 1, "Only the heading changed.");
        require(apply("remove_sidebar").packets.size() == 1, "Remove the owned objective.");

        const auto boss = apply("boss_bar", bar);
        if (protocol >= 107) {
            require(boss.packets.size() == 1 && boss.packets[0].payload.at(16) == byte{0}, "Add one boss bar.");
            auto changed_bar = bar;
            changed_bar["progress"] = 0.25;
            const auto update = apply("boss_bar", changed_bar);
            const auto& payload = update.packets.at(0).payload;
            require(update.packets.size() == 1 && vector<byte>(payload.begin() + 16, payload.end()) == *decode_hex("023e800000", 5), "Use a big endian float progress update.");
            changed_bar["text"] = "Next";
            changed_bar["style"] = "solid";
            const auto style = apply("boss_bar", changed_bar);
            require(style.packets.size() == 2 && style.packets[0].payload.at(16) == byte{3} && style.packets[1].payload.at(16) == byte{4}, "Update the name and style independently.");
            require(apply("remove_boss_bar", {{"id", "course"}}).packets.at(0).payload.at(16) == byte{1}, "Remove the same bar.");
        } else {
            require(boss.packets.empty() && !boss.notice.empty(), "No fake entities on old protocols.");
        }

        const auto overlay = apply("action_bar", {{"text", "Go"}});
        const auto title = apply("title", {{"text", "Race"}, {"subtitle", "Start"}, {"fade_in", 2}, {"stay", 40}, {"fade_out", 3}});
        if (protocol < 47) {
            require(overlay.packets.empty() && title.packets.empty() && !overlay.notice.empty() && !title.notice.empty(), "Unsupported messages must be diagnosed.");
            continue;
        }
        const auto& message = overlay.packets.at(0);
        const auto action = protocol < 315 ? "chat" : protocol < 755 ? "title" : "action_bar";
        require(get_play_packet_name(message.identifier, context) == action, "Select chat position 2, combined title or separate overlay.");
        if (protocol < 315) {
            require(message.payload.back() == byte{2}, "Do not send a chat message to the chat window.");
        } else if (protocol < 755) {
            require(message.payload.front() == byte{2}, "Combined title overlay mode must be 2.");
        } else if (protocol >= 765) {
            require(message.payload == *decode_hex("0a080004746578740002476f00", 13), "Encode an anonymous compound with a text field.");
        }
        require(title.packets.size() == 3, "Send timing and subtitle before the title.");
        const auto& ticks = title.packets[0].payload;
        require(vector<byte>(ticks.end() - 12, ticks.end()) == *decode_hex("000000020000002800000003", 12), "Use three fixed-width tick counts.");
        if (protocol < 755) {
            require(ticks.front() == (protocol < 315 ? byte{2} : byte{3}), "Timing selector must follow the action bar transition.");
        }
        require(apply("clear_title").packets.size() == 2 && apply("clear_action_bar").packets.size() == 1, "Restore default title times and blank the overlay.");
    }
    std::cout << releases << " releases and " << supported_protocols().size() << " protocols\n";
}

void ownership() {
    MinecraftInterface client;
    const auto apply = [&](int owner, string operation, json settings = json::object()) {
        return client.apply(777, {static_cast<unsigned>(owner), operation, settings, permission}, now).value().packets;
    };
    const auto created = apply(1, "sidebar", sidebar);
    require(apply(2, "sidebar", sidebar).empty() && apply(2, "remove_sidebar").empty(), "A competing program cannot steal or clear the sidebar.");
    const auto collision = client.observe(777, "scoreboard_objective", created[0].payload, now);
    require(collision.size() == 1 && collision[0].payload.at(17) == byte{1}, "Retire a colliding local objective before forwarding the server create.");
    client.observe(777, "scoreboard_display_objective", created[3].payload, now);
    require(apply(1, "").empty() && apply(2, "sidebar", sidebar).empty(), "Server display wins and survives owner retirement.");
    client.observe(777, "scoreboard_display_objective", vector<byte>{byte{1}, byte{}}, now);
    require(apply(2, "sidebar", sidebar).at(0).payload != created[0].payload, "Never reuse a reserved objective.");

    const auto first = apply(1, "boss_bar", bar);
    const auto second = apply(2, "boss_bar", bar);
    require(first[0].payload != second[0].payload && apply(1, "boss_bar", bar).empty(), "Equal logical bar IDs must be isolated and deduplicated.");
    require(client.observe(777, "boss_bar", first[0].payload, now).size() == 1 && apply(1, "").empty(), "A new server owner must survive cleanup.");
    const auto cleanup = apply(2, "");
    require(cleanup.size() == 2 && std::equal(second[0].payload.begin(), second[0].payload.begin() + 16, cleanup[1].payload.begin()), "Clean up only the second objective and UUID.");

    const auto title = apply(1, "title", {{"text", "Local"}});
    require(apply(2, "clear_title").empty(), "A foreign title must survive a clear.");
    require(client.observe(777, "set_title_text", title.back().payload, now).size() == 2, "Restore the server timing before forwarding a title.");
    require(apply(1, "").empty() && apply(2, "title", {{"text", "Local"}}).empty(), "A current server title must not be overwritten.");
    const auto overlay = apply(3, "action_bar", {{"text", "Local"}});
    client.observe(777, "action_bar", overlay[0].payload, now);
    require(apply(3, "").empty(), "No stale overlay clear after a server takeover.");
    const auto server_time = *decode_hex("00000005000000c800000005", 12);
    client.observe(777, "set_title_time", server_time, now + 1s);
    const InterfaceRequest local{4, "title", {{"text", "Again"}}, permission};
    require(client.apply(777, local, now + 6s)->packets.empty(), "Respect an extended server title.");
    require(client.apply(777, local, now + 12s)->packets.size() == 3, "Reuse an expired title slot.");
    const auto retired = client.reset(777);
    require(retired.size() == 2 && retired[1].payload == server_time, "Restore the last observed server timing on a phase change.");
    require(client.reset(777).empty(), "Retirement must be idempotent.");
}

void short_lived_messages() {
    boost::asio::io_context context;
    SessionSnapshot session{1, ProtocolState::Play, 765, true, true};
    session.identity = "original";
    MinecraftInterface client;
    const auto server_time = *decode_hex("000000030000002000000007", 12);
    client.observe(765, "set_title_time", server_time, now);
    vector<string> packets;
    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional(session); }, {}, {}, {}, {},
        [&](const SessionSnapshot&, const InterfaceRequest& request) -> std::expected<InterfaceReceipt, string> {
            const auto update = client.apply(765, request, now);
            if (!update) {
                return std::unexpected(update.error());
            }
            for (const auto& packet : update->packets) {
                packets.emplace_back(get_play_packet_name(packet.identifier, {765, ProtocolState::Play, PacketDirection::ServerToClient}).value());
            }
            return InterfaceReceipt{};
        });

    runner.run(1, 765, R"(protocol any
minecraft boss_bar {id: "bar", text: "Race", progress: 1}
minecraft title {text: "Finished", subtitle: "Record", fade_in: 5, stay: 25, fade_out: 10}
minecraft action_bar {text: "Go"}
)");
    context.run();
    require(runner.phase() == ProgramPhase::Completed, "A short display must not keep the program running.");
    const vector<string> expected{"boss_bar", "set_title_time", "set_title_subtitle", "set_title_text", "action_bar", "boss_bar"};
    require(packets == expected, "Remove the persistent bar without sending an immediate title clear, timing reset or empty action bar.");

    const auto attempt = [&](string operation, auto delay) {
        return client.apply(765, {900, operation, {{"text", "Next"}}, permission}, now + delay).value();
    };
    require(!attempt("title", 1999ms).notice.empty(), "Keep the title through its fade out.");
    require(attempt("title", 2s).packets.size() == 3, "The title slot must be reusable at expiry.");
    require(!attempt("action_bar", 2999ms).notice.empty(), "Keep the overlay for three seconds.");
    require(attempt("action_bar", 3s).packets.size() == 1, "The overlay slot must be reusable at expiry.");
    const auto takeover = client.observe(765, "set_title_text", {}, now + 3100ms);
    require(takeover.size() == 2 && takeover.back().payload == server_time, "Restore server timing before the next server title.");
    client.observe(765, "action_bar", {}, now + 3100ms);
    require(client.apply(765, {900, {}, {}, {}}, now + 3200ms)->packets.empty(), "Never clear the server's replacements.");
}

void effects() {
    MinecraftInterface client;
    const auto apply = [&](int owner, string operation, json settings = json::object()) {
        return client.apply(772, {static_cast<std::uint64_t>(owner), operation, settings, permission}, now).value();
    };
    require(!parse_program(R"(protocol any
minecraft particles {particle: "heart", count: 257})"), "Reject excessive particles before execution.");
    require(!validate_minecraft_options("play_sound", {{"sound", "block.note_block.harp"}, {"pitch", -1}}), "Reject out of range pitch.");
    require(!validate_minecraft_options("stop_sound", {{"sound", ""}}), "Never stop all sounds.");
    require(!apply(1, "set_time", {{"ticks", 100}}).notice.empty(), "Do not invent missing server time.");
    const auto sample = *decode_hex("0000000000000001000000000000000201", 17);
    client.atmosphere(772, "update_time", sample);
    const auto time = apply(1, "set_time", {{"ticks", 100}});
    require(time.packets.size() == 1 && apply(1, "set_time", {{"ticks", 100}}).packets.empty(), "Suppress duplicate clock changes.");
    require(!apply(2, "set_time", {{"ticks", 300}}).notice.empty() && apply(2, "restore_time").packets.empty(), "Deny competing clock owners.");
    const auto latest = *decode_hex("0000000000000003000000000000000401", 17);
    require(client.atmosphere(772, "update_time", latest)->payload == *decode_hex("0000000000000003000000000000006400", 17), "Advance age and retain the local pause.");
    client.atmosphere(772, "game_state_change", *decode_hex("0100000000", 5));
    require(apply(2, "set_weather", {{"weather", "clear"}}).packets.size() == 3, "Independent weather owner.");
    const auto rain = *decode_hex("073f000000", 5);
    require(client.atmosphere(772, "game_state_change", rain)->payload == *decode_hex("0700000000", 5), "Keep local skies clear as rain increases.");
    require(apply(1, "").packets.at(0).payload == latest, "Restore the latest clock on retirement.");
    const auto reset = client.observe(772, "respawn", {}, now);
    require(reset.size() == 3 && reset[1].payload == rain && apply(2, "").packets.empty(), "Release the latest weather once at a world boundary.");
    require(apply(1, "set_time", {{"ticks", 6000}}).packets.empty(), "Do not reuse the previous world clock.");

    const json sound{{"sound", "block.note_block.harp"}, {"relative", false}};
    apply(1, "play_sound", sound);
    apply(2, "play_sound", sound);
    require(!apply(1, "stop_sound", {{"sound", "block.note_block.harp"}}).notice.empty(), "Protect another program playing the same sound.");
    json batch{{"particle", "heart"}, {"count", 256}, {"relative", false}};
    for (int i = 0; i < 4; ++i) {
        require(apply(1, "particles", batch).packets.size() == 1, "Allow four bounded batches.");
    }
    require(apply(2, "particles", batch).packets.empty(), "Share a rate limit across programs.");
    require(client.apply(772, {1, "particles", batch, permission}, now + 1s)->packets.size() == 1, "Reopen the window after one second.");
    for (int i = 1; i < 64; ++i) {
        require(client.apply(772, {1, "play_sound", sound, permission}, now + 1s)->packets.size() == 1, "Count every sound.");
    }
    require(client.apply(772, {2, "play_sound", sound, permission}, now + 1s)->packets.empty(), "Reject the 65th effect across owners.");
    require(!validate_minecraft_options("particles", {{"particle", "dust_color_transition"}, {"end_color", "blue"}}), "Validate both dust colors.");
}

void execution() {
    require(!parse_program("minecraft boss_bar {id: \"x\", text: \"Goal\", progress: 2}"), "Reject invalid literal progress.");
    require(!parse_program("minecraft title {text: \"Goal\", stay: -1}"), "Reject negative title times.");
    require(!parse_program("minecraft clear_title {}"), "Clear operations take no settings.");
    const string source = R"(protocol any
function measured() -> number
    wait 1
    return 7
end
minecraft sidebar {title: "Test", lines: [{text: "Count", value: measured()}]}
wait 1
)";
    boost::asio::io_context context;
    SessionSnapshot session{1, ProtocolState::Play, 765, true, true};
    session.identity = "original";
    MinecraftInterface client;
    std::size_t packets = 0;
    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional(session); }, {}, {}, {}, {},
        [&](const SessionSnapshot& target, const InterfaceRequest& request) -> std::expected<InterfaceReceipt, string> {
            require(target.identity == "original", "Use the submitted session for cleanup.");
            if (packets == 0 && !request.operation.empty()) {
                require(request.options.at("lines")[0]["value"] == 7, "Resume a waiting operand exactly once.");
            }
            const auto update = client.apply(*session.protocol, request, now);
            if (!update) {
                return std::unexpected(update.error());
            }
            packets += update->packets.size();
            return InterfaceReceipt{};
        });
    runner.run(0, 765, source);
    require(!runner.snapshot().active(), "No local interface execution without a binding.");
    session.encrypted = false;
    runner.run(1, 765, source);
    require(!runner.snapshot().active(), "Offline observation grants no interface access.");
    session.encrypted = true;
    runner.run(1, 765, source, nullptr, {}, {}, {}, ProgramStart::Prepare);
    require(runner.snapshot().preparing && !packets && runner.activate().value(), "Preparation must send nothing.");
    context.run();
    require(packets == 4 && runner.phase() == ProgramPhase::Completed, "One create, score, display and release on normal completion.");
    context.restart();
    runner.run(1, 765, "protocol any\nminecraft sidebar {title: \"A\", lines: [\"B\"]}\nwait 10000");
    context.poll();
    require(packets == 7, "Execute before cancellation.");
    runner.stop();
    runner.stop();
    require(packets == 8, "Cancellation releases the sidebar exactly once.");

    context.restart();
    runner.run(1, 765, R"(protocol any
minecraft sidebar {title: "A", lines: ["B"]}
let too_much = 2
minecraft boss_bar {id: "x", text: "Goal", progress: too_much}
)");
    context.run();
    require(packets == 12 && runner.phase() == ProgramPhase::Failed, "A failed dynamic update must retire the previous display.");

    context.restart();
    runner.run(1, 765, R"(protocol any
minecraft particles {particle: "heart", relative: false}
wait 5
minecraft play_sound {sound: "block.note_block.harp", relative: false}
)");
    context.poll_one();
    require(packets == 13, "Start a pattern in the original world.");
    ++session.world_sequence;
    context.run();
    require(packets == 13 && runner.phase() == ProgramPhase::Completed, "Never continue an old pattern in a new world.");
}

}

int main() {
    return m1tmc::test::run([] {
        menus();
        menu_ownership();
        menu_timers();
        world_visuals();
        wire_examples();
        inventory();
        ownership();
        short_lived_messages();
        effects();
        execution();
        return 0;
    });
}
