// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"
#include "control/ExperimentFlow.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <boost/asio/post.hpp>

#include <algorithm>

namespace m1tmc::test::experiments {

void test_conditional_iteration() {
    using m1tmc::ExperimentPhase;
    using nlohmann::json;
    const json count{{"state", "count"}, {"type", "number"}};
    const json total{{"state", "total"}, {"type", "number"}};
    const auto operation = [](const string& name, const json& a, const json& b) {
        return json{{"operation", name}, {"inputs", json::array({a, b})}};
    };
    const string prefix = "packet slot c2s 52 0000\nstore count number 0\n";
    const string increment = "store count number " + operation("add", count, 1).dump() + "\n";
    const string loop = "while-input 64 " + operation("less", count, 20).dump() + "\n" + increment + "endwhile\n";
    const string send = "send slot\n";
    const string check = "if-input " + operation("equal", count, 20).dump() + "\nset slot slotId=5\nelse\nset slot slotId=6\nendif\n";
    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = "conditional-loop-session";
    session.protocol_generation = 3;
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);

            return sent.size();
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const auto execute = [&](const string& source) {
        context.restart();

        require(runner.run(7, 772, source).starts_with("Script started"), "Conditional loop fixtures must validate before execution.");

        context.run();
    };
    execute(prefix + loop + check + send);

    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.back().payload[1] == std::byte{5}, "While must reevaluate current typed state and support more than sixteen iterations before exiting to a condition.");

    execute(prefix + "while-input 32 false\nstore count number " + operation("divide", 1, 0).dump() + "\nendwhile\n" + send);

    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.back().payload[1] == std::byte{0}, "An initially false condition must skip the entire body, including operations that would fail.");

    const json item{{"iteration", "items"}, {"output", "item"}, {"type", "number"}};
    const string nested = "store total number 0\nforeach items number 2 [1,2]\nstore count number 0\nwhile-input 3 " + operation("less", count, 2).dump() +
                          "\nif-input " + operation("greater", item, 1).dump() + "\nstore total number " + operation("add", total, 1).dump() + "\nendif\n" + increment +
                          "endwhile\nendfor\nset-input slot slotId " + total.dump() + "\n";
    execute(prefix + nested + send);

    require(sent.back().payload[1] == std::byte{2}, "While inside For each must preserve the outer item, reevaluate inner state, and support nested If blocks.");

    execute(prefix + "store total number 0\nwhile-input 3 " + operation("less", count, 2).dump() + "\nforeach items number 2 [1,2]\nstore total number " +
            operation("add", total, item).dump() + "\nendfor\n" + increment + "endwhile\nset-input slot slotId " + total.dump() + "\n" + send);

    require(sent.back().payload[1] == std::byte{6}, "For each inside While must release its item scope and preserve the outer iteration counter.");

    execute(prefix + "repeat 2\nwhile-input 3 " + operation("less", count, 2).dump() + "\n" + increment + "endwhile\nendrepeat\nset-input slot slotId " +
            count.dump() + "\n" + send);

    require(sent.back().payload[1] == std::byte{2}, "Repeat expansion must preserve While boundaries and reevaluate updated state in each copied loop.");

    const auto before = sent.size();
    execute(prefix + "while-input 2 true\n" + increment + "endwhile\n" + send);

    require(
        runner.snapshot().phase == ExperimentPhase::Failed &&
        sent.size() == before &&
        runner.snapshot().source_line == 3 &&
        runner.snapshot().message.contains("iteration ceiling"),
        "A true condition at the ceiling must fail at the While node and prevent later sends."
    );

    const auto broken = operation("less", operation("divide", 1, operation("subtract", count, 1)), 10);
    execute(prefix + "while-input 3 " + broken.dump() + "\n" + increment + "endwhile\n" + send);

    require(
        runner.snapshot().phase == ExperimentPhase::Failed &&
        sent.size() == before &&
        runner.snapshot().source_line == 3 &&
        runner.snapshot().message.contains("Division by zero"),
        "Errors in a reevaluated condition must retain the header's source location and prevent later work."
    );

    const string large_loop = "while-input 1024 " + operation("less", count, 1024).dump() + "\n" + increment + "endwhile\n";

    require(!parse_experiment_script(prefix + large_loop + send), "Larger loops must require an explicit budget instead of changing existing defaults.");

    execute("budget 4096\n" + prefix + large_loop + send);

    require(runner.snapshot().phase == ExperimentPhase::Completed, "A configured invocation must execute 1024 reevaluated iterations through the same runner.");

    const auto after_large = sent.size();

    for (unsigned scenario = 0; scenario < 2; ++scenario) {
        context.restart();
        runner.run(7, 772, "budget 4096\n" + prefix + large_loop + send);

        for (unsigned step = 0; step < 5; ++step) {
            require(context.run_one() == 1, "Each conditional loop step must yield through the existing dispatcher.");
        }

        require(sent.size() == after_large && runner.snapshot().active(), "A loop backedge must not synchronously complete subsequent iterations.");

        if (scenario == 0) {
            boost::asio::post(context, [&] {
                runner.stop();
            });
        } else {
            ++session.protocol_generation;
        }

        context.run();

        require(!runner.snapshot().active_source_line && !runner.snapshot().failure_source_line, "Stop and session invalidation must not blame a workflow operation.");
        require(sent.size() == after_large && runner.snapshot().phase == (scenario == 0 ? ExperimentPhase::Stopped : ExperimentPhase::Failed), "Posted Stop and generation replacement must remain responsive between loop steps and prevent later sends.");
    }

    string boundary = prefix + "while-input 64 " + operation("less", count, 64).dump() + "\n" + increment + "endwhile\n";

    for (unsigned index = 0; index < 60; ++index) {
        boundary += "store count number 0\n";
    }

    require(parse_experiment_script(boundary + send).has_value() && !parse_experiment_script(boundary + "store count number 0\n" + send), "While accounting must include every condition check and backedge at the exact shared 256-step boundary.");

    execute(boundary + send);

    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.size() == after_large + 1, "A valid 256-step run must not hit a smaller arbitrary iteration limit.");

    const auto exact = "budget 257\n" + boundary + "store count number 0\n" + send;

    require(parse_experiment_script(exact)->execution_budget == 257, "The explicit budget must be distinct from the 256 stored-statement limit.");

    execute(exact);

    require(runner.snapshot().phase == ExperimentPhase::Completed, "An exact configured execution boundary must be shared by preflight and runtime checks.");

    for (const auto* value : {"0", "16385", "-1", "1.5", "2 extra"}) {
        require(!parse_experiment_script(string("budget ") + value + "\nsend c2s 52 0000"), "Invalid execution budgets must fail before a run starts.");
    }

    require(!parse_experiment_script("budget 300\nbudget 400\nsend c2s 52 0000") && !parse_experiment_script("send c2s 52 0000\nbudget 300"), "Budgets must be declared exactly once before executable commands.");
    require(parse_experiment_script("budget 16384\nsend c2s 52 0000")->execution_budget == m1tmc::MAXIMUM_SCRIPT_EXECUTION_BUDGET, "The maximum explicit budget must validate without allocating or executing that many steps.");
    require(!parse_experiment_script("budget 16384\n" + prefix + "foreach items number 1024 [1]\nsend slot\nendfor"), "Larger execution budgets must not relax the independent 64-send ceiling.");
    require(!parse_experiment_script("budget 16384\n" + prefix + "while-input 64 true\nwait 10000\nendwhile\n" + send), "Larger execution budgets must retain the 60-second scheduled-time ceiling.");

    for (const auto& invalid : {
        "while-input 0 true\nwait 1\nendwhile\n",
        "while-input 257 true\nwait 1\nendwhile\n",
        "while-input 2 1\nwait 1\nendwhile\n",
        "while-input 2 true\nif-input true\nendwhile\nendif\n",
        "while-input 64 true\nwhile-input 64 false\nwait 1\nendwhile\nendwhile\n",
        "while-input 6 true\nwait 10000\nendwhile\n",
        "while-input 65 true\nsend slot\nendwhile\n",
        "while-input 2 true\nstore local number 1\nendwhile\n",
        "while-input 2 true\nawait-packet local c2s 52 100\nendwhile\n"
    }) {
        require(!parse_experiment_script(prefix + invalid + send), "Invalid conditions, scopes, block nesting, step/send/duration budgets and unsupported declarations must fail preflight.");
    }
}

