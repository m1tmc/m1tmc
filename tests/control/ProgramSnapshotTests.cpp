// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"
#include "CaptureEntityTestSupport.hpp"
#include "TestSupport.hpp"
#include "WorldFixtureSupport.hpp"
#include "control/ProgramRunner.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace {

using boost::asio::io_context;
using m1tmc::ProgramPhase;
using m1tmc::ProgramRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::ReplacementCompletion;
using m1tmc::test::require;
using std::expected;
using std::string;
using std::uint64_t;
using std::chrono::milliseconds;

void check_delivery_and_restart() {
    io_context context;
    uint64_t sequence = 100;
    ProgramRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            require(session == 7, "Script sends must keep their original target session.");

            return ++sequence;
        },
        [](const string&) {
        }, {}, {}, [](uint64_t number) {
            auto session = m1tmc::test::programs::play_session(number);
            session.identity = "current";
            return session;
        });

    require(!runner.snapshot().active() && runner.snapshot().phase == ProgramPhase::Idle, "A new runner must have an idle typed snapshot.");

    runner.run(7, 772, "send c2s 0x34 0005\nwait 10000\nsend c2s 0x34 0000");
    context.run_for(milliseconds(120));
    const auto first = runner.snapshot();

    require(
        first.run_id == 1 &&
        first.active() &&
        first.queued == 1 &&
        first.written == 0 &&
        first.unconfirmed == 1 &&
        first.source_line == 2,
        "A queued send must remain unconfirmed while later script steps wait."
    );

    PlayPacketEvent event;
    event.session_id = "current";
    event.delivery = PlayPacketDelivery{101, true, {}};
    const auto observe = runner.observer();
    observe(8, event);

    require(runner.snapshot().written == 0, "A different session must not confirm a matching sequence number.");

    event.session_id = "previous";
    observe(7, event);
    require(runner.snapshot().unconfirmed == 1, "A delayed receipt from a previous connection cannot confirm a reused session and sequence number.");

    event.session_id = "current";
    observe(7, event);
    event.delivery->written = false;
    observe(7, event);

    require(
        runner.snapshot().written == 1 &&
        runner.snapshot().write_failed == 0 &&
        runner.snapshot().unconfirmed == 0,
        "A matching terminal write result must be counted exactly once."
    );

    runner.stop();
    context.restart();
    context.run();

    require(
        runner.snapshot().phase == ProgramPhase::Stopped &&
        runner.snapshot().queued == 1 &&
        sequence == 101,
        "Stop must retain prior results and prevent future sends."
    );

    runner.run(7, 772, "send c2s 0x34 0002");
    context.restart();
    context.run();
    observe(7, event);

    require(
        runner.snapshot().run_id == 2 &&
        runner.snapshot().phase == ProgramPhase::Completed &&
        runner.snapshot().written == 0 &&
        runner.snapshot().unconfirmed == 1,
        "A completed new run must not inherit delivery from an older run."
    );

    event.delivery = PlayPacketDelivery{102, false, "write failed"};
    observe(7, event);
    const auto failed = runner.snapshot();

    require(
        failed.phase == ProgramPhase::Completed &&
        failed.write_failed == 1 &&
        failed.unconfirmed == 0 &&
        failed.write_error == "write failed",
        "Step completion must remain distinct from a later socket write failure."
    );
}

