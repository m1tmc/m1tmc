// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "capture/CaptureReader.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"
#include "control/ExperimentRunner.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <algorithm>
#include <cstdio>

using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::ExperimentStepState;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::test::require;

namespace {

void test_repeated_branches() {
    const std::string source = "protocol 772\nlet counter = 0\nrepeat 3\nif counter < 2\nsend c2s 52 0000\nelse\nsend c2s 52 0001\nendif\nlet counter = counter + 1\nendrepeat\n";
    boost::asio::io_context context;
    std::uint64_t sends = 0;
    ExperimentRunner runner(
        context, [&](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> {
            return ++sends;
        },
        {});

    require(runner.run(1, 772, source).starts_with("Script started"), "Branch script must start.");

    const auto initial = runner.snapshot();

    require(
        !initial.source_step &&
        std::all_of(initial.step_states.begin(), initial.step_states.end(), [](auto state) {
            return state == ExperimentStepState::Pending;
        }),
        "New runs must start without execution evidence."
    );

    context.run();
    const auto done = runner.snapshot();
    const auto script = m1tmc::parse_experiment_script(source);

    require(
        done.phase == ExperimentPhase::Completed &&
        sends == 3 &&
        script,
        "Only the chosen branch may send on each iteration."
    );

    unsigned true_entered = 0;
    unsigned true_skipped = 0;
    unsigned false_entered = 0;
    unsigned false_skipped = 0;

    for (std::size_t index = 0; index < script->steps.size(); ++index) {
        require(done.step_states[index] != ExperimentStepState::Pending, "Every completed occurrence must be entered or skipped.");

        if (script->steps[index].line == 5) {
            true_entered += done.step_states[index] == ExperimentStepState::Entered;
            true_skipped += done.step_states[index] == ExperimentStepState::Skipped;
        } else if (script->steps[index].line == 7) {
            false_entered += done.step_states[index] == ExperimentStepState::Entered;
            false_skipped += done.step_states[index] == ExperimentStepState::Skipped;
        }
    }

    require(
        true_entered == 2 &&
        true_skipped == 1 &&
        false_entered == 1 &&
        false_skipped == 2,
        "Evidence must retain each repeated branch decision."
    );
    require(done.source_step && script->steps[done.source_step - 1].line == done.source_line, "Source occurrence must identify the last entered step.");

    context.restart();
    runner.run(1, 772, source);
    const auto restarted = runner.snapshot();

    require(
        !done.active_source_line &&
        !done.failure_source_line &&
        !restarted.failure_source_line,
        "Completion and restart must leave no active or stale failure attribution."
    );
    require(
        restarted.run_id != done.run_id &&
        !restarted.source_step &&
        restarted.step_states == initial.step_states,
        "Restarting must reset all evidence."
    );

    runner.stop();
}

void test_branch_stop(bool chosen) {
    boost::asio::io_context context;
    ExperimentRunner runner(context, [](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> {
        return 1;
    },
        {});
    const std::string source = chosen ? "protocol 772\nif 1 == 1\nwait 10000\nelse\nsend c2s 52 0000\nendif\nsend c2s 52 0001\n"
                                      : "protocol 772\nif 0 == 1\nsend c2s 52 0000\nelse\nwait 10000\nendif\nsend c2s 52 0001\n";

    require(runner.run(1, 772, source).starts_with("Script started"), "Stop fixture must start.");
    require(context.run_one_for(std::chrono::seconds(1)) == 1, "The next scheduled branch step must complete within the test deadline.");

    const auto decision = runner.snapshot();

    require(
        decision.source_step == 1 &&
        decision.source_line == 2 &&
        decision.step_states[0] == ExperimentStepState::Entered,
        "Branch jumps must preserve the actual source occurrence."
    );
    require(!decision.active_source_line && !decision.failure_source_line, "A resolved condition must not look like an active operation or a failure.");
    require(decision.step_states[chosen ? 3 : 1] == ExperimentStepState::Skipped, "The unchosen arm must be skipped as soon as its condition resolves.");
    require(decision.step_states.back() == ExperimentStepState::Pending, "Future steps remain pending.");
    require(context.run_one_for(std::chrono::seconds(1)) == 1, "The next scheduled branch step must complete within the test deadline.");
    require(runner.snapshot().active_source_line == (chosen ? 3 : 5), "An actual asynchronous delay must identify its live source line.");

    runner.stop();

    require(!runner.snapshot().active_source_line && !runner.snapshot().failure_source_line, "Stop must clear activity without attributing a node failure.");

    const auto stopped = runner.snapshot();

    require(stopped.phase == ExperimentPhase::Stopped && stopped.step_states.back() == ExperimentStepState::Pending, "Stop must preserve unresolved future steps.");
}

void test_failed_condition() {
    boost::asio::io_context context;
    ExperimentRunner runner(context, [](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> {
        return 1;
    },
        {});
    runner.run(1, 772, "protocol 772\nif 1 / 0 == 1\nsend c2s 52 0000\nelse\nsend c2s 52 0001\nendif\n");
    context.run();
    const auto failed = runner.snapshot();

    require(failed.phase == ExperimentPhase::Failed && failed.source_step == 1, "Runtime comparison failures must identify the If occurrence.");
    require(failed.failure_source_line == 2 && !failed.active_source_line, "Evaluation errors must carry structured failure attribution without active feedback.");
    require(
        failed.step_states.front() == ExperimentStepState::Entered &&
        std::all_of(failed.step_states.begin() + 1, failed.step_states.end(), [](auto state) {
            return state == ExperimentStepState::Pending;
        }),
        "An unresolved condition must not claim either arm was skipped or entered."
    );
}

void test_recorded_inputs() {
    using m1tmc::ExperimentEventState;
    using m1tmc::ProtocolState;
    m1tmc::PlayPacketEventSource events;
    auto event = events.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    auto record = m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(event, m1tmc::CapturePayloadMode::Full));

    require(record.has_value(), "Offline tests must use real capture serialization and parsing.");

    const auto packet = m1tmc::experiment_packet_value(*record);

    require(
        packet &&
        packet->at("fields").at("slotId") == 5 &&
        packet->at("sessionId") == event.session_id &&
        packet->at("timestampUnixUs") == std::to_string(event.timestamp_unix_us) &&
        !packet->contains("protocolGeneration") &&
        !packet->contains("origin"),
        "Recorded values must preserve fields, bytes and timestamps without inventing unrecorded generation or provenance."
    );

    const std::string source =
        "protocol 772\nevent-packet packet\ninitialize-state total number 0\n"
        "store total number {\"operation\":\"add\",\"inputs\":[{\"state\":\"total\",\"type\":\"number\"},{\"get\":\"/fields/slotId\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}]}\n"
        "store raw number {\"get\":\"/payload/1\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";
    boost::asio::io_context context;
    unsigned network_actions = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, std::string> {
        return ++network_actions;
    },
        {});
    auto retained = std::make_shared<ExperimentEventState>();

    const std::string filtered = R"(function aboveThreshold(n: number) -> boolean
    return n > 3
end
function report(n: number)
    show n
end
state total = 0
on packet serverbound id 52 when aboveThreshold(event.fields.slotId)
    let current = event.fields.slotId
    total = total + current
    call report(total)
end
)";
    auto history = std::make_shared<ExperimentEventState>();
    const auto started = runner.run_recorded(filtered, *record, history);
    require(started.has_value(), started ? "" : started.error());
    context.run();
    const auto first = runner.snapshot();
    require(
        first.phase == ExperimentPhase::Completed &&
        first.handlers.size() == 1 &&
        first.handlers.front().invoked == 1 &&
        first.result_values->at("state:current").at("value") == 5 &&
        first.shown_values &&
        first.shown_values->at(5)->value == 5,
        "The recorded filter and no-result call must execute on the shared runner."
    );

    context.restart();
    require(runner.run_recorded(source, *record, retained).has_value(), "A recorded packet must run without a session reader or synthetic network session.");

    context.run();

    require(
        runner.snapshot().phase == ExperimentPhase::Completed &&
        runner.snapshot().session == 0 &&
        runner.snapshot().result_values->at("state:total").at("value") == 5,
        "Native field calculations must produce actual isolated offline results."
    );

    event.sequence = 2;
    event.original.payload[1] = std::byte{3};
    record = m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(event, m1tmc::CapturePayloadMode::Full));

