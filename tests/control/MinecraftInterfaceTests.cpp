#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "codec/PacketReader.hpp"
#include "control/MinecraftInterface.hpp"
#include "control/ProgramRunner.hpp"
#include "protocol/InterfacePackets.hpp"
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
    std::size_t releases = 0;
    for (const auto& definition : supported_protocols()) {
        const auto protocol = definition.version;
        releases += definition.minecraft_releases.size();
        const PacketContext context{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        MinecraftInterface client;
        const auto apply = [&](string operation, json settings = json::object()) {
            auto result = client.apply(protocol, {1, operation, settings, permission}, now);
            require(result.has_value(), result ? "" : result.error());
            for (const auto& packet : result->packets) {
                const auto decoded = decode_packet_structure(packet, context);
                const auto name = get_play_packet_name(packet.identifier, context).value_or("unknown");
                require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == packet.payload.size(),
                    std::to_string(protocol) + " " + string(name) + " " + decoded.message);
            }
            return std::move(*result);
        };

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
}

}

int main() {
    return m1tmc::test::run([] {
        wire_examples();
        inventory();
        ownership();
        short_lived_messages();
        execution();
        return 0;
    });
}