void check_wait_timeout_and_replacement_stop() {
    io_context context;
    unsigned cancelled = 0;
    ReplacementCompletion completion;
    ProgramRunner runner(
        context, [](auto, const auto&, auto) -> expected<uint64_t, string> {
            return 1;
        },
        [](const string&) {
        },
        [&](auto, const auto&, auto, auto, ReplacementCompletion callback, m1tmc::ExecutionPermission) -> expected<void, string> {
            completion = std::move(callback);

            return {};
        },
        [&](auto) {
            ++cancelled;
        }, m1tmc::test::programs::play_session);
    runner.run(7, 772, "await c2s 0x34 100\nsend c2s 0x34 0000");
    context.run_for(milliseconds(5));

    require(runner.snapshot().phase == ProgramPhase::AwaitingPacket && runner.snapshot().source_line == 1, "Packet waits must expose their active source line.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ProgramPhase::TimedOut && runner.snapshot().queued == 0, "Await timeout must finish without running later sends.");

    runner.run(7, 772, "packet slot c2s 0x34 0000\nreplace-next slot 1000");
    context.restart();
    context.run_for(milliseconds(5));

    require(runner.snapshot().phase == ProgramPhase::AwaitingReplacement && runner.snapshot().replaced == 0, "A pending replacement must not be counted as staged.");

    runner.stop();
    completion(999);

    require(
        cancelled == 1 &&
        runner.snapshot().phase == ProgramPhase::Stopped &&
        runner.snapshot().replaced == 0,
        "Stop must cancel a pending replacement and ignore its late completion."
    );
}

void check_live_entity_values() {
    using m1tmc::test::capture_entities::packet;
    using m1tmc::test::capture_entities::spawn;
    using nlohmann::json;
    m1tmc::EntityTracker tracker;
    const auto fixture = m1tmc::test::world::fixture(772);
    auto login = m1tmc::test::world::payload(fixture, "login");
    login[3] = std::byte{17};
    tracker.record(m1tmc::test::world::event(772, "login", 1, std::move(login)));
    tracker.record(spawn(2, 10));
    const auto original = tracker.snapshot("id:42").entries.front();
    m1tmc::SessionSnapshot binding{7, m1tmc::ProtocolState::Play, 772, true, true};
    binding.identity = "a";
    binding.protocol_generation = 5;
    bool connected = true;
    unsigned reads = 0;
    unsigned queries = 0;
    io_context context;
    ProgramRunner runner(
        context, {}, {}, {}, {},
        [&](uint64_t number) -> std::optional<m1tmc::SessionSnapshot> {
            return connected && number == binding.number ? std::optional{binding} : std::nullopt;
        },
        [&](uint64_t number, std::int32_t id) -> std::optional<m1tmc::EntityRecord> {
            require(number == 7, "Live state reads must retain the accepted execution connection.");

            ++reads;
            const auto snapshot = tracker.snapshot("id:" + std::to_string(id), false, 1);

            return snapshot.entries.empty() ? std::nullopt : std::optional{snapshot.entries.front()};
        },
        {}, {},
        [&](uint64_t number, std::string_view filter, std::string_view scope) {
            require(number == 7, "Selection must retain the accepted session.");
            ++queries;

            if (!scope.empty() && scope != "example.org:25565") {
                return m1tmc::EntitySnapshot{};
            }

            auto view = tracker.snapshot(filter, false, 2);
            view.session = binding.identity;
            view.protocol_generation = binding.protocol_generation;
            return view;
        });
    const auto reference = [&](const m1tmc::EntityRecord& entity, bool local = false) {
        return json{
            {"kind", "entity_reference"},
            {"entityId", entity.id},
            {"localPlayer", local},
            {"session", "a"},
            {"world", std::to_string(entity.world)},
            {"lifetime", std::to_string(entity.generation)},
            {"protocolGeneration", "5"}
        };
    };
    const auto expression = [&](const json& ref) {
        return "entity_state(" + ref.dump() + ")";
    };
    const auto program = [&](const string& value, const string& type = "object") {
        return "protocol 772\nlet result: " + type + " = " + value + "\nshow result\n";
    };
    const auto run = [&](const string& source) {
        context.restart();

        require(runner.run(7, 772, source).starts_with("Script started"), "Live reads must run through the existing native runner.");

        context.run();

        return runner.snapshot();
    };
    const auto state = expression(reference(original));
    const auto position = state + ".position[0]";
    const auto source = program(position + " + 5", "number");
    const auto parsed = m1tmc::parse_program(source);

    require(
        parsed &&
        m1tmc::program_requires_session(*parsed) &&
        reads == 0,
        "Compile/validation must require a connection without querying an entity."
    );
    require(!runner.run(0, 772, source).starts_with("Script started"), "Live reads cannot masquerade as local calculations.");

    require(original.uuid.has_value(), "The spawn must expose an observed UUID.");
    const auto selector = "persistent_entity(\"Example.org\", 25565, \"" + *original.uuid + "\")";
    const auto query = "let target = resolve_entity(" + selector + ")\nlet seen = entity_state(target)\nshow seen.position[0]";
    const auto prepared = m1tmc::parse_program(query);

    require(prepared && m1tmc::program_requires_session(*prepared) && !queries, "Selector validation must remain inert.");
    const auto resolved = run(query);
    require(resolved.phase == ProgramPhase::Completed && resolved.shown_values->at(3)->value == 10, resolved.message);

    const auto dynamic = run("let live = resolve_entity(select_entity(\"id:42\"))\nshow entity_state(live).entityId");
    require(dynamic.phase == ProgramPhase::Completed && dynamic.shown_values->at(2)->value == 42, dynamic.message);

    const string suspended = R"(function later() -> number
    wait 5
    return 1
end
function observe() -> number
    let ref = resolve_entity(select_entity("id:42"))
    return entity_state(ref).position[0] + later()
end
show observe()
)";
    const auto before_queries = queries;
    const auto live = m1tmc::parse_program(suspended);
    require(live && m1tmc::program_requires_session(*live) && queries == before_queries, "A function must require its session without executing a selector.");
    const auto observed = run(suspended);
    require(observed.phase == ProgramPhase::Completed && observed.shown_values->at(9)->value == 11 && queries == before_queries + 1, observed.message);

    auto wrong_server = query;
    wrong_server.replace(wrong_server.find("Example.org"), 11, "other.test");
    require(run(wrong_server).message.contains("unavailable"), "An identical UUID on another server cannot satisfy selection.");
    require(run("let found = resolve_entity(select_entity(\"id:777\"))\nshow found").message.contains("unavailable"), "Missing observations must be explicit.");
    auto other = spawn(3, 11, 2);
    other.original.payload[0] = std::byte{43};
    tracker.record(other);
    require(run("let found = resolve_entity(select_entity(\"uuid:0000\"))\nshow found").message.contains("Ambiguous"), "A selector matching multiple observations must never choose the first.");

    const auto first = run(source);

    require(
        first.phase == ProgramPhase::Completed &&
        first.shown_values &&
        first.shown_values->begin()->second->value == 15,
        "Read value, arithmetic and Show Any must consume the actual tracked position."
    );

    tracker.record(
        packet(3, "rel_entity_move", {std::byte{42}, std::byte{16}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}}));
    const auto second = run(source);

    require(
        second.phase == ProgramPhase::Completed &&
        second.shown_values->begin()->second->value == 16 &&
        first.shown_values->begin()->second->value == 15,
        "The same immutable program must read new movement between executions without altering earlier evidence."
    );

    const auto before_branch = reads;
    const auto unvisited = run("protocol 772\nlet result = 0\nif false\nresult = " + position + "\nend\nshow 1\n");

    require(unvisited.phase == ProgramPhase::Completed && reads == before_branch, "Unvisited branches must not query live entities or evaluate unused native dependencies.");

    const auto event_source = string("protocol 772\non packet clientbound as packet\n") + source.substr(source.find('\n') + 1) + "end\n";
    m1tmc::ProgramEventInvocation invocation{std::make_shared<m1tmc::ProgramEventState>(), spawn(3, 10)};
    invocation.packet.protocol_generation = 5;
    invocation.packet.origin = m1tmc::PlayPacketOrigin::Received;

    for (int iteration = 0; iteration < 2; ++iteration) {
        context.restart();
        invocation.packet.sequence = 3 + iteration;
        const auto accepted = runner.run(7, 772, event_source, &invocation);

        require(accepted.starts_with("Script started"), "Packet event invocation must be accepted: " + accepted);

        context.run();

        require(runner.snapshot().phase == ProgramPhase::Completed && runner.snapshot().shown_values->begin()->second->value == 16, "Repeated packet invocations must resolve their concrete reference without changing packet or retained-state semantics.");
    }

    const auto local = tracker.snapshot({}, false, 0).local_player;

    require(local && local->id != original.id, "The tracker must identify the real local player separately from the selected entity.");

    const auto player = run(program(expression(reference(*local, true))));

    require(
        player.phase == ProgramPhase::Completed &&
        player.shown_values->begin()->second->value["localPlayer"] == true &&
        player.shown_values->begin()->second->value["entityId"] == local->id,
        "Local-player references must resolve observed identity rather than a fixed entity ID."
    );

    const auto missing = run(program(expression(reference(*local, true)) + ".position", "list"));

    require(missing.phase == ProgramPhase::Failed && missing.message.contains("\"position\""), "Unobserved positions must fail explicitly rather than returning zero or empty coordinates. " + missing.message);

    const auto rotation = run(program(state + ".rotation"));

    require(rotation.phase == ProgramPhase::Failed && rotation.message.contains("\"rotation\""), "Unsupported fields must fail at their actual native Read value consumer. " + rotation.message);

    auto wrong = reference(original);
    wrong["world"] = "999";

    require(run(program(expression(wrong))).phase == ProgramPhase::Failed, "World changes must invalidate a concrete reference.");

    wrong = reference(original);
    wrong["localPlayer"] = true;

    require(run(program(expression(wrong))).phase == ProgramPhase::Failed, "A remote entity cannot be silently treated as the local player.");

    binding.identity = "replacement";

    require(run(source).phase == ProgramPhase::Failed, "A reused connection number cannot transfer a reference to another connection.");

    binding.identity = "a";
    ++binding.protocol_generation;

    require(run(source).phase == ProgramPhase::Failed, "Protocol-generation changes must revoke old references.");

    --binding.protocol_generation;
    connected = false;

    require(!runner.run(7, 772, source).starts_with("Script started"), "Closed connections must reject live-state execution.");

    connected = true;
    context.restart();
    runner.run(7, 772, source);
    const auto before_stop = reads;
    runner.stop();
    context.run();

    require(reads == before_stop && runner.snapshot().phase == ProgramPhase::Stopped, "Cancellation must prevent deferred entity reads and observations.");

    const auto replay = *m1tmc::parse_program(event_source);

    require(!ProgramRunner::validate_recorded(replay), "Offline replay must explicitly reject live entity state without invoking a reader.");

    const json inline_rule{
        {"input", "packet"},
        {"continuous", true},
        {"decision", "pass"},
        {"condition", {{"get", "/localPlayer"}, {"type", "boolean"}, {"input", json{{"operation", "entity_state"}, {"inputs", json::array({json{{"packet", "packet"}}})}}}}}
    };

    require(!m1tmc::parse_packet_replacement_rule(inline_rule), "Synchronous interception must reject live tracker access even through packet expressions.");

    context.restart();
    runner.run(7, 772, suspended);
    context.poll();
    require(runner.snapshot().active_source_line == 2, "The entity read must precede the nested wait.");

    tracker.record(packet(4, "entity_destroy", {std::byte{1}, std::byte{42}}));
    context.run();
    require(runner.phase() == ProgramPhase::Failed && !runner.snapshot().shown_values, "A lost lifetime must invalidate a suspended caller.");

    require(run(source).phase == ProgramPhase::Failed, "Removed entities must not resolve retained historical coordinates.");

    require(run(query).message.contains("unavailable"), "A persistent selector must not return a removed entity.");

    tracker.record(spawn(5, 99));

    const auto stale = run("let current = entity_state(" + reference(original).dump() + ")\nshow current");
    require(stale.phase == ProgramPhase::Failed && stale.message.contains("lifetime"), "Readable live references must reject a reused numeric ID.");

    const auto refreshed = run(query);

    require(
        refreshed.phase == ProgramPhase::Completed &&
        refreshed.shown_values->at(3)->value == 99 &&
        resolved.shown_values->at(3)->value == 10,
        "An explicit new UUID lookup may observe a new lifetime without changing an earlier snapshot."
    );

    require(run(source).phase == ProgramPhase::Failed, "A new spawn reusing the numeric ID must not inherit an old reference.");

    auto current = tracker.snapshot("id:42").entries.front();
    current.observations["Equipment: main hand"] = {"empty (observed)", "entity_equipment", 5, 1000, false};
    current.observations["Health"] = {"19", "entity_metadata", 6, 1100, true};
    auto value = m1tmc::program_entity_value(current);

    require(
        value &&
        (*value)["observations"]["Equipment: main hand"]["value"] == "empty (observed)" &&
        (*value)["observations"]["Health"]["stale"] == true &&
        !(*value)["observations"]["Health"].contains("value") &&
        !value->contains("rotation"),
        "Existing observation summaries must retain provenance and stale flags without inventing typed rotation or fresh stale values."
    );

    current.position_issue = "Missing movement baseline";
    value = m1tmc::program_entity_value(current);

    require(
        value &&
        !value->contains("position") &&
        (*value)["positionAvailable"] == false &&
        (*value)["positionIssue"] == current.position_issue,
        "Invalidated position evidence must remain unavailable even if old coordinates were retained."
    );

    const auto world_reference = program(expression(reference(current)));
    const auto login_event = m1tmc::test::world::event(772, "login", 6, m1tmc::test::world::payload(fixture, "login"));
    const auto decoded = m1tmc::decode_packet_structure({login_event.original.identifier, login_event.original.payload}, login_event.original.context);
    const auto world_state = std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& field) {
        return field.name == "worldState";
    });

    require(world_state != decoded.fields.end(), "The real login fixture must expose its supported world-state boundaries.");

    std::vector<std::byte> respawn(
        login_event.original.payload.begin() + world_state->offset, login_event.original.payload.begin() + world_state->offset + world_state->length);
    respawn.push_back(std::byte{0});
    tracker.record(packet(6, "respawn", std::move(respawn)));

    require(run(world_reference).phase == ProgramPhase::Failed, "An observed respawn/world boundary must invalidate the old live reference without substituting the new local lifetime.");

    current.observations["Metadata"] = {string(1, static_cast<char>(255)), "entity_metadata", 6, 1100, false};

    require(!m1tmc::program_entity_value(current), "Invalid or truncated UTF-8 observation text must produce an explicit value error rather than escaping the evaluator.");
}

}

int main() {
    try {
        check_live_entity_values();
        check_delivery_and_restart();
        check_wait_timeout_and_replacement_stop();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