void test_collection_iteration() {
    using nlohmann::json;
    const auto list = [](std::initializer_list<json> values) {
        json result{{"collection", "empty"}, {"type", "list"}, {"valueType", "number"}, {"inputs", json::array()}};

        for (const auto& value : values) {
            result =
                json{{"collection", "append"}, {"type", "list"}, {"valueType", m1tmc::experiment_input_type(value)}, {"inputs", json::array({result, value})}};
        }

        return result;
    };
    const auto operation = [](const string& name, const json& a, const json& b) {
        return json{{"operation", name}, {"inputs", json::array({a, b})}};
    };
    const auto iteration = [](const string& name, const string& output) {
        return json{{"iteration", name}, {"output", output}, {"type", "number"}};
    };
    const json sum{{"state", "sum"}, {"type", "number"}};
    const auto item = iteration("items", "item");
    const auto index = iteration("items", "index");
    const string prefix = "packet slot c2s 52 0000\nstore sum number 0\n";
    const string suffix = "set-input slot slotId " + sum.dump() + "\nsend slot";
    const auto body = "if-input " + operation("greater", item, 1).dump() + "\nstore sum number " + operation("add", sum, item).dump() + "\nendif\nendfor\n";
    const auto program = prefix + "foreach items number 3 " + list({3, 2, 1}).dump() + "\n" + body + suffix;
    const auto compiled = parse_experiment_script(program);

    require(
        compiled &&
        compiled->steps.size() < 12 &&
        compiled->sends == 1,
        "For each must keep one native body and preserve bounded send accounting."
    );
    require(!parse_experiment_script(prefix + "foreach items number 2 " + list({1}).dump() + "\nif-input true\nendfor\nendif\n" + suffix), "Loop and conditional boundaries must nest correctly.");
    require(!parse_experiment_script(prefix + "foreach items number 1025 " + list({1}).dump() + "\nwait 1\nendfor\n" + suffix), "Per-loop item bounds must remain finite and validated.");
    require(!parse_experiment_script(prefix + "foreach items number 1 " + list({1}).dump() + "\nawait-packet local c2s 52 100\nendfor\n" + suffix), "Unsupported packet-input declarations inside a loop must fail preflight rather than leak stale captures across iterations.");
    require(!parse_experiment_script(program + "\nstore escaped number " + item.dump()), "Iteration values must not escape their lexical body.");
    require(!parse_experiment_script(prefix + "foreach items number 1 " + list({1}).dump() + "\nstore local number 1\nendfor\n" + suffix), "Possibly empty loops cannot initialize persistent variables.");
    require(!parse_experiment_script(prefix + "foreach items number 16 " + list({1}).dump() + "\nwait 4000\nendfor\n" + suffix), "Loop bounds must include every possible wait in the existing duration budget.");

    string too_many_sends = "foreach items number 16 " + list({1}).dump() + "\n";

    for (unsigned count = 0; count < 5; ++count) {
        too_many_sends += "send c2s 52 0000\n";
    }

    require(!parse_experiment_script(too_many_sends + "endfor"), "Loop bounds must preserve the 64-send limit before any traffic is queued.");

    const auto nested_limit = prefix + "foreach outer number 16 " + list({1}).dump() + "\nforeach inner number 16 " + list({1}).dump() + "\nwait 1\nendfor\nendfor\n" + suffix;

    require(!parse_experiment_script(nested_limit), "Nested loop bounds must share the 256-step budget.");

    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = events.identity();
    session.protocol_generation = 3;
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);

            return sent.size();
        },
        [](string) {
        },
        {}, {}, [&](auto) {
            return std::optional{session};
        });
    const auto execute = [&](const string& source) {
        context.restart();

        require(runner.run(7, 772, source).starts_with("Script started"), "The native iteration test must pass preflight.");

        context.run();
    };
    execute(program);

    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.back().payload[1] == std::byte{5}, "Every iteration must reevaluate its condition and accumulate the current item into run state.");

    const auto update = std::find_if(compiled->steps.begin(), compiled->steps.end(),
        [](const auto& step) {
            return step.action == m1tmc::ExperimentAction::Store && step.name == "sum" && step.line > 2;
        });

    require(update != compiled->steps.end(), "The iteration fixture must contain its conditional state update.");
    require(runner.snapshot().step_states[update - compiled->steps.begin()] == m1tmc::ExperimentStepState::Entered, "A later skipped branch must not erase evidence that an earlier iteration entered the same operation.");

    execute(prefix + "foreach items number 3 " + list({}).dump() + "\nstore sum number " + operation("divide", 1, 0).dump() + "\nendfor\n" + suffix);

    require(sent.back().payload[1] == std::byte{0}, "Empty lists must skip the entire body without evaluating its operations.");

    const json data{{"state", "data"}, {"type", "list"}};
    execute(prefix + "store data list " + list({1, 2, 3}).dump() + "\nforeach items number 3 " + data.dump() + "\nstore data list " + list({}).dump() +
            "\nstore sum number " + operation("add", sum, index).dump() + "\nendfor\n" + suffix);

    require(sent.back().payload[1] == std::byte{3}, "List mutation must not retarget the active snapshot, and indices must be zero-based and reevaluated.");

    execute(prefix + "foreach outer number 2 " + list({1, 2}).dump() + "\nforeach inner number 2 " + list({1, 2}).dump() + "\nstore sum number " +
            operation("add", sum, operation("add", iteration("outer", "index"), iteration("inner", "index"))).dump() + "\nendfor\nendfor\n" + suffix);

    require(sent.back().payload[1] == std::byte{4}, "Nested loops must retain independent snapshots and preserve outer iteration values.");

    const auto count = sent.size();
    execute(prefix + "foreach items number 2 " + list({1, 2, 3}).dump() + "\nstore sum number 8\nendfor\n" + suffix);

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed &&
        sent.size() == count &&
        runner.snapshot().message.find("item limit") != string::npos,
        "An oversized list must fail before executing any body operation or later send."
    );

    execute(prefix + "foreach items number 3 " + list({1, true}).dump() + "\nstore sum number 8\nendfor\n" + suffix);

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed &&
        sent.size() == count &&
        runner.snapshot().message.find("incompatible") != string::npos,
        "All element types must be checked before the first iteration."
    );

    execute(prefix + "foreach items number 3 " + list({1, 2, 3}).dump() + "\nstore sum number " +
            operation("divide", item, operation("subtract", 2, item)).dump() + "\nendfor\n" + suffix);

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed &&
        sent.size() == count &&
        runner.snapshot().source_line == 4 &&
        runner.snapshot().message.find("Division by zero") != string::npos,
        "An error in a later iteration must identify the body operation and prevent every later iteration and send."
    );

    const auto awaiting = prefix + "foreach items number 3 " + list({1, 2, 3}).dump() + "\nawait c2s 52 1000\nstore sum number " +
                          operation("add", sum, index).dump() + "\nendfor\n" + suffix;

    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        context.restart();
        runner.run(7, 772, awaiting);

        for (unsigned index = 0; index < (scenario == 0 ? 3U : 1U); ++index) {
            m1tmc::test::run_until(context, [&] {
                return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket;
            },
                "Each iteration must arm Await before receiving its observation.");

            require(runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket && runner.snapshot().active_source_line == runner.snapshot().source_line, "Each iteration must await a distinct future observation without blocking the dispatcher.");

            auto event = events.make_received_event({52, {std::byte{0}, std::byte{1}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
            event.protocol_generation = session.protocol_generation;
            runner.observer()(7, event);

            if (scenario == 1) {
                runner.stop();
            } else if (scenario == 2) {
                ++session.protocol_generation;
            }
        }

        context.restart();
        context.run();

        auto expected_phase = m1tmc::ExperimentPhase::Completed;

        if (scenario == 1) {
            expected_phase = m1tmc::ExperimentPhase::Stopped;
        } else if (scenario == 2) {
            expected_phase = m1tmc::ExperimentPhase::Failed;
        }

        require(
            sent.size() == count + 1 &&
            runner.snapshot().phase == expected_phase &&
            (scenario != 0 || sent.back().payload[1] == std::byte{3}),
            "Loop continuations must preserve packet ordering, Stop and session-generation cancellation."
        );
    }

    auto timed = awaiting;
    timed.replace(timed.find(" 1000\n"), 6, " 1\n");
    execute(timed);

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::TimedOut &&
        runner.snapshot().failure_source_line == runner.snapshot().source_line &&
        !runner.snapshot().active_source_line &&
        sent.size() == count + 1,
        "An Await timeout must clear the loop and prevent later iterations and sends."
    );

    const json packet{{"packet", "large"}};
    const auto append_packet = [&](const json& input) {
        return json{{"collection", "append"}, {"type", "list"}, {"valueType", "object"}, {"inputs", json::array({input, packet})}};
    };
    const auto retained = prefix + "await-packet large s2c 32767 1000\nstore data list " + append_packet(append_packet(list({}))).dump() +
                          "\nforeach records object 2 " + data.dump() + "\nwait 1\nendfor\n" + suffix;
    context.restart();
    runner.run(7, 772, retained);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    auto event =
        events.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, {772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient});
    event.protocol_generation = session.protocol_generation;
    runner.observer()(7, event);
    context.restart();
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed &&
        runner.snapshot().message.find("snapshot") != string::npos &&
        runner.snapshot().message.find("1 MiB") != string::npos &&
        sent.size() == count + 1,
        "Loop snapshots must share the same retained-input budget as state and packet values."
    );

    execute(program);

    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.size() == count + 2, "A later run must start without stale iteration frames or charged snapshot memory.");
}