    require(runner.run_recorded(source, *record, retained).has_value(), "An ordered second observation must reuse its recorded-session state.");

    context.restart();
    context.run();

    require(runner.snapshot().result_values->at("state:total").at("value") == 8 && runner.snapshot().result_values->at("state:raw").at("value") == 3, "Ordered packets must use incoming decoded fields and exact raw bytes with committed retained values.");
    require(runner.run_recorded(filtered, *record, history).has_value(), "The filter must see the second observation.");
    context.restart();
    context.run();
    const auto skipped = runner.snapshot();
    require(
        skipped.phase == ExperimentPhase::Completed &&
        skipped.handlers.front().filtered == 1 &&
        skipped.handlers.front().invoked == 0 &&
        skipped.session_values->at("state:total").at("value") == 5 &&
        !skipped.result_values->contains("state:current") &&
        !skipped.shown_values,
        "A rejected observation cannot update retained state or run the body."
    );

    require(!runner.run_recorded(source, *record, retained) && !retained->available(), "Repeated or reordered records must invalidate their retained-state lifetime.");

    retained = std::make_shared<ExperimentEventState>();

    require(runner.run_recorded(source, *record, retained).has_value(), "A new replay must initialize independent state.");

    context.restart();
    context.run();

    require(runner.snapshot().result_values->at("state:total").at("value") == 3, "State must not leak from a previous replay.");