void test_variable_scripts() {
    for (const auto& invalid : {
        "capture n slotId\nsend c2s 0xc -",
        "let n = missing + 1\nsend c2s 0xc -",
        "let 1bad = 2\nsend c2s 0xc -",
        "let n = (1\nsend c2s 0xc -",
        "set-value missing slotId 1\nsend c2s 0xc -"
    }) {
        require(!parse_experiment_script(invalid), "Invalid variable scripts must fail before execution.");
    }

    string many;

    for (int index = 0; index < 33; ++index) {
        many += "let v" + std::to_string(index) + " = 1\n";
    }

    require(!parse_experiment_script(many + "send c2s 0xc -"), "Variable count must be bounded.");

    ScriptFileFixture fixture;
    fixture.write("packet slot c2s 0x34 0000\n"
                  "await c2s 0x34 1000 slotId=5\n"
                  "capture original slotId\n"
                  "let next = original + 1\n"
                  "set-value slot slotId next\n"
                  "send slot\n"
                  "set slot slotId=2\n"
                  "send slot\n"
                  "set-value slot slotId original\n"
                  "send slot");
    boost::asio::io_context context;
    std::vector<unsigned> sent;
    ExperimentRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection) -> expected<uint64_t, string> {
            require(session == 7, "Runtime scripts must retain the selected session.");

            sent.push_back(std::to_integer<unsigned>(packet.payload[1]));

            return sent.size();
        },
        [](string) {
        });
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    runner.observer()(7, slot_event());
    context.run();

    require(sent == std::vector<unsigned>{6, 2, 5}, "Capture, arithmetic and mixed edits must affect sends in statement order.");

    for (const auto& expression : {"9", "1 / 0", "2.5"}) {
        fixture.write("packet slot c2s 0x34 0000\nlet n = " + string(expression) + "\nset-value slot slotId n\nsend slot");
        context.restart();
        runner.run(7, 772, fixture.source);
        context.run();

        require(sent.size() == 3 && runner.status().contains("failed at line"), "Range, division and type errors must stop sends.");
    }

    fixture.write("await c2s 0x34 1000\ncapture n missing\nsend c2s 0x34 0000");
    context.restart();
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");
    runner.observer()(7, slot_event());
    context.run();

    require(sent.size() == 3 && runner.status().contains("failed at line 2"), "Missing runtime fields must stop the script.");
}