    auto other = *record;
    other.session = "another-recorded-session";
    other.sequence = 3;

    require(!runner.run_recorded(source, other, retained) && !retained->available(), "Retained state cannot cross recorded sessions.");

    auto generation = *record;
    generation.fields["protocol_generation"] = std::uint64_t{2};
    retained = std::make_shared<ExperimentEventState>();

    require(runner.run_recorded(source, generation, retained).has_value(), "Known recorded generations must be usable without live readiness.");

    context.restart();
    context.run();
    generation.sequence = 3;
    generation.fields["protocol_generation"] = std::uint64_t{3};

    require(!runner.run_recorded(source, generation, retained), "Recorded generation changes must not reuse old state.");

    const auto previous = runner.snapshot().run_id;

    for (const auto& action : {"wait 1\n", "send c2s 52 0000\n", "await c2s 52 1\n"}) {
        require(!runner.run_recorded(source + action, *record, std::make_shared<ExperimentEventState>()) && runner.snapshot().run_id == previous, "Live-only actions must be rejected before any part of the offline workflow executes.");
    }

    auto unknown = *record;
    unknown.original->identifier = 32767;
    const std::string raw = "protocol 772\nevent-packet packet\nstore first number {\"get\":\"/payload/0\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";

    require(runner.run_recorded(raw, unknown, std::make_shared<ExperimentEventState>()).has_value(), "Unknown packets must retain raw-byte computation.");

    context.restart();
    context.run();

    require(runner.snapshot().result_values->at("state:first").at("value") == 0, "Unknown raw bytes must come from the actual recorded payload.");

    const std::string analysis = R"m1t(protocol 772
event-packet packet
show decode_integer(read_bytes(packet, "/payload"), false, "big")
)m1t";
    const auto accepted = runner.run_recorded(analysis, unknown, std::make_shared<ExperimentEventState>());
    require(accepted.has_value(), accepted ? "" : accepted.error());
    context.restart();
    context.run();

    const auto offline = runner.snapshot();
    require(
        offline.phase == ExperimentPhase::Completed &&
        offline.shown_values &&
        offline.shown_values->at(3)->value == 3 &&
        !network_actions,
        "An offline native decoder must use original payload bytes without a live action."
    );

    const auto live = analysis + "show keys(entity_state({}))\n";
    require(!runner.run_recorded(live, unknown, std::make_shared<ExperimentEventState>()), "A library call cannot hide a live entity dependency.");

    auto status =
        events.make_received_event({1, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{5}}},
            {772, ProtocolState::Status, PacketDirection::ServerToClient});
    const auto status_record = m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(status, m1tmc::CapturePayloadMode::Full));
    const auto status_value = m1tmc::experiment_packet_value(*status_record);

    require(
        status_value &&
        status_value->at("direction") == "s2c" &&
        status_value->at("state") == "status" &&
        status_value->at("fields").at("payload") == 5,
        "Non-Play recorded inputs must preserve direction, state and existing structured fields without Play readiness."
    );
    require(runner.run_recorded(raw, *status_record, std::make_shared<ExperimentEventState>()).has_value(), "A native observer must consume non-Play records offline.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Completed, "Non-Play offline calculations must use the same execution path.");

    event.original.context.state = ProtocolState::Login;
    const auto login = m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(event, m1tmc::CapturePayloadMode::Metadata));
    const auto redacted = runner.run_recorded(raw, *login, std::make_shared<ExperimentEventState>());

    require(!redacted && redacted.error().find("Login payload unavailable") != std::string::npos, "Login-redacted bytes must never become an empty or reconstructed payload.");

    auto malformed = *record;
    malformed.original->payload->pop_back();
    malformed.original->payload_size = 1;

    require(!runner.run_recorded(source, malformed, std::make_shared<ExperimentEventState>()), "Malformed known layouts must fail before calculation.");

    retained = std::make_shared<ExperimentEventState>();

    require(runner.run_recorded(source, *record, retained).has_value(), "Cancellation needs an accepted native invocation.");

    context.restart();
    context.poll_one();
    runner.stop();
    context.run();

    require(
        runner.snapshot().phase == ExperimentPhase::Stopped &&
        !runner.snapshot().result_values &&
        !retained->available(),
        "Stop must cancel offline work and prevent stale result/state commits."
    );

    const std::string limited = "protocol 772\nbudget 2\nevent-packet packet\nwhile-input 10 true\nstore value number 1\nendwhile\n";
    const auto over_budget = runner.run_recorded(limited, *record, std::make_shared<ExperimentEventState>());

    require(!over_budget && over_budget.error().find("budget") != std::string::npos, "Offline loops must preserve conservative compile-time budget checks.");

    const auto loop = runner.run_recorded("protocol 772\nevent-packet packet\nstore item number 0\nwhile-input 3 true\nstore item number 1\nendwhile\n",
        *record, std::make_shared<ExperimentEventState>());

    require(loop.has_value(), "A bounded offline native loop must use the existing runner.");

    context.restart();
    context.run();

    require(
        runner.snapshot().phase == ExperimentPhase::Failed &&
        !runner.snapshot().result_values &&
        network_actions == 0,
        "Existing execution budgets must bound offline loops without invoking network actions."
    );
}