void test_conditions_and_repeat_parser() {
    using m1tmc::evaluate_experiment_condition;
    const m1tmc::ExperimentVariables values{{"x", 5}};

    for (const auto& expression : {"x == 5", "x != 4", "x > 4", "x >= 5", "x < 6", "x <= 5", "(x + 1) * 2 == 12"}) {
        require(evaluate_experiment_condition(expression, values) == true, "Comparisons must evaluate arithmetic operands.");
    }

    for (const auto& expression : {"x == 4", "x != 5", "x < 5", "x > 5", "x <= 4", "x >= 6"}) {
        require(evaluate_experiment_condition(expression, values) == false, "False comparisons must remain false.");
    }

    for (const auto& expression : {"x", "x = 5", "x ! 5", "x == 5 == 5", "x && 5", "x < missing", "1/0 == 0"}) {
        require(!evaluate_experiment_condition(expression, values), "Invalid comparisons must fail.");
    }

    for (const auto& text : {
        "else",
        "endif",
        "endrepeat",
        "if 1 == 1",
        "repeat 2",
        "repeat 0\nendrepeat",
        "repeat 17\nendrepeat",
        "repeat x\nendrepeat",
        "repeat 2 extra\nendrepeat",
        "if 1 == 1\nelse\nelse\nendif",
        "if 1 == 1\nrepeat 2\nendif\nendrepeat",
        "if 1 == 1\nlet n = 1\nendif",
        "repeat 1\npacket slot c2s 0x34 0000\nendrepeat",
        "if 1 == 1\nendif extra"
    }) {
        require(!parse_experiment_script(string(text) + "\nsend c2s 0xc -"), "Invalid blocks and conditional declarations must fail.");
    }

    require(!parse_experiment_script("repeat 16\nrepeat 16\nsend c2s 0xc -\nendrepeat\nendrepeat"), "Expanded statements must be bounded.");
    require(!parse_experiment_script("repeat 16\nrepeat 5\nsend c2s 0xc -\nendrepeat\nendrepeat"), "Expanded sends must be bounded.");
    require(!parse_experiment_script("repeat 6\nwait 10000\nendrepeat\nsend c2s 0xc -"), "Expanded delays must be bounded.");

    const auto expanded = parse_experiment_script("repeat 2\nsend c2s 0xc -\nendrepeat");

    require(
        expanded &&
        expanded->sends == 2 &&
        expanded->steps[0].line == 2 &&
        expanded->steps[1].line == 2,
        "Repeated statements must preserve source line numbers."
    );

    string nested;

    for (int index = 0; index < 8; ++index) {
        nested += "repeat 16\n";
    }

    for (int index = 0; index < 8; ++index) {
        nested += "endrepeat\n";
    }

    require(parse_experiment_script(nested + "send c2s 0xc -").has_value(), "Empty nested repeat blocks must expand without exponential work.");
    require(!parse_experiment_script("repeat 1\n" + nested + "endrepeat\nsend c2s 0xc -"), "Combined block nesting must be bounded.");
    require(!parse_experiment_script("if 1 == 1\nawait c2s 52 1\nendif\ncapture n slotId\nsend c2s 0xc -"), "Capture after a conditional wait must be available on every path.");
    require(parse_experiment_script("if 1 == 1\nawait c2s 52 1\nelse\nawait c2s 52 1\nendif\ncapture n slotId\nsend c2s 0xc -").has_value(), "Waits in both branches must make capture available.");
}