void test_recorded_values() {
    using nlohmann::json;
    m1tmc::PlayPacketEventSource events;
    const auto event = events.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
    const auto record = *m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(event, m1tmc::CapturePayloadMode::Full));
    const json item{{"iteration", "items"}, {"output", "item"}, {"type", "number"}};
    const json total{{"state", "total"}, {"type", "number"}};
    const json condition{{"operation", "greater"}, {"inputs", {item, 1}}};
    const json increment{{"operation", "add"}, {"inputs", {total, item}}};
    const json object{
        {"collection", "put"},
        {"type", "object"},
        {"valueType", "boolean"},
        {"inputs", {json{{"collection", "empty"}, {"type", "object"}, {"valueType", "boolean"}, {"inputs", json::array()}}, "flag", true}}
    };
    const json read{{"get", "/flag"}, {"input", object}, {"type", "boolean"}};
    const std::string source = "protocol 772\nevent-packet packet\nstore total number 0\nforeach items number 3 [1,2,3]\nif-input " + condition.dump() +
                               "\nstore total number " + increment.dump() + "\nelse\nstore total number " + total.dump() +
                               "\nendif\nendfor\n"
                               "store flag boolean true\nstore text string \"hello\"\nstore bytes bytes {\"bytes\":[0,255]}\nstore list list [true,\"x\",3]\nstore object object " +
                               object.dump() + "\nstore read boolean " + read.dump() + "\n";
    boost::asio::io_context context;
    ExperimentRunner runner(context, {}, {});

    require(runner.run_recorded(source, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "Value tracing must use the real native runner.");
    require(runner.snapshot().trace->entries.empty(), "Preparing an invocation must not fabricate evaluated values before its native steps execute.");

    context.run();
    const auto traced = runner.snapshot();

    require(
        traced.phase == ExperimentPhase::Completed &&
        traced.result_values->at("state:total").at("value") == 5 &&
        traced.trace &&
        !traced.trace->omitted,
        "Tracing must preserve actual conditional collection execution and its computed result."
    );

    std::vector<bool> decisions;
    std::vector<std::size_t> indices;
    std::map<std::string, json> assigned;
    std::size_t previous_step = 0;

    for (const auto& entry : traced.trace->entries) {
        require(
            entry.step >= previous_step &&
            entry.line > 0 &&
            !entry.truncated,
            "Recorded evaluations must retain statement order and source location."
        );

        previous_step = entry.step;

        if (entry.kind == "condition") {
            decisions.push_back(entry.value.get<bool>());
            indices.push_back(entry.loops[0]["index"].get<std::size_t>());
        }

        if (entry.kind.starts_with("assigned ")) {
            assigned[entry.kind.substr(9)] = entry.value;
        }
    }

    require(decisions == std::vector<bool>{false, true, true} && indices == std::vector<std::size_t>{0, 1, 2}, "Repeated condition evaluations must preserve outcomes and zero-based loop context.");
    require(
        assigned["flag"].is_boolean() &&
        assigned["text"] == "hello" &&
        assigned["bytes"] == json({0, 255}) &&
        assigned["list"] == json({true, "x", 3}) &&
        assigned["object"] == json{{"flag", true}},
        "Trace previews must preserve native boolean, string, byte, list and object values."
    );
    require(
        assigned["read"] == true &&
        std::any_of(traced.trace->entries.begin(), traced.trace->entries.end(), [](const auto& entry) {
            return entry.path == "/input/inputs/0" && entry.value.is_object();
        }),
        "Nested Read value inputs must use expression paths independently of the selected field path."
    );
    require(runner.run_recorded(source, record, std::make_shared<m1tmc::ExperimentEventState>()).has_value(), "The same algorithm must remain executable without recording.");

    context.restart();
    context.run();

    require(!runner.snapshot().trace && *runner.snapshot().result_values == *traced.result_values, "Recording is opt-in and must not change results or retain a previous trace.");

    const json divide{{"operation", "divide"}, {"inputs", {1, 0}}};
    const json failed{{"operation", "add"}, {"inputs", {divide, 2}}};
    const auto failure = "protocol 772\nevent-packet packet\nstore failed number " + failed.dump() + "\n";

    require(runner.run_recorded(failure, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "A valid expression must fail only when actually evaluated.");

    context.restart();
    context.run();
    const auto error = runner.snapshot();

    require(
        error.phase == ExperimentPhase::Failed &&
        error.trace->failure_line == error.failure_source_line &&
        error.trace->failure_path == "/inputs/0",
        "The first failing native subexpression must retain its exact path rather than attributing the propagated parent error."
    );

    std::string large;

    for (unsigned index = 0; index < 1000; ++index) {
        large += "€";
    }

    const auto bounded = "protocol 772\nbudget 1024\nevent-packet packet\nstore text string " + json(large).dump() +
                         "\nstore total number 0\nforeach items number 128 " + json(std::vector<int>(128, 1)).dump() + "\nstore total number " + increment.dump() + "\nendfor\n";

    require(runner.run_recorded(bounded + "show-any number {\"state\":\"total\",\"type\":\"number\"}\n", record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "A larger algorithm must remain valid under existing execution budgets.");

    context.restart();
    context.run();
    const auto limited = runner.snapshot();

    require(
        limited.phase == ExperimentPhase::Completed &&
        limited.result_values->at("state:total").at("value") == 128 &&
        limited.trace->entries.size() <= 256 &&
        limited.trace->bytes <= 64 * 1024 &&
        limited.trace->omitted > 0,
        "Trace limits must truncate diagnostics without truncating workflow execution."
    );
    require(limited.shown_values && limited.shown_values->begin()->second->value == 128, "Exhausting trace retention must not suppress the final displayed value.");

    const auto text =
        std::find_if(limited.trace->entries.begin(), limited.trace->entries.end(), [](const auto& entry) {
            return entry.kind == "assigned text";
        });

    require(
        text != limited.trace->entries.end() &&
        text->truncated &&
        text->value.is_string() &&
        text->value.get<std::string>().size() <= 128 &&
        !text->value.dump().empty(),
        "Long UTF-8 strings must retain a valid typed preview and explicit truncation."
    );
    require(runner.run_recorded(bounded + "store failed number " + failed.dump() + "\n", record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "A bounded recording must preserve later failure attribution.");

    context.restart();
    context.run();

    require(
        runner.snapshot().phase == ExperimentPhase::Failed &&
        runner.snapshot().trace->omitted > 0 &&
        runner.snapshot().trace->failure_path == "/inputs/0",
        "Exhausting value previews must not discard the exact failing expression location."
    );
    require(runner.run_recorded(source, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "Cancellation must operate on an independent recorded invocation.");

    context.restart();
    context.poll_one();
    runner.stop();
    const auto stopped = runner.snapshot();
    context.run();

    require(
        stopped.phase == ExperimentPhase::Stopped &&
        !stopped.trace->failure_line &&
        !stopped.failure_source_line &&
        runner.snapshot().trace->entries.size() == stopped.trace->entries.size(),
        "Stop must not create failure evidence or allow late evaluations into a finished trace."
    );
}

void test_show_any() {
    using nlohmann::json;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = events.identity();
    session.protocol_generation = 3;
    boost::asio::io_context context;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, std::string> {
            return ++sends;
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const json expression{{"operation", "add"}, {"inputs", json::array({json{{"get", "/id"}, {"type", "number"}, {"input", {{"packet", "packet"}}}}, 5})}};
    const auto source = "protocol 772\nevent-packet packet\nshow-any number " + expression.dump() + "\n";
    m1tmc::ExperimentEventInvocation input{
        std::make_shared<m1tmc::ExperimentEventState>(),
        events.make_received_event({0x28, std::vector<std::byte>(11)}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer})
    };
    input.packet.protocol_generation = 3;
    const auto accepted = runner.run(7, 772, source, &input);

    require(accepted.starts_with("Script started"), "Terminal Show Any must accept a real event: " + accepted);
    require(runner.snapshot().total_steps == 0 && !runner.snapshot().shown_values, "Show Any must add no execution action or inferred value.");

    context.run();
    const auto first = runner.snapshot();

    require(
        first.phase == ExperimentPhase::Completed &&
        first.shown_values &&
        first.shown_values->at(3)->value == 45 &&
        first.session_values->empty() &&
        !first.trace &&
        sends == 0,
        "Packet ID 0x28 plus five must display 45 without execution steps, variables or network side effects."
    );

    input.packet = events.make_received_event({0x29, std::vector<std::byte>(3)}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
    input.packet.protocol_generation = 3;

    require(runner.run(7, 772, source, &input).starts_with("Script started"), "A subsequent invocation must execute independently.");

    context.restart();
    context.run();

    require(runner.snapshot().shown_values->at(3)->value == 46 && first.shown_values->at(3)->value == 45, "New observations must replace previews without changing published snapshots.");

    const auto record = *m1tmc::parse_capture_record(m1tmc::serialize_play_packet_event_json(input.packet, m1tmc::CapturePayloadMode::Full));

    require(runner.run_recorded(source, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "Offline Show Any must reuse native evaluation.");

    context.restart();
    context.run();
    const auto offline = runner.snapshot();

    require(
        offline.shown_values->at(3)->value == 46 &&
        offline.trace &&
        std::any_of(offline.trace->entries.begin(), offline.trace->entries.end(), [](const auto& entry) {
            return entry.kind == "show_any" && entry.value == 46;
        }),
        "Offline evidence must agree with the displayed value."
    );

    json large_object{{"collection", "empty"}, {"type", "object"}, {"valueType", "string"}, {"inputs", json::array()}};

    for (unsigned index = 0; index < 8; ++index) {
        large_object = json{{"collection", "put"}, {"type", "object"}, {"valueType", "string"}, {"inputs", json::array({large_object, "property" + std::to_string(index), std::string(500, 'x')})}};
    }

    const std::vector<std::pair<std::string, json>> values{
        {"number", 1.25},
        {"boolean", false},
        {"string", "a\n\"b"},
        {"string", std::string(3000, 'x')},
        {"list", json::array({1, true, "x"})},
        {"list", json::array_t(1000, 1)},
        {"bytes", json{{"bytes", json::array_t(1000, 7)}}},
        {"object", large_object},
        {"object", json{{"packet", "packet"}}}
    };

    for (const auto& [type, value] : values) {
        const auto program = "protocol 772\nevent-packet packet\nshow-any " + type + " " + value.dump() + "\n";
        const auto accepted = runner.run_recorded(program, record, std::make_shared<m1tmc::ExperimentEventState>());

        require(accepted.has_value(), "Supported Show Any type " + type + " must validate without new conversion rules: " + (accepted ? std::string{} : accepted.error()));

        context.restart();
        context.run();
        const auto observed = runner.snapshot();

        require(
            observed.phase == ExperimentPhase::Completed &&
            observed.shown_values->at(3)->type == type &&
            observed.shown_values->at(3)->value.dump().size() < 16384,
            "Show Any previews must retain type and bounded data."
        );

        if (
            (value.is_string() && value.get<std::string>().size() > 128) ||
            (value.is_structured() && value.size() > 32) ||
            value == large_object ||
            type == "bytes"
        ) {
            require(observed.shown_values->at(3)->truncated, "Large values must explicitly identify incomplete previews.");
        }

        require(!observed.trace && runner.run_recorded(program, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "The same observation must support optional tracing without retaining an earlier trace.");

        context.restart();
        context.run();
        const auto traced = runner.snapshot();
        const auto& shown = *observed.shown_values->at(3);
        const auto found = std::find_if(traced.trace->entries.begin(), traced.trace->entries.end(), [](const auto& entry) {
            return entry.kind == "show_any";
        });

        require(
            found != traced.trace->entries.end() &&
            found->line == shown.line &&
            found->step == shown.step &&
            found->path == shown.path &&
            found->type == shown.type &&
            found->value == shown.value &&
            found->loops == shown.loops &&
            found->truncated == shown.truncated &&
            found->error == shown.error &&
            found->value_size == shown.value_size,
            "Tracing must retain exactly the displayed preview, including type, provenance, original size and truncation."
        );
        require(traced.shown_values->at(3)->value == shown.value && traced.shown_values->at(3)->truncated == shown.truncated, "Optional tracing must leave the displayed preview unchanged.");
    }

    const std::string ordinary = "protocol 772\nlet counter = 0\nrepeat 3\nlet counter = counter + 1\nendrepeat\nshow-any number {\"variable\":\"counter\"}\n";

    require(runner.run(7, 772, ordinary).starts_with("Script started"), "Ordinary workflows must support terminal value observation.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Completed && runner.snapshot().shown_values->at(6)->value == 3, "Show Any must observe current values at invocation completion without changing loop execution.");

    const std::string branch = "protocol 772\nstore result number 0\nif 0 == 1\nstore result number 99\nendif\nshow-any number {\"state\":\"result\",\"type\":\"number\"}\n";

    require(runner.run(7, 772, branch).starts_with("Script started"), "Show Any must preserve conditional execution.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Completed && runner.snapshot().shown_values->at(6)->value == 0, "An observer must never execute an unvisited branch to produce a value.");

    const std::string unavailable = "protocol 772\nshow-any number {\"operation\":\"divide\",\"inputs\":[1,0]}\n";

    require(runner.run(7, 772, unavailable).starts_with("Script started"), "Valid observer inputs may still be unavailable at runtime.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Completed && !runner.snapshot().shown_values->at(2)->error.empty(), "Observer failures must explain unavailable values without changing workflow results.");

    const std::string recorded_unavailable = "protocol 772\nevent-packet packet\nshow-any number {\"operation\":\"divide\",\"inputs\":[1,0]}\n";

    require(runner.run_recorded(recorded_unavailable, record, std::make_shared<m1tmc::ExperimentEventState>(), true).has_value(), "Unavailable observations must also support optional tracing.");

    context.restart();
    context.run();
    const auto failed_observation = runner.snapshot();
    const auto& shown_error = *failed_observation.shown_values->at(3);
    const auto& traced_error = failed_observation.trace->entries.back();

    require(
        failed_observation.phase == ExperimentPhase::Completed &&
        traced_error.kind == "show_any" &&
        !shown_error.error.empty() &&
        traced_error.error == shown_error.error &&
        traced_error.value == shown_error.value &&
        traced_error.truncated == shown_error.truncated,
        "An unavailable observation must retain the same diagnostic in its display and trace without failing execution."
    );

    std::string too_many;

    for (unsigned index = 0; index < 33; ++index) {
        too_many += "show-any number 1\n";
    }

    require(!m1tmc::parse_experiment_script(too_many), "Observation storage must remain bounded.");

    runner.run(7, 772, source, &input);
    runner.stop();
    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Stopped && !runner.snapshot().shown_values, "Stop must prevent late terminal observations.");

    input.state = std::make_shared<m1tmc::ExperimentEventState>();

    require(runner.run(7, 772, source, &input).starts_with("Script started"), "A fresh invocation must retain session checks.");

    ++session.protocol_generation;
    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Failed && !runner.snapshot().shown_values, "A changed generation must reject even a zero-step invocation safely.");
}

}

int main() {
    try {
        test_repeated_branches();
        test_branch_stop(false);
        test_branch_stop(true);
        test_failed_condition();
        test_recorded_inputs();
        test_recorded_values();
        test_show_any();
        std::puts("PASS: entered and skipped branch evidence, repeated occurrences, stop and reset");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