void test_branch_execution() {
    ScriptFileFixture fixture;
    fixture.write("packet slot c2s 0x34 0000\n"
                  "let n = 0\n"
                  "repeat 3\n"
                  "let n = n + 1\n"
                  "if n == 2\n"
                  "set-value slot slotId n\n"
                  "else\n"
                  "if n < 2\n"
                  "set slot slotId=5\n"
                  "else\n"
                  "set slot slotId=7\n"
                  "endif\n"
                  "endif\n"
                  "send slot\n"
                  "endrepeat\n"
                  "if n == 0\n"
                  "let n = 1 / 0\n"
                  "send slot\n"
                  "endif");
    boost::asio::io_context context;
    std::vector<unsigned> sent;
    ExperimentRunner runner(
        context,
        [&](uint64_t, const MinecraftPacket& packet, PacketDirection) -> expected<uint64_t, string> {
            sent.push_back(std::to_integer<unsigned>(packet.payload[1]));

            return sent.size();
        },
        [](string) {
        });
    const auto start = runner.run(7, 772, fixture.source);

    require(start.contains("started"), "Control-flow script must validate.");

    context.run();

    require(sent == std::vector<unsigned>{5, 2, 7} && runner.status().contains("completed"), "Nested branches must select one path and repeat must reevaluate variables.");

    fixture.write("if 1 / 0 == 2\nsend c2s 0x34 0000\nendif");
    context.restart();
    runner.run(7, 772, fixture.source);
    context.run();

    require(sent.size() == 3 && runner.status().contains("failed at line 1"), "Condition evaluation errors must stop execution.");

    fixture.write("repeat 16\nsend c2s 0x34 0000\nendrepeat");
    context.restart();
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return sent.size() > 3;
    },
        "The repeated script must queue its first send before Stop.");
    runner.stop();
    context.restart();
    context.run();

    require(sent.size() == 4, "Stop must cancel remaining repeated sends.");
}

void test_branch_await() {
    ScriptFileFixture fixture;
    fixture.write("let n = 0\n"
                  "if 1 == 0\n"
                  "await c2s 0x34 1\n"
                  "else\n"
                  "await c2s 0x34 1000\n"
                  "capture n slotId\n"
                  "endif\n"
                  "if n == 5\n"
                  "send c2s 0x34 0000\n"
                  "endif");
    boost::asio::io_context context;
    unsigned sends = 0;
    ExperimentRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
        return ++sends;
    },
        [](string) {
        });
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket;
    },
        "The selected branch must arm Await before its observation.");

    require(runner.status().contains("waiting at line 5"), "Only the selected branch may arm an await.");

    runner.observer()(7, slot_event());
    context.run();

    require(sends == 1 && runner.status().contains("completed"), "A matched branch must resume at its correct continuation.");
}

}
