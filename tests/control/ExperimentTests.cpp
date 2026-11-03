// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentFlow.hpp"
#include "control/ExperimentRunner.hpp"
#include "control/ExperimentValue.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <boost/asio/post.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::ExperimentRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::parse_experiment_script;
using m1tmc::ReplacementCompletion;
using std::expected;
using std::string;
using std::string_view;
using std::uint64_t;

struct ScriptFileFixture {
    string source;
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("m1tmc-experiment-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".m1t");

    ~ScriptFileFixture() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    void write(string_view content) {
        source = content;
        std::ofstream output(path);
        output << content;
    }
};

void test_parser() {
    const auto parsed = parse_experiment_script("\n send c2s 0x34 0005\r\nwait 25\nsend s2c 0x0a 0300\n");

    require(parsed && parsed->sends == 2 && parsed->duration_ms == 225 && parsed->steps[0].line == 2,
        "Scripts must preserve line numbers and account for send spacing.");

    for (const auto& invalid : {
             "",
             "wait 1",
             "wait 0\nsend c2s 1 -",
             "wait 10001\nsend c2s 1 -",
             "send c2s 0x34 0009",
             "sessions",
             "send c2s 0x34 0000\nexec echo test",
             "send 2 c2s 0x34 0000",
             "send c2s 1 -\nwait 1 extra",
         }) {
        require(!parse_experiment_script(invalid), "Invalid scripts must fail before execution.");
    }
    string sends;
    for (int index = 0; index < 65; ++index) {
        sends += "send c2s 0xc -\n";
    }

    require(!parse_experiment_script(sends), "Send count must be bounded.");

    string steps = "send c2s 0xc -\n";
    for (int index = 0; index < 256; ++index) {
        steps += "wait 1\n";
    }

    require(!parse_experiment_script(steps), "Step count must be bounded.");
    require(!parse_experiment_script("send c2s 0xc -\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000"),
        "Total scheduled duration must include send spacing.");
    require(!parse_experiment_script(string(65537, ' ')), "Script bytes must be bounded.");
    require(!parse_experiment_script("send c2s 1 " + string(8192, '0')), "Line length must be bounded.");

    const string call = "javascript result {\"function\":\"inputs => ({value: inputs.n + 1})\",\"inputs\":{\"n\":\"2\"},\"output\":\"value\"}\n";
    const auto mixed = parse_experiment_script(call + "set-value missing slotId result\nsend c2s 0x34 0000");
    require(!mixed, "JavaScript variables must not bypass existing packet-template checks.");
    const auto numeric = parse_experiment_script(call + "packet slot c2s 0x34 0000\nset-value slot slotId result\nsend slot");
    require(numeric && numeric->steps.front().action == m1tmc::ExperimentAction::JavaScript && numeric->steps.front().javascript->inputs.at("n") == "2" &&
            numeric->duration_ms == m1tmc::SCRIPT_JAVASCRIPT_TIMEOUT_MS + m1tmc::SCRIPT_SEND_SPACING_MS,
        "JavaScript calls must bind declared inputs and outputs and contribute their finite timeout budget without executing.");
    require(!parse_experiment_script(call + call + "send c2s 0x34 0000"), "Duplicate call variables and expanded repeated calls must fail before execution.");
    require(!parse_experiment_script(
                "javascript result {\"function\":\"() => ({value: 1})\",\"inputs\":{\"n\":\"missing\"},\"output\":\"value\"}\nsend c2s 0x34 0000"),
        "Uninitialized JavaScript inputs must fail before execution.");
}

void test_local_execution() {
    boost::asio::io_context context;
    unsigned network_accesses = 0;
    ExperimentRunner runner(
        context,
        [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            ++network_accesses;
            return 1;
        },
        {}, {}, {},
        [&](auto) -> std::optional<m1tmc::SessionSnapshot> {
            ++network_accesses;
            return {};
        });
    for (const auto protocol : {47, 769, m1tmc::default_protocol_version()}) {
        auto source = "protocol " + std::to_string(protocol) + "\nshow-any number {\"operation\":\"add\",\"inputs\":[20,22]}\n";
        require(!m1tmc::experiment_requires_session(*parse_experiment_script(source)) && runner.run(0, protocol, source).contains("started locally"),
            "Native calculations must be accepted without a connection or session reader for supported protocols.");
        source.clear();
        context.restart();
        context.run();
        const auto result = runner.snapshot();
        require(result.phase == m1tmc::ExperimentPhase::Completed && result.session == 0 && result.shown_values->begin()->second->value == 42 &&
                network_accesses == 0,
            "Local execution must compute its immutable source without accessing network callbacks or fabricating a session.");
    }
    for (const auto& source : {"protocol 772\nsend c2s 0x7fff -\n", "protocol 772\nevent-packet packet\nshow-any number 1\n",
             "protocol 772\nawait c2s 0x7fff 10\nsend c2s 0x7fff -\n", "protocol 772\nif 1 == 0\nsend c2s 0x7fff -\nendif\n"}) {
        const auto parsed = parse_experiment_script(source);
        const auto run = runner.snapshot().run_id;
        require(parsed && m1tmc::experiment_requires_session(*parsed) && runner.run(0, 772, source).contains("compatible Minecraft connection") &&
                runner.snapshot().run_id == run,
            "Every network operation, including an unvisited branch, must be rejected before local execution starts.");
    }
    const string cancellable = "protocol 772\nwait 1\nshow-any number 42\n";
    m1tmc::ExecutionPermission permission = std::make_shared<std::atomic<bool>>(false);
    require(runner.run(0, 772, cancellable, nullptr, permission).contains("cancelled before acceptance"),
        "Revoking execution permission before a queued request is accepted must prevent even a local script from starting.");
    permission = std::make_shared<std::atomic<bool>>(true);
    require(runner.run(0, 772, cancellable, nullptr, permission).contains("started locally"),
        "Ordinary scripts must use the same explicit execution permission as forwarding workflows.");
    context.restart();
    context.poll_one();
    permission->store(false);
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && network_accesses == 0,
        "Revocation between engine turns must stop later script steps without accessing a Minecraft session.");
    const string delayed = "protocol 772\nlet counter = 42\nwait 1000\nshow-any number {\"variable\":\"counter\"}\n";
    require(runner.run(0, 772, delayed).contains("started locally"), "A local delayed calculation must remain cancellable.");
    context.restart();
    m1tmc::test::run_until(context, [&] { return runner.snapshot().active_source_line != 0; },
        "The local calculation must reach its delay before testing unrelated session closure.");
    runner.closed_observer()(7);
    require(runner.snapshot().active(), "Closing an unrelated Minecraft connection must not stop local execution.");
    require(runner.stop() == "Local calculation stopped.", "Stop must identify the local run honestly.");
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && network_accesses == 0,
        "Cancelled local work must not produce late values or network actions.");
}

void test_packet_event_state() {
    using nlohmann::json;
    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = events.identity();
    session.protocol_generation = 3;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> { return ++sends; }, {}, {}, {}, [&](auto) { return std::optional{session}; });
    const string source = "protocol 772\nevent-packet packet\ninitialize-state count number 0\n"
                          "store count number {\"operation\":\"add\",\"inputs\":[{\"state\":\"count\",\"type\":\"number\"},1]}\n"
                          "store id number {\"get\":\"/id\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";
    require(parse_experiment_script(source).has_value(), "Observation-only handlers must validate without a send or a future Await.");
    runner.run(7, 772, source);
    require(runner.snapshot().run_id == 0, "Manual execution without an actual event must fail before acceptance.");
    m1tmc::ExperimentEventInvocation input{std::make_shared<m1tmc::ExperimentEventState>(),
        events.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer})};
    input.packet.protocol_generation = 3;
    for (unsigned count = 1; count <= 2; ++count) {
        const auto before = runner.snapshot().run_id;
        runner.run(7, 772, source, &input);
        require(runner.snapshot().run_id == before + 1 && runner.snapshot().active(),
            "Each accepted invocation must receive an independent finite execution identity.");
        context.restart();
        context.run();
        const auto view = runner.snapshot();
        require(view.phase == m1tmc::ExperimentPhase::Completed && view.session_values && view.session_values->at("state:count").at("value") == count &&
                view.session_values->at("state:id").at("value") == 52 && sends == 0,
            "Session state must commit native updates across event invocations while packet inputs remain ephemeral.");
    }
    auto injected = input;
    injected.packet = events.make_injected_event({52, {std::byte{0}, std::byte{1}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
    injected.packet.protocol_generation = 3;
    const auto before = runner.snapshot().run_id;
    runner.run(7, 772, source, &injected);
    require(runner.snapshot().run_id == before, "The real event source's injection provenance must fail the invocation boundary.");
    auto lost = input;
    lost.state = std::make_shared<m1tmc::ExperimentEventState>();
    lost.packet.dropped_events_before = 1;
    runner.run(7, 772, source, &lost);
    require(!lost.state->available() && runner.snapshot().run_id == before,
        "Reported input loss must invalidate the event-state lifetime before any invocation is accepted.");
    runner.closed_observer()(7);
    require(!input.state->available(), "Session closure must invalidate state even between completed invocations.");
    runner.run(7, 772, source, &input);
    require(runner.snapshot().run_id == before, "A closed scope must not resume on an old packet.");
    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    runner.stop();
    context.restart();
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && !input.state->available(),
        "Stop must cancel accepted pending steps and invalidate their session-state scope.");
    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    ++session.protocol_generation;
    context.restart();
    context.run();
    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(), "A generation change must fail before committing event state.");
    session.protocol_generation = 3;
    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto committed = runner.snapshot().session_values;
    runner.run(7, 772, source, &input);
    context.restart();
    for (unsigned step = 0; step < 3; ++step) {
        require(context.run_one() == 1, "The retained-state fixture must advance each native step before completion.");
    }
    require(runner.snapshot().active(), "State changes must remain uncommitted until the completion boundary.");
    input.state->invalidate();
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().session_values == committed &&
            committed->at("state:count").at("value") == 1,
        "Disarm immediately before completion must preserve the last immutable commit and reject later steps and state commits.");
    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto cached_run = runner.snapshot().run_id;
    runner.run(7, 772, source + "store extra number 1\n", &input);
    require(runner.snapshot().run_id == cached_run && !input.state->available(),
        "A cached event program must never permit a different reviewed source to reuse retained state.");
    for (const auto* forbidden : {"send c2s 52 0000", "await c2s 52 1000", "packet original c2s 52 0000"}) {
        require(!parse_experiment_script(source + forbidden),
            "Packet handlers must reject all unsupported transmission and Await operations during whole-script preflight.");
    }
}

void test_handshake_packet_handlers() {
    using m1tmc::ProtocolState;
    for (unsigned variant = 0; variant < 7; ++variant) {
        boost::asio::io_context context;
        m1tmc::PlayPacketEventSource events;
        m1tmc::SessionSnapshot session{7, variant == 1 ? ProtocolState::Login : ProtocolState::Status, 772, false, false};
        session.identity = events.identity();
        session.protocol_generation = 1;
        unsigned sends = 0;
        ExperimentRunner runner(
            context, [&](auto, const auto&, auto) -> expected<uint64_t, string> { return ++sends; }, {}, {}, {}, [&](auto) { return std::optional{session}; });
        const auto packet = *m1tmc::decode_minecraft_packet(
            *m1tmc::encode_handshake_packet({772, "example", 25565, variant == 1 ? m1tmc::HandshakeIntent::Login : m1tmc::HandshakeIntent::Status}));
        m1tmc::ExperimentEventInvocation input{std::make_shared<m1tmc::ExperimentEventState>(),
            events.make_received_event(packet, {772, ProtocolState::Handshake, PacketDirection::ClientToServer})};
        input.packet.protocol_generation = 0;
        const string source = "protocol 772\nevent-packet packet\n"
                              "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n";
        runner.run(7, 772, source, &input);
        require(runner.snapshot().run_id == 1, "An owned Handshake packet must be accepted after the same live session advances once to Status or Login.");
        switch (variant) {
            case 0:
            case 1:
                break;
            case 2:
                runner.stop();
                break;
            case 3:
                input.state->invalidate();
                break;
            case 4:
                runner.closed_observer()(7);
                break;
            case 5:
                session.identity = "replacement";
                break;
            case 6:
                ++session.protocol_generation;
                break;
        }
        context.run();
        const auto view = runner.snapshot();
        if (variant <= 1) {
            require(view.phase == m1tmc::ExperimentPhase::Completed && view.session_values && view.session_values->at("state:state").at("value") == "handshake",
                "Native values must retain the observed Handshake state rather than substituting its successor state.");
        } else {
            require(!view.session_values && !input.state->available() && !view.active(),
                "Stop, Disarm, close, replacement and further generation changes must prevent stale observation commits.");
        }
        require(sends == 0, "The owned-observation exception must never send packets.");
    }
}

void test_owned_login_packet_handlers() {
    using m1tmc::ProtocolState;
    for (unsigned variant = 0; variant < 6; ++variant) {
        boost::asio::io_context context;
        m1tmc::PlayPacketEventSource events;
        const auto protocol = variant == 1 ? 47 : 772;
        m1tmc::SessionSnapshot session{7, variant == 1 ? ProtocolState::Play : ProtocolState::Configuration, protocol, false, false};
        session.identity = events.identity();
        session.protocol_generation = 2;
        ExperimentRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional{session}; });
        m1tmc::ExperimentEventInvocation input{std::make_shared<m1tmc::ExperimentEventState>(),
            events.make_received_event({127, {std::byte{9}}}, {protocol, ProtocolState::Login, PacketDirection::ServerToClient})};
        input.packet.protocol_generation = 1;
        const string source = "protocol " + std::to_string(protocol) +
            "\nevent-packet packet\n"
            "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n";
        runner.run(7, protocol, source, &input);
        require(runner.snapshot().run_id == 1, "Owned Login packets must be accepted in the immediate live Configuration or legacy Play successor.");
        if (variant == 2) {
            input.state->invalidate();
        } else if (variant == 3) {
            runner.closed_observer()(7);
        } else if (variant == 4) {
            ++session.protocol_generation;
        } else if (variant == 5) {
            runner.stop();
        }
        context.run();
        if (variant < 2) {
            require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && runner.snapshot().session_values->at("state:state").at("value") == "login",
                "Deferred native processing must retain the Login packet's original state.");
        } else {
            require(!runner.snapshot().active() && !runner.snapshot().session_values && !input.state->available(),
                "Stop, Disarm, disconnect and incompatible later generations must prevent stale Login commits.");
        }
    }
}

void test_configuration_packet_handlers() {
    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Configuration, 772, false, false};
    session.identity = events.identity();
    session.protocol_generation = 3;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> { return ++sends; }, {}, {}, {}, [&](auto) { return std::optional{session}; });
    const string source = "protocol 772\nevent-packet packet\n"
                          "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n"
                          "store first number {\"get\":\"/payload/0\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";
    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        m1tmc::ExperimentEventInvocation input{
            std::make_shared<m1tmc::ExperimentEventState>(), events.make_received_event({32767, {std::byte{9}}}, {772, session.state, direction})};
        input.packet.protocol_generation = 3;
        const auto before = runner.snapshot().run_id;
        runner.run(7, 772, source, &input);
        require(runner.snapshot().run_id == before + 1, "Configuration events must be executable without encrypted Play readiness.");
        context.restart();
        context.run();
        const auto view = runner.snapshot();
        require(view.phase == m1tmc::ExperimentPhase::Completed && view.session_values->at("state:state").at("value") == "configuration" &&
                view.session_values->at("state:first").at("value") == 9 && sends == 0,
            "Non-Play event handlers must execute real native metadata/raw access without forwarding operations.");
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        session.state = m1tmc::ProtocolState::Play;
        ++session.protocol_generation;
        context.restart();
        context.run();
        require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(),
            "A state transition must prevent stale Configuration state commits.");
        session.state = m1tmc::ProtocolState::Configuration;
        session.protocol_generation = 3;
        const auto accepted = runner.snapshot().run_id;
        runner.run(7, 772, "protocol 772\nsend c2s 52 0000\n", &input);
        require(runner.snapshot().run_id == accepted && sends == 0, "The non-Play exception must never permit transmission scripts.");
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        input.packet.original.context.state = m1tmc::ProtocolState::Login;
        runner.run(7, 772, source, &input);
        require(runner.snapshot().run_id == accepted, "A wrong-state packet must never enter a Configuration handler.");
        session.state = m1tmc::ProtocolState::Login;
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        context.restart();
        context.run();
        require(runner.snapshot().run_id == accepted + 1 && runner.snapshot().phase == m1tmc::ExperimentPhase::Completed &&
                runner.snapshot().session_values->at("state:state").at("value") == "login",
            "Unknown Login layouts must now support observation-only native metadata and raw access.");
        session.state = m1tmc::ProtocolState::Configuration;
        input.packet.original.context.state = session.state;
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        runner.closed_observer()(7);
        context.restart();
        context.run();
        require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(),
            "Disconnect must cancel Configuration work and invalidate retained state.");
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        runner.stop();
        context.restart();
        context.run();
        require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && !input.state->available() && sends == 0,
            "Stop must cancel Configuration invocations without forwarding traffic or committing state.");
    }
}

void test_native_inputs() {
    using m1tmc::evaluate_experiment_input;
    using nlohmann::json;
    const auto operation = [](const string& name, const json& a, const json& b) {
        return json{{"operation", name}, {"inputs", json::array({a, b})}};
    };
    require(evaluate_experiment_input(operation("multiply", operation("add", 2, 3), 4), {}).value() == 20,
        "Native arithmetic must preserve actual numeric values.");
    require(evaluate_experiment_input(operation("equal", "ready", "ready"), {}).value() == true, "Native string comparison must not coerce values.");
    require(evaluate_experiment_input(operation("and", true, false), {}).value() == false, "Native boolean operations must preserve boolean types.");
    require(!evaluate_experiment_input(operation("equal", 1, true), {}), "Comparison must reject mismatched types.");
    require(!evaluate_experiment_input(operation("divide", 1, 0), {}), "Division by zero must fail explicitly.");
    require(!evaluate_experiment_input(operation("multiply", 9007199254740991.0, 2), {}), "Native arithmetic must enforce existing numeric limits.");
    const json bytes{{"bytes", json::array({0, 128, 255, 3})}};
    const json suffix{{"bytes", json::array({4, 0})}};
    const auto range = [](const string& operation, const json& arguments) {
        return json{{"collection", operation}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", arguments}};
    };
    const auto slice = range("slice", json::array({bytes, 1, 2}));
    require(evaluate_experiment_input(slice, {}).value() == json::array({128, 255}),
        "Byte slices must use exact zero-based offset and length without string conversions.");
    const auto joined = operation("concat", slice, suffix);
    require(evaluate_experiment_input(joined, {}).value() == json::array({128, 255, 4, 0}),
        "Byte concatenation must preserve binary values including zero and high bits.");
    const auto replaced = range("replace", json::array({bytes, 1, 2, suffix}));
    require(evaluate_experiment_input(replaced, {}).value() == json::array({0, 4, 0, 3}),
        "Range replacement must preserve bytes before and after the selected range.");
    const json empty{{"bytes", json::array()}};
    require(evaluate_experiment_input(range("replace", json::array({bytes, 4, 0, suffix})), {}).value() == json::array({0, 128, 255, 3, 4, 0}),
        "An empty end range must support insertion.");
    require(evaluate_experiment_input(range("replace", json::array({bytes, 0, 4, empty})), {}).value().empty(),
        "Replacing the complete range with empty Bytes must delete it.");
    require(evaluate_experiment_input(range("slice", json::array({bytes, 4, 0})), {}).value().empty(), "An empty slice at the end must be valid.");
    for (const auto& arguments : {json::array({bytes, -1, 1}), json::array({bytes, 0.5, 1}), json::array({bytes, 3, 2}), json::array({bytes, 5, 0})}) {
        require(
            !evaluate_experiment_input(range("slice", arguments), {}), "Invalid offsets, fractional indices and overrunning byte ranges must fail explicitly.");
    }
    require(!evaluate_experiment_input(json{{"bytes", json::array({256})}}, {}) && !evaluate_experiment_input(json{{"bytes", json::array({1.5})}}, {}),
        "Byte literals must reject out-of-range and floating-point elements.");
    const json full{{"bytes", json(std::vector<unsigned>(m1tmc::MAXIMUM_NATIVE_BYTE_VALUE_BYTES, 255))}};
    require(evaluate_experiment_input(full, {}).has_value() && !evaluate_experiment_input(operation("concat", full, suffix), {}),
        "The exact 4 KiB byte boundary must be usable without permitting oversized intermediates.");
    require(!evaluate_experiment_input(range("replace", json::array({full, 0, 0, suffix})), {}), "Range insertion must enforce the same byte result budget.");
    require(!evaluate_experiment_input(range("replace", json::array({bytes, 0, 1, "x"})), {}), "Byte replacement must reject text instead of coercing it.");
    const auto convert = [](const string& name, const json& value) {
        return json{{"operation", name}, {"inputs", json::array({value})}};
    };
    require(evaluate_experiment_input(convert("to_number", "-12.5e1"), {}).value() == -125,
        "Explicit numeric conversion must support complete signed decimal and exponent notation.");
    require(evaluate_experiment_input(convert("to_string", -12.5), {}).value() == "-12.5", "Number conversion must produce a readable decimal string.");
    require(evaluate_experiment_input(convert("to_string", true), {}).value() == "true", "Boolean string conversion must preserve its meaning.");
    require(evaluate_experiment_input(convert("to_boolean", "false"), {}).value() == false, "The string false must not become a truthy boolean.");
    require(evaluate_experiment_input(convert("to_boolean", convert("to_string", true)), {}).value() == true,
        "Primitive conversions must compose without implicit coercion.");
    for (const auto& text : {"", " 5", "5 ", "5x", "0x10", "+5", "NaN", "inf", "1e999", "9007199254740992"}) {
        require(
            !evaluate_experiment_input(convert("to_number", text), {}), "Incomplete, non-decimal, nonfinite and out-of-budget numeric conversions must fail.");
    }
    require(!evaluate_experiment_input(convert("to_boolean", "True"), {}) && !evaluate_experiment_input(convert("to_boolean", "1"), {}),
        "Boolean conversions must require exact lowercase true or false.");
    require(!evaluate_experiment_input(convert("to_number", true), {}) && !evaluate_experiment_input(convert("to_string", json::array()), {}),
        "Unsupported conversions must not silently stringify structured data or coerce booleans to numbers.");
    require(!evaluate_experiment_input(operation("to_number", "5", "6"), {}), "Unary conversion arity must be enforced.");
    require(evaluate_experiment_input(convert("to_number", "not observed yet"), {}, true).value() == 0,
        "Preflight must validate conversion types without parsing placeholder values.");
    require(evaluate_experiment_input(operation("concat", "slot: ", convert("to_string", 5)), {}).value() == "slot: 5",
        "Concatenation must compose native values without JavaScript.");
    require(evaluate_experiment_input(operation("contains", "Minecraft café", "café"), {}).value() == true, "Substring matching must preserve UTF-8 bytes.");
    require(evaluate_experiment_input(operation("contains", "slot", "Slot"), {}).value() == false &&
            evaluate_experiment_input(operation("contains", "slot", ""), {}).value() == true,
        "Contains must be case-sensitive and accept an empty search string.");
    require(evaluate_experiment_input(operation("concat", string(4095, 'x'), "y"), {}).value().get<string>().size() == 4096,
        "Concatenation must accept the exact string-size boundary.");
    require(!evaluate_experiment_input(operation("concat", string(4096, 'x'), "y"), {}), "Concatenation must fail rather than truncate oversized strings.");
    require(!evaluate_experiment_input(operation("contains", "5", 5), {}), "String operations must reject incompatible inputs.");
    require(!evaluate_experiment_input(json{{"variable", "missing"}}, {}), "Missing dynamic values must not become zero.");
    const auto literal = json::array({1, true, "hello", -2.5});
    require(evaluate_experiment_input(literal, {}).value() == literal && evaluate_experiment_input(literal, {}, true).value() == literal,
        "Scalar-list literals must preserve order, exact types and values in execution and preflight.");
    require(evaluate_experiment_input(json::array(), {}).value().empty(), "Empty list literals must be valid values.");
    auto bounded = json::array();
    for (std::size_t index = 0; index < m1tmc::MAXIMUM_COLLECTION_ENTRIES; ++index) {
        bounded.push_back(index);
    }
    require(evaluate_experiment_input(bounded, {}).has_value(),
        "A flat literal must obey the collection bound without exhausting the expression-operation budget.");
    bounded.push_back(0);
    require(!evaluate_experiment_input(bounded, {}), "Oversized literals must retain the existing collection limit.");
    for (const auto& invalid : {json::array({nullptr}), json::array({json::object()}), json::array({json::array({1})}), json::array({operation("add", 1, 2)}),
             json::array({string(4097, 'x')}), json::array({9007199254740992.0})}) {
        require(!evaluate_experiment_input(invalid, {}),
            "List literals must reject unsupported nested values, expression objects and invalid scalars without evaluating them.");
    }
    json deep = 1;
    for (unsigned depth = 0; depth < 18; ++depth) {
        deep = operation("add", deep, 1);
    }
    require(!evaluate_experiment_input(deep, {}), "Native expression nesting must be bounded.");
    require(!parse_experiment_script("if-input 1\nsend c2s 52 0000\nendif"), "Conditions must require booleans.");
    require(!parse_experiment_script("if-input true\nsend c2s 52 0000"), "Native conditionals must retain matching-block validation.");
    require(!parse_experiment_script("packet slot c2s 52 0000\nset-input slot slotId true\nsend slot"),
        "Packet numeric input types must be checked before execution.");
    const auto division = operation("divide", 1, 0).dump();
    const auto source = "packet slot c2s 52 0000\nset-input slot slotId " + division + "\nsend slot";
    require(parse_experiment_script(source).has_value(), "Validation must not evaluate runtime arithmetic.");
    boost::asio::io_context context;
    unsigned sends = 0;
    m1tmc::SessionSnapshot session{1, m1tmc::ProtocolState::Play, 772, true, true};
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> { return ++sends; }, [](string) {}, {}, {},
        [&](auto) { return std::optional{session}; });
    runner.run(1, 772, source);
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().message.find("Division by zero") != string::npos && sends == 0,
        "Native runtime errors must stop before subsequent sends.");
    const auto bad_conversion = "packet slot c2s 52 0000\nset-input slot slotId " + convert("to_number", "not a number").dump() + "\nsend slot";
    require(parse_experiment_script(bad_conversion).has_value(), "Runtime conversion failure must not make a structurally valid script uneditable.");
    context.restart();
    runner.run(1, 772, bad_conversion);
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().message.find("Number conversion") != string::npos && sends == 0,
        "Failed conversion must identify the error and prevent subsequent actions.");
}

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
        {}, {}, {}, [&](auto) { return std::optional{session}; });
    const auto execute = [&](const string& source) {
        context.restart();
        require(runner.run(7, 772, source).starts_with("Script started"), "Conditional loop fixtures must validate before execution.");
        context.run();
    };
    execute(prefix + loop + check + send);
    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.back().payload[1] == std::byte{5},
        "While must reevaluate current typed state and support more than sixteen iterations before exiting to a condition.");
    execute(prefix + "while-input 32 false\nstore count number " + operation("divide", 1, 0).dump() + "\nendwhile\n" + send);
    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.back().payload[1] == std::byte{0},
        "An initially false condition must skip the entire body, including operations that would fail.");
    const json item{{"iteration", "items"}, {"output", "item"}, {"type", "number"}};
    const string nested = "store total number 0\nforeach items number 2 [1,2]\nstore count number 0\nwhile-input 3 " + operation("less", count, 2).dump() +
        "\nif-input " + operation("greater", item, 1).dump() + "\nstore total number " + operation("add", total, 1).dump() + "\nendif\n" + increment +
        "endwhile\nendfor\nset-input slot slotId " + total.dump() + "\n";
    execute(prefix + nested + send);
    require(
        sent.back().payload[1] == std::byte{2}, "While inside For each must preserve the outer item, reevaluate inner state, and support nested If blocks.");
    execute(prefix + "store total number 0\nwhile-input 3 " + operation("less", count, 2).dump() + "\nforeach items number 2 [1,2]\nstore total number " +
        operation("add", total, item).dump() + "\nendfor\n" + increment + "endwhile\nset-input slot slotId " + total.dump() + "\n" + send);
    require(sent.back().payload[1] == std::byte{6}, "For each inside While must release its item scope and preserve the outer iteration counter.");
    execute(prefix + "repeat 2\nwhile-input 3 " + operation("less", count, 2).dump() + "\n" + increment + "endwhile\nendrepeat\nset-input slot slotId " +
        count.dump() + "\n" + send);
    require(sent.back().payload[1] == std::byte{2}, "Repeat expansion must preserve While boundaries and reevaluate updated state in each copied loop.");
    const auto before = sent.size();
    execute(prefix + "while-input 2 true\n" + increment + "endwhile\n" + send);
    require(runner.snapshot().phase == ExperimentPhase::Failed && sent.size() == before && runner.snapshot().source_line == 3 &&
            runner.snapshot().message.contains("iteration ceiling"),
        "A true condition at the ceiling must fail at the While node and prevent later sends.");
    const auto broken = operation("less", operation("divide", 1, operation("subtract", count, 1)), 10);
    execute(prefix + "while-input 3 " + broken.dump() + "\n" + increment + "endwhile\n" + send);
    require(runner.snapshot().phase == ExperimentPhase::Failed && sent.size() == before && runner.snapshot().source_line == 3 &&
            runner.snapshot().message.contains("Division by zero"),
        "Errors in a reevaluated condition must retain the header's source location and prevent later work.");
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
            boost::asio::post(context, [&] { runner.stop(); });
        } else {
            ++session.protocol_generation;
        }
        context.run();
        require(!runner.snapshot().active_source_line && !runner.snapshot().failure_source_line,
            "Stop and session invalidation must not blame a workflow operation.");
        require(sent.size() == after_large && runner.snapshot().phase == (scenario == 0 ? ExperimentPhase::Stopped : ExperimentPhase::Failed),
            "Posted Stop and generation replacement must remain responsive between loop steps and prevent later sends.");
    }
    string boundary = prefix + "while-input 64 " + operation("less", count, 64).dump() + "\n" + increment + "endwhile\n";
    for (unsigned index = 0; index < 60; ++index) {
        boundary += "store count number 0\n";
    }
    require(parse_experiment_script(boundary + send).has_value() && !parse_experiment_script(boundary + "store count number 0\n" + send),
        "While accounting must include every condition check and backedge at the exact shared 256-step boundary.");
    execute(boundary + send);
    require(runner.snapshot().phase == ExperimentPhase::Completed && sent.size() == after_large + 1,
        "A valid 256-step run must not hit a smaller arbitrary iteration limit.");
    const auto exact = "budget 257\n" + boundary + "store count number 0\n" + send;
    require(parse_experiment_script(exact)->execution_budget == 257, "The explicit budget must be distinct from the 256 stored-statement limit.");
    execute(exact);
    require(runner.snapshot().phase == ExperimentPhase::Completed, "An exact configured execution boundary must be shared by preflight and runtime checks.");
    for (const auto* value : {"0", "16385", "-1", "1.5", "2 extra"}) {
        require(!parse_experiment_script(string("budget ") + value + "\nsend c2s 52 0000"), "Invalid execution budgets must fail before a run starts.");
    }
    require(!parse_experiment_script("budget 300\nbudget 400\nsend c2s 52 0000") && !parse_experiment_script("send c2s 52 0000\nbudget 300"),
        "Budgets must be declared exactly once before executable commands.");
    require(parse_experiment_script("budget 16384\nsend c2s 52 0000")->execution_budget == m1tmc::MAXIMUM_SCRIPT_EXECUTION_BUDGET,
        "The maximum explicit budget must validate without allocating or executing that many steps.");
    require(!parse_experiment_script("budget 16384\n" + prefix + "foreach items number 1024 [1]\nsend slot\nendfor"),
        "Larger execution budgets must not relax the independent 64-send ceiling.");
    require(!parse_experiment_script("budget 16384\n" + prefix + "while-input 64 true\nwait 10000\nendwhile\n" + send),
        "Larger execution budgets must retain the 60-second scheduled-time ceiling.");
    for (const auto& invalid : {"while-input 0 true\nwait 1\nendwhile\n", "while-input 257 true\nwait 1\nendwhile\n", "while-input 2 1\nwait 1\nendwhile\n",
             "while-input 2 true\nif-input true\nendwhile\nendif\n", "while-input 64 true\nwhile-input 64 false\nwait 1\nendwhile\nendwhile\n",
             "while-input 6 true\nwait 10000\nendwhile\n", "while-input 65 true\nsend slot\nendwhile\n", "while-input 2 true\nstore local number 1\nendwhile\n",
             "while-input 2 true\nawait-packet local c2s 52 100\nendwhile\n"}) {
        require(!parse_experiment_script(prefix + invalid + send),
            "Invalid conditions, scopes, block nesting, step/send/duration budgets and unsupported declarations must fail preflight.");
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
    require(compiled && compiled->steps.size() < 12 && compiled->sends == 1, "For each must keep one native body and preserve bounded send accounting.");
    require(!parse_experiment_script(prefix + "foreach items number 2 " + list({1}).dump() + "\nif-input true\nendfor\nendif\n" + suffix),
        "Loop and conditional boundaries must nest correctly.");
    require(!parse_experiment_script(prefix + "foreach items number 1025 " + list({1}).dump() + "\nwait 1\nendfor\n" + suffix),
        "Per-loop item bounds must remain finite and validated.");
    require(!parse_experiment_script(prefix + "foreach items number 1 " + list({1}).dump() + "\nawait-packet local c2s 52 100\nendfor\n" + suffix),
        "Unsupported packet-input declarations inside a loop must fail preflight rather than leak stale captures across iterations.");
    require(!parse_experiment_script(program + "\nstore escaped number " + item.dump()), "Iteration values must not escape their lexical body.");
    require(!parse_experiment_script(prefix + "foreach items number 1 " + list({1}).dump() + "\nstore local number 1\nendfor\n" + suffix),
        "Possibly empty loops cannot initialize persistent variables.");
    require(!parse_experiment_script(prefix + "foreach items number 16 " + list({1}).dump() + "\nwait 4000\nendfor\n" + suffix),
        "Loop bounds must include every possible wait in the existing duration budget.");
    string too_many_sends = "foreach items number 16 " + list({1}).dump() + "\n";
    for (unsigned count = 0; count < 5; ++count) {
        too_many_sends += "send c2s 52 0000\n";
    }
    require(!parse_experiment_script(too_many_sends + "endfor"), "Loop bounds must preserve the 64-send limit before any traffic is queued.");
    const auto nested_limit =
        prefix + "foreach outer number 16 " + list({1}).dump() + "\nforeach inner number 16 " + list({1}).dump() + "\nwait 1\nendfor\nendfor\n" + suffix;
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
        [](string) {}, {}, {}, [&](auto) { return std::optional{session}; });
    const auto execute = [&](const string& source) {
        context.restart();
        require(runner.run(7, 772, source).starts_with("Script started"), "The native iteration test must pass preflight.");
        context.run();
    };
    execute(program);
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.back().payload[1] == std::byte{5},
        "Every iteration must reevaluate its condition and accumulate the current item into run state.");
    const auto update = std::find_if(compiled->steps.begin(), compiled->steps.end(),
        [](const auto& step) { return step.action == m1tmc::ExperimentAction::Store && step.name == "sum" && step.line > 2; });
    require(update != compiled->steps.end(), "The iteration fixture must contain its conditional state update.");
    require(runner.snapshot().step_states[update - compiled->steps.begin()] == m1tmc::ExperimentStepState::Entered,
        "A later skipped branch must not erase evidence that an earlier iteration entered the same operation.");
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
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && sent.size() == count && runner.snapshot().message.find("item limit") != string::npos,
        "An oversized list must fail before executing any body operation or later send.");
    execute(prefix + "foreach items number 3 " + list({1, true}).dump() + "\nstore sum number 8\nendfor\n" + suffix);
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && sent.size() == count && runner.snapshot().message.find("incompatible") != string::npos,
        "All element types must be checked before the first iteration.");
    execute(prefix + "foreach items number 3 " + list({1, 2, 3}).dump() + "\nstore sum number " +
        operation("divide", item, operation("subtract", 2, item)).dump() + "\nendfor\n" + suffix);
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && sent.size() == count && runner.snapshot().source_line == 4 &&
            runner.snapshot().message.find("Division by zero") != string::npos,
        "An error in a later iteration must identify the body operation and prevent every later iteration and send.");
    const auto awaiting = prefix + "foreach items number 3 " + list({1, 2, 3}).dump() + "\nawait c2s 52 1000\nstore sum number " +
        operation("add", sum, index).dump() + "\nendfor\n" + suffix;
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        context.restart();
        runner.run(7, 772, awaiting);
        for (unsigned index = 0; index < (scenario == 0 ? 3U : 1U); ++index) {
            m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
                "Each iteration must arm Await before receiving its observation.");
            require(runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket && runner.snapshot().active_source_line == runner.snapshot().source_line,
                "Each iteration must await a distinct future observation without blocking the dispatcher.");
            const auto event =
                events.make_received_event({52, {std::byte{0}, std::byte{1}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
            runner.observer()(7, event);
            if (scenario == 1) {
                runner.stop();
            } else if (scenario == 2) {
                ++session.protocol_generation;
            }
        }
        context.restart();
        context.run();
        require(sent.size() == count + 1 &&
                (scenario == 0 ? runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.back().payload[1] == std::byte{3}
                               : runner.snapshot().phase == (scenario == 1 ? m1tmc::ExperimentPhase::Stopped : m1tmc::ExperimentPhase::Failed)),
            "Loop continuations must preserve packet ordering, Stop and session-generation cancellation.");
    }
    auto timed = awaiting;
    timed.replace(timed.find(" 1000\n"), 6, " 1\n");
    execute(timed);
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::TimedOut && runner.snapshot().failure_source_line == runner.snapshot().source_line &&
            !runner.snapshot().active_source_line && sent.size() == count + 1,
        "An Await timeout must clear the loop and prevent later iterations and sends.");
    const json packet{{"packet", "large"}};
    const auto append_packet = [&](const json& input) {
        return json{{"collection", "append"}, {"type", "list"}, {"valueType", "object"}, {"inputs", json::array({input, packet})}};
    };
    const auto retained = prefix + "await-packet large s2c 32767 1000\nstore data list " + append_packet(append_packet(list({}))).dump() +
        "\nforeach records object 2 " + data.dump() + "\nwait 1\nendfor\n" + suffix;
    context.restart();
    runner.run(7, 772, retained);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");
    auto event =
        events.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, {772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient});
    event.protocol_generation = session.protocol_generation;
    runner.observer()(7, event);
    context.restart();
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().message.find("snapshot") != string::npos &&
            runner.snapshot().message.find("1 MiB") != string::npos && sent.size() == count + 1,
        "Loop snapshots must share the same retained-input budget as state and packet values.");
    execute(program);
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.size() == count + 2,
        "A later run must start without stale iteration frames or charged snapshot memory.");
}

void test_structured_state() {
    using m1tmc::evaluate_experiment_input;
    using nlohmann::json;
    const auto collection = [](const string& operation, const string& type, const string& value_type, const json& arguments) {
        return json{{"collection", operation}, {"type", type}, {"valueType", value_type}, {"inputs", arguments}};
    };
    const auto empty_list = collection("empty", "list", "number", json::array());
    const auto empty_object = collection("empty", "object", "number", json::array());
    const auto list = collection("append", "list", "string", json::array({empty_list, "hello"}));
    const auto object = collection("put", "object", "list", json::array({empty_object, "items", list}));
    require(evaluate_experiment_input(object, {}).value() == json{{"items", json::array({"hello"})}},
        "Native collections must preserve nested values without JavaScript or coercion.");
    const auto lookup = collection("lookup", "object", "list", json::array({object, "items"}));
    require(evaluate_experiment_input(collection("length", "list", "number", json::array({lookup})), {}).value() == 1,
        "Nested collection lookup and length must compose.");
    const auto updated = collection("put", "list", "boolean", json::array({list, 0, true}));
    require(evaluate_experiment_input(updated, {}).value() == json::array({true}), "List updates must retain element types.");
    require(evaluate_experiment_input(list, {}).value() == json::array({"hello"}), "Collection updates must not mutate their sources.");
    require(!evaluate_experiment_input(collection("lookup", "object", "number", json::array({object, "missing"})), {}),
        "Missing object properties must fail rather than invent a value.");
    require(!evaluate_experiment_input(collection("lookup", "object", "string", json::array({object, "items"})), {}), "Lookup result types must be checked.");
    require(
        !evaluate_experiment_input(collection("put", "list", "number", json::array({list, 1, 3})), {}), "List updates must not silently fill missing indices.");
    require(!evaluate_experiment_input(collection("lookup", "list", "string", json::array({list, -1})), {}), "Negative indices must fail explicitly.");
    require(!evaluate_experiment_input(collection("lookup", "list", "string", json::array({list, 0.5})), {}), "Fractional indices must fail explicitly.");
    const auto wrong = collection("append", "list", "number", json::array({list, true}));
    require(!evaluate_experiment_input(wrong, {}), "Collection values must match declared element ports.");
    m1tmc::ExperimentInputs inputs{{"full", json::array()}};
    for (unsigned index = 0; index < 1024; ++index) {
        inputs["full"].push_back("item");
    }
    require(!evaluate_experiment_input(collection("append", "list", "number", json::array({json{{"packet", "full"}}, 1})), {}, false, inputs),
        "List growth must respect its finite entry limit.");
    inputs["large"] = json::array();
    for (unsigned index = 0; index < 256; ++index) {
        inputs["large"].push_back(string(4096, 'x'));
    }
    require(!evaluate_experiment_input(collection("append", "list", "number", json::array({json{{"packet", "large"}}, 1})), {}, false, inputs),
        "Collection results must respect the byte budget as well as their entry limit.");
    string too_many;
    for (unsigned index = 0; index < 33; ++index) {
        too_many += "store value" + std::to_string(index) + " boolean false\n";
    }
    require(!parse_experiment_script(too_many + "send c2s 52 0000"), "Run variable declarations must respect the shared input-count limit.");
    const json state{{"state", "saved"}, {"type", "list"}};
    require(!parse_experiment_script("store saved list " + state.dump() + "\nsend c2s 52 0000"),
        "A variable must be initialized before it can be read, including its own initializer.");
    require(!parse_experiment_script("if-input true\nstore saved list " + empty_list.dump() + "\nendif\nsend c2s 52 0000"),
        "Conditional initialization must not create possibly missing run variables.");
    require(!parse_experiment_script("store saved list " + empty_list.dump() + "\nstore saved bytes " + empty_list.dump() + "\nsend c2s 52 0000"),
        "Lists and byte arrays must retain distinct variable declarations even when both are empty.");
    const auto read_wrong = json{{"state", "saved"}, {"type", "bytes"}};
    require(!parse_experiment_script("store saved list " + empty_list.dump() + "\nstore other bytes " + read_wrong.dump() + "\nsend c2s 52 0000"),
        "Get variable must use the initialized variable's exact declared type.");
    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);
            return sent.size();
        },
        [](string) {}, {}, {}, [&](auto) { return std::optional{session}; });
    const auto append = collection("append", "list", "number", json::array({state, 6}));
    const auto read = collection("lookup", "list", "number", json::array({state, 0}));
    const auto program = "packet slot c2s 52 0000\nstore saved list " + empty_list.dump() + "\nstore saved list " + append.dump() + "\nset-input slot slotId " +
        read.dump() + "\nsend slot";
    require(runner.run(7, 772, program).find("Script started") != string::npos, "Run-local state must pass the existing runner's preflight checks.");
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.size() == 1 && sent[0].payload[1] == std::byte{6},
        "Set and Get must execute in order and feed actual packet actions.");
    context.restart();
    const json record{{"state", "record"}, {"type", "object"}};
    const auto with_list = collection("put", "object", "list", json::array({record, "items", state}));
    const auto read_list = collection("lookup", "object", "list", json::array({record, "items"}));
    const auto first_item = collection("lookup", "list", "number", json::array({read_list, 0}));
    const auto object_program = "packet slot c2s 52 0000\nstore saved list " + empty_list.dump() + "\nstore saved list " + append.dump() +
        "\nstore record object " + empty_object.dump() + "\nstore record object " + with_list.dump() +
        "\nstore ready boolean false\nif-input true\nstore ready boolean true\nendif\nstore label string \"ready\"" +
        "\nif-input {\"state\":\"ready\",\"type\":\"boolean\"}\nset-input slot slotId " + first_item.dump() + "\nsend slot\nendif";
    runner.run(7, 772, object_program);
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.size() == 2 && sent.back().payload[1] == std::byte{6},
        "Object properties, nested lists, string and boolean state, and conditional updates must execute through the same runner.");
    context.restart();
    const auto missing = collection("lookup", "list", "number", json::array({state, 1}));
    runner.run(7, 772, "store saved list " + empty_list.dump() + "\nlet-input n " + missing.dump() + "\nsend c2s 52 0000");
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && sent.size() == 2,
        "A new run must not inherit the previous run's collection, and missing runtime values must prevent later sends.");
}

void test_packet_input_values() {
    using m1tmc::evaluate_experiment_input;
    using m1tmc::experiment_packet_value;
    using nlohmann::json;
    const json recorded_position{{"position", {3.0, 68.0, 0.0}}, {"session", "9007199254740993"}, {"localPlayer", false}};
    const auto snapshot = evaluate_experiment_input({{"object", recorded_position}}, {});
    require(snapshot && *snapshot == recorded_position,
        "Read-only object constants must preserve typed coordinates and exact identity strings without interpreting their contents as expressions.");
    const auto literal_nested = evaluate_experiment_input({{"object", {{"nested", {{"variable", "counter"}}}}}}, {});
    require(literal_nested && literal_nested->at("nested").at("variable") == "counter" &&
            !evaluate_experiment_input({{"object", {{"oversized", string(4097, 'x')}}}}, {}),
        "Nested recorded objects must remain literal data while preserving the existing scalar limits.");
    m1tmc::PlayPacketEventSource source;
    const m1tmc::PacketContext c2s{772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::PacketContext s2c{772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    auto event = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, c2s);
    event.protocol_generation = 3;
    event.sequence = 9007199254740993ULL;
    const auto value = experiment_packet_value(event);
    require(value && value->at("id") == 52 && value->at("direction") == "c2s" && value->at("state") == "play" && value->at("sessionId") == source.identity() &&
            value->at("sequence") == "9007199254740993" && value->at("protocolGeneration") == "3",
        "Owned packet values must preserve context and large identities without numeric precision loss.");
    require(value->at("fields").at("slotId") == 5 && value->at("payload") == json::array({0, 5}),
        "Decoded values and zero-based raw payload bytes must reference the same original payload, excluding the packet ID.");
    const m1tmc::ExperimentInputs inputs{{"first", *value}};
    const json read{{"get", "/fields/slotId"}, {"type", "number"}, {"input", {{"packet", "first"}}}};
    require(evaluate_experiment_input(read, {}, false, inputs).value() == 5, "Read value must extract a real typed packet field.");
    const json payload_read{{"get", "/payload"}, {"type", "bytes"}, {"input", {{"packet", "first"}}}};
    auto selected_payload = evaluate_experiment_input(payload_read, {}, false, inputs);
    require(selected_payload && *selected_payload == json::array({0, 5}), "Packet reads must return the exact selected bytes.");
    (*selected_payload)[1] = 9;
    require(inputs.at("first").at("payload")[1] == 5, "Editing a returned value must not mutate the immutable packet input.");
    auto unbound = read;
    unbound["input"]["packet"] = "absent";
    require(!evaluate_experiment_input(unbound, {}, false, inputs) && !evaluate_experiment_input(unbound, {}, true, inputs),
        "Direct packet reads must preserve missing-input checks during execution and validation.");
    unbound["input"]["packet"] = "invalid name";
    require(!evaluate_experiment_input(unbound, {}, false, inputs), "Direct packet reads must preserve input-name validation.");
    json nested_read{{"packet", "first"}};
    for (unsigned depth = 0; depth < 16; ++depth) {
        nested_read = json{{"get", "/fields"}, {"type", "object"}, {"input", std::move(nested_read)}};
    }
    require(evaluate_experiment_input(nested_read, {}, true, inputs).has_value(), "A packet reference at the expression depth limit must remain valid.");
    nested_read = json{{"get", "/fields"}, {"type", "object"}, {"input", std::move(nested_read)}};
    require(!evaluate_experiment_input(nested_read, {}, true, inputs), "Borrowing a packet input must not bypass the shared expression depth limit.");
    const json mixed{{"operation", "not_equal"}, {"inputs", json::array({json{{"packet", "first"}}, "text"})}};
    require(!evaluate_experiment_input(mixed, {}, false, inputs),
        "Native comparisons must reject packet objects rather than treating unsupported types as strings.");
    auto missing = read;
    missing["get"] = "/fields/missing";
    require(!evaluate_experiment_input(missing, {}, false, inputs), "Missing fields must fail instead of becoming zero.");
    missing = read;
    missing["type"] = "boolean";
    require(!evaluate_experiment_input(missing, {}, false, inputs), "Wrong field types must fail without coercion.");
    missing["get"] = "/payload/2";
    missing["type"] = "number";
    require(!evaluate_experiment_input(missing, {}, false, inputs), "Raw byte indices must be range checked.");
    event.original.payload[1] = std::byte{2};
    require(inputs.at("first").at("fields").at("slotId") == 5, "Retained input values must own their packet bytes and decoded values.");
    const string text(100, 'x');
    std::vector<std::byte> text_payload{std::byte{100}};
    for (const auto character : text) {
        text_payload.push_back(static_cast<std::byte>(character));
    }
    const auto string_value = experiment_packet_value(source.make_received_event({0x2f, text_payload}, c2s));
    require(string_value && string_value->at("fields").at("name") == text, "Text fields must use complete decoded bytes, never the truncated display preview.");
    std::vector<std::byte> position;
    for (const auto coordinate : {1.25, -64.5, 12.0}) {
        m1tmc::test::append_big_endian(position, std::bit_cast<std::uint64_t>(coordinate), 8);
    }
    position.push_back(std::byte{3});
    const auto nested = experiment_packet_value(source.make_received_event({0x1d, position}, c2s));
    require(nested && nested->at("fields").at("y") == -64.5 && nested->at("fields").at("flags.onGround") == true,
        "Nested boolean fields and floating-point values must retain native types.");
    const auto unknown = experiment_packet_value(source.make_received_event({0x7fff, {std::byte{6}}}, s2c));
    require(unknown && unknown->at("direction") == "s2c" && unknown->at("decodeStatus") == "unknown" && unknown->at("fields").empty() &&
            unknown->at("payload").at(0) == 6,
        "Unknown clientbound packets must retain raw bytes without inventing fields.");
    const auto malformed = experiment_packet_value(source.make_received_event({52, {std::byte{0}}}, c2s));
    require(malformed && malformed->at("decodeStatus") == "malformed" && malformed->at("fields").empty(),
        "Malformed structures must never expose plausible decoded values.");
    const auto partial = experiment_packet_value(source.make_received_event({0x46, {std::byte{0x81}, std::byte{1}}}, s2c));
    require(partial && partial->at("decodeStatus") == "partial" && partial->at("fields").empty(),
        "Incomplete structures must remain explicitly unavailable for field reads.");
    const m1tmc::PacketContext status{772, m1tmc::ProtocolState::Status, PacketDirection::ServerToClient};
    const auto response = experiment_packet_value(source.make_received_event({0, m1tmc::test::encode_minecraft_string("{\"online\":3}")}, status));
    require(response && response->at("fields").at("response_json") == "{\"online\":3}",
        "Status response fields must contain the full exact string, not a parsed or truncated approximation.");
    const auto large_response = experiment_packet_value(source.make_received_event({0, m1tmc::test::encode_minecraft_string(string(4097, 'x'))}, status));
    require(large_response && large_response->at("decodeStatus") == "complete" && !large_response->at("fields").contains("response_json") &&
            large_response->at("unavailableFields").contains("response_json") && large_response->at("payload").size() > 4097,
        "Valid strings beyond the value budget must retain raw access and an explicit unavailable reason.");
    std::vector<std::byte> large_ping;
    m1tmc::test::append_big_endian(large_ping, 9007199254740993ULL, 8);
    const auto ping = experiment_packet_value(source.make_received_event({1, large_ping}, status));
    require(ping && ping->at("decodeStatus") == "complete" && !ping->at("fields").contains("payload") && ping->at("unavailableFields").contains("payload"),
        "Ping integers outside the exact visual number range must never be rounded into fabricated values.");
    const m1tmc::PacketContext login{772, m1tmc::ProtocolState::Login, PacketDirection::ServerToClient};
    const auto threshold = experiment_packet_value(source.make_received_event({3, {std::byte{8}}}, login));
    require(threshold && threshold->at("fields").at("threshold") == 8 && threshold->at("payload").at(0) == 8,
        "Login compression values and raw bytes must use the same original observation.");
    const auto invalid_threshold = experiment_packet_value(source.make_received_event({3, {std::byte{0x80}}}, login));
    require(invalid_threshold && invalid_threshold->at("decodeStatus") == "malformed" && invalid_threshold->at("fields").empty() &&
            invalid_threshold->at("payload").at(0) == 128,
        "Malformed Login layouts must preserve raw bytes without exposing any fields.");
    const m1tmc::PacketContext configuration{772, m1tmc::ProtocolState::Configuration, PacketDirection::ServerToClient};
    auto custom_payload = m1tmc::test::encode_minecraft_string("minecraft:brand");
    const auto data_offset = custom_payload.size();
    custom_payload.insert(custom_payload.end(), {std::byte{0}, std::byte{255}, std::byte{128}, std::byte{7}});
    auto custom_event = source.make_received_event({*m1tmc::get_configuration_custom_payload_identifier(configuration), custom_payload}, configuration);
    custom_event.protocol_generation = 9;
    const auto custom = experiment_packet_value(custom_event);
    require(custom && custom->at("decodeStatus") == "complete" && custom->at("fields").at("channel") == "minecraft:brand" &&
            custom->at("fields").at("data") == json::array({0, 255, 128, 7}) && custom->at("payload").at(data_offset + 1) == 255 &&
            custom->at("state") == "configuration" && custom->at("direction") == "s2c" && custom->at("protocolVersion") == 772 &&
            custom->at("protocolGeneration") == "9" && custom->at("sessionId") == source.identity(),
        "Configuration values must expose the exact opaque body, channel and original metadata without invoking Play plugin decoders.");
    custom_event.original.payload.assign(custom_payload.size(), std::byte{42});
    require(custom->at("fields").at("data").at(1) == 255 && custom->at("payload").at(data_offset + 1) == 255,
        "Retained fields and raw bytes must own their data independently of the event buffer.");
    custom_payload.resize(data_offset);
    const auto empty_custom = experiment_packet_value(source.make_received_event({1, custom_payload}, configuration));
    require(empty_custom && empty_custom->at("fields").at("data") == json::array(), "Empty Configuration bodies must remain typed bytes.");
    const auto invalid_custom = experiment_packet_value(source.make_received_event({1, {std::byte{2}, std::byte{0xc0}, std::byte{0x80}}}, configuration));
    require(invalid_custom && invalid_custom->at("decodeStatus") == "malformed" && invalid_custom->at("fields").empty() &&
            invalid_custom->at("payload") == json::array({2, 192, 128}),
        "Malformed Configuration input must preserve raw access without false-positive fields.");
    const auto read_source = read.dump();
    require(!parse_experiment_script("let-input n " + read_source + "\nawait-packet first c2s 52 100\nsend c2s 52 0000"),
        "Reads before their named Await must fail preflight.");
    require(!parse_experiment_script("if 1 == 1\nawait-packet first c2s 52 100\nendif\nsend c2s 52 0000"),
        "Unsupported conditional packet declarations must fail before any execution.");
    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner(
        context,
        [&](auto, const auto& packet, auto) -> expected<uint64_t, string> {
            sent.push_back(packet);
            return sent.size();
        },
        [](string) {}, {}, {}, [&](auto) { return std::optional{session}; });
    const json second{{"get", "/payload/0"}, {"type", "number"}, {"input", {{"packet", "later"}}}};
    const json sum{{"operation", "add"}, {"inputs", json::array({read, second})}};
    const auto program =
        "packet output c2s 52 0000\nawait-packet first c2s 52 1000\nawait-packet later s2c 32767 1000\nset-input output slotId " + sum.dump() + "\nsend output";
    runner.run(7, 772, program);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");
    auto first = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, c2s);
    first.protocol_generation = 3;
    runner.observer()(7, first);
    context.restart();
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket && runner.snapshot().source_line == 3;
    }, "The later named Await must arm before the next observation.");
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket, "A later Await must remain a distinct future observation.");
    auto later = source.make_received_event({32767, {std::byte{1}}}, s2c);
    later.protocol_generation = 3;
    runner.observer()(7, later);
    first.original.payload.clear();
    later.original.payload.clear();
    context.restart();
    context.run();
    require(sent.size() == 1 && sent[0].payload == std::vector<std::byte>{std::byte{0}, std::byte{6}},
        "Named packet values must remain immutable and independently accessible after a later Await.");
    string bounded;
    for (unsigned index = 0; index < 5; ++index) {
        bounded += "await-packet input" + std::to_string(index) + " s2c 32767 1000\n";
    }
    bounded += "send c2s 52 0000";
    context.restart();
    runner.run(7, 772, bounded);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");
    for (unsigned index = 0; index < 5 && runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; ++index) {
        auto large = source.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, s2c);
        large.protocol_generation = 3;
        runner.observer()(7, large);
        m1tmc::test::run_until(context, [&] {
            return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket || !runner.snapshot().active();
        }, "Packet retention must reach the next Await or finish before the deadline.");
    }
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().message.find("1 MiB") != string::npos && sent.size() == 1,
        "Packet-value retention must fail explicitly at its shared budget without sending or queueing later work.");
    string replacement = "await-packet first s2c 32767 1000\n";
    for (unsigned index = 0; index < 8; ++index) {
        replacement += "store saved object {\"packet\":\"first\"}\n";
    }
    replacement += "send c2s 52 0000";
    context.restart();
    runner.run(7, 772, replacement);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");
    auto retained = source.make_received_event({32767, std::vector<std::byte>(65536, std::byte{255})}, s2c);
    retained.protocol_generation = 3;
    runner.observer()(7, retained);
    context.restart();
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && sent.size() == 2,
        "Replacing the same run variable must release its previous retained budget instead of accumulating it.");
    context.restart();
    runner.run(7, 772,
        "await-packet first s2c 32767 1000\nstore a object {\"packet\":\"first\"}\nstore b object {\"packet\":\"first\"}\nstore c object {\"packet\":\"first\"}\nsend c2s 52 0000");
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");
    runner.observer()(7, retained);
    context.restart();
    context.run();
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && runner.snapshot().message.find("1 MiB") != string::npos && sent.size() == 2,
        "Packet snapshots and state copies must share one bounded retention budget.");
}

void test_templates() {
    const auto script = parse_experiment_script("packet slot c2s 0x34 0000\nset slot slotId=5\nsend slot\nwait 1\nset slot slotId=0\nsend slot\n");

    require(script && script->steps.size() == 6 && script->sends == 2, "Template declarations and edits must retain their runtime order.");
    require(script->steps[2].packet.payload[1] == std::byte{5} && script->steps[5].packet.payload[1] == std::byte{0},
        "Each send must retain its own template snapshot.");
    require(script->steps[2].line == 3 && script->steps[5].line == 6, "Compiled sends must retain source line numbers.");

    const auto text = parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"hello = world\"\nsend title");

    require(text && text->steps[2].packet.payload[0] == std::byte{13} && text->steps[2].packet.payload.size() == 14,
        "String expressions must retain spaces and equals signs and rebuild lengths.");

    const auto nbt = parse_experiment_script("packet message s2c 0x1c 08000161\nset message reason.value=\"\\u0000\"\nsend message");

    require(nbt && nbt->steps[2].packet.payload == std::vector<std::byte>{std::byte{8}, std::byte{0}, std::byte{2}, std::byte{0xc0}, std::byte{0x80}},
        "Templates must reuse validated NBT field encoders.");

    for (const auto& invalid : {
             "send missing",
             "set missing slotId=5",
             "packet slot c2s 0x34 0000\npacket slot c2s 0x34 0001\nsend slot",
             "packet 1bad c2s 0x34 0000\nsend 1bad",
             "packet c2s c2s 0x34 0000\nsend c2s",
             "packet slot c2s 0x34 0000\nset slot slotId=9\nsend slot",
             "packet slot c2s 0x34 0000\nsend slot\nset slot absent=1",
             "packet opaque c2s 0x7fff 00\nset opaque x=2\nsend opaque",
             "packet slot c2s 0x34 0000",
         }) {
        require(!parse_experiment_script(invalid), "Invalid template operations must reject the entire script.");
    }

    require(!parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"" + string(5000, 'x') + "\"\nsend title"),
        "Edits must preserve the 4 KiB script packet limit.");

    string many;
    for (int index = 0; index < 33; ++index) {
        many += "packet p" + std::to_string(index) + " c2s 0xc -\n";
    }
    many += "send p0";

    require(!parse_experiment_script(many), "Template count must be bounded.");

    string large;
    string unicode;
    for (int index = 0; index < 600; ++index) {
        unicode += "\xf0\x9f\x98\x80";
    }
    for (int index = 0; index < 19; ++index) {
        large += "packet p" + std::to_string(index) + " s2c 0x1c 080000\nset p" + std::to_string(index) + " reason.value=\"" + unicode + "\"\n";
    }
    large += "send p0";
    const auto oversized = parse_experiment_script(large);

    require(large.size() < 65536 && !oversized && oversized.error().contains("Template payloads"),
        "Aggregate template bytes must be bounded even when NBT encoding expands Unicode.");
}

void test_await_parser() {
    const auto script = parse_experiment_script("await c2s 0x34 100 slotId=5\nsend c2s 0x34 0000");

    require(script && script->duration_ms == 200 && script->steps[0].await_ms == 100 && script->steps[0].condition == "slotId=5",
        "Await must preserve filters and budget its maximum timeout.");
    require(parse_experiment_script("await s2c 0x7fff 1\nsend c2s 0xc -").has_value(), "Opaque packet IDs must support unconditional waits.");

    for (const auto& invalid : {
             "await c2s 52 0",
             "await c2s 52 10001",
             "await c2s 52",
             "await bad 52 1",
             "await c2s bad 1",
             "await c2s 52 1 slotId",
             "await c2s 52 1 slotId=",
         }) {
        require(!parse_experiment_script(string(invalid) + "\nsend c2s 0xc -"), "Invalid await syntax must fail.");
    }

    require(!parse_experiment_script("await c2s 52 10000\n"
                                     "await c2s 52 10000\n"
                                     "await c2s 52 10000\n"
                                     "await c2s 52 10000\n"
                                     "wait 10000\n"
                                     "wait 10000\n"
                                     "send c2s 0xc -"),
        "Timeouts and waits must share the duration limit.");
}

m1tmc::PlayPacketEvent slot_event() {
    m1tmc::PlayPacketEvent event;
    event.sequence = 123;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    event.original.identifier = 52;
    event.original.payload = {std::byte{0}, std::byte{5}};
    return event;
}

void test_await_matching() {
    ScriptFileFixture fixture;
    fixture.write("await c2s 0x34 1000 slotId=5\nawait c2s 0x34 1000\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {});
    auto observe = runner.observer();
    runner.run(7, 772, fixture.source);
    observe(7, slot_event());
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before delivering the next observation.");

    require(runner.status().contains("waiting at line 1"), "Packets before arming must not be retained as matches.");

    observe(8, slot_event());
    for (int type = 0; type < 10; ++type) {
        auto event = slot_event();
        if (type == 0) {
            event.injected = true;
        }
        if (type == 1) {
            event.original.identifier = 1;
        }
        if (type == 2) {
            event.original.context.protocol_version = 771;
        }
        if (type == 3) {
            event.original.context.state = m1tmc::ProtocolState::Login;
        }
        if (type == 4) {
            event.original.context.direction = PacketDirection::ServerToClient;
        }
        if (type == 5) {
            event.original.payload[1] = std::byte{4};
        }
        if (type == 6) {
            event.original.payload.clear();
        }
        if (type == 7) {
            event.delivery = m1tmc::PlayPacketDelivery{123, true, ""};
        }
        if (type == 8) {
            event.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
        }
        if (type == 9) {
            event.interception = m1tmc::PlayPacketInterception{123, "held", 1, 5};
        }
        observe(7, event);
    }

    require(runner.status().contains("waiting at line 1"), "Unrelated, injected and malformed events must not match.");

    observe(7, slot_event());
    observe(7, slot_event());

    require(sends == 0, "Matching must never send synchronously.");

    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "The second Await must arm after the first match.");

    require(runner.status().contains("waiting at line 2"), "One event must consume only one armed wait.");

    observe(7, slot_event());

    require(sends == 0, "Second match must also defer sending.");

    context.run();

    require(sends == 1 && runner.status().contains("completed"), "Matches must resume once without stale timeout interference.");
}

void test_await_timeout_and_stop() {
    ScriptFileFixture fixture;
    fixture.write("await c2s 0x34 1 slotId=5\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {});
    runner.run(7, 772, fixture.source);
    context.run();
    runner.observer()(7, slot_event());

    require(sends == 0 && runner.status().contains("timed out"), "Timeout must stop later steps and ignore late matches.");

    fixture.write("await c2s 0x34 1000\nsend c2s 0x34 0000");
    context.restart();
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "Await must be active before testing Stop.");
    runner.stop();
    runner.observer()(7, slot_event());
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "The restarted Await must arm before its observation.");

    require(runner.status().contains("waiting"), "Restart must ignore old cancellation callbacks.");

    runner.observer()(7, slot_event());
    context.run();

    require(sends == 1, "Only the restarted run may send.");

    context.restart();
    std::function<void(std::uint64_t, const m1tmc::PlayPacketEvent&)> observer;
    {
        ExperimentRunner temporary(
            context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {});
        observer = temporary.observer();
        temporary.run(7, 772, fixture.source);
        m1tmc::test::run_until(context, [&] { return temporary.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
            "The temporary runner must arm Await before destruction.");
    }
    observer(7, slot_event());
    context.run();

    require(sends == 1, "Observers must be safe after runner destruction.");
}

void test_values() {
    using m1tmc::evaluate_experiment_value;
    const m1tmc::ExperimentVariables variables{{"x", 5}, {"zero", 0}};

    require(evaluate_experiment_value("-(x + 1) * 2 + 10 / 2", variables) == -7, "Expressions must honor precedence and unary signs.");
    require(evaluate_experiment_value("1e-3 + .5", variables) == 0.501, "Decimal and scientific notation must parse.");

    for (const auto& expression : {
             "x / zero",
             "unknown + 1",
             "1 2",
             "(1",
             "1)",
             "1 / 0",
             "1e309",
             "9007199254740991 * 2",
             "nan",
             "inf",
             "1 +",
             "1;send",
             "0x20",
         }) {
        require(!evaluate_experiment_value(expression, variables), "Invalid or unbounded calculations must fail.");
    }

    require(!evaluate_experiment_value(string(20, '(') + "1" + string(20, ')'), variables), "Expression nesting must be bounded.");
    require(!evaluate_experiment_value(string(513, ' '), variables), "Expression length must be bounded.");

    for (double value : {0.0, -0.0, 5.0, 101.23456789012345, 1e-200, 9007199254740991.0}) {
        require(evaluate_experiment_value(m1tmc::format_experiment_value(value), {}) == value, "Formatting must preserve numeric values.");
    }
    auto event = slot_event();

    require(m1tmc::capture_experiment_value({52, event.original.payload}, event.original.context, "slotId") == 5, "Capture must read a decoded numeric field.");
    require(!m1tmc::capture_experiment_value({52, {}}, event.original.context, "slotId"), "Malformed captures must fail.");
    require(!m1tmc::capture_experiment_value({52, event.original.payload}, event.original.context, "absent"), "Missing capture paths must fail.");
    require(!m1tmc::capture_experiment_value({0x1b, std::vector<std::byte>(8, std::byte{0x7f})}, event.original.context, "keepAliveId"),
        "Large integers must not silently lose precision.");

    std::vector<std::byte> bytes;
    const auto bits = std::bit_cast<std::uint64_t>(101.23456789012345);
    for (int shift = 56; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<std::byte>((bits >> shift) & 255));
    }
    bytes.resize(25);

    require(m1tmc::capture_experiment_value({0x1d, bytes}, event.original.context, "x") == 101.23456789012345,
        "Coordinate capture must preserve full floating-point precision.");
}

void test_variable_scripts() {
    for (const auto& invalid : {
             "capture n slotId\nsend c2s 0xc -",
             "let n = missing + 1\nsend c2s 0xc -",
             "let 1bad = 2\nsend c2s 0xc -",
             "let n = (1\nsend c2s 0xc -",
             "set-value missing slotId 1\nsend c2s 0xc -",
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
        [](string) {});
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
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
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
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
             "if 1 == 1\nendif extra",
         }) {
        require(!parse_experiment_script(string(text) + "\nsend c2s 0xc -"), "Invalid blocks and conditional declarations must fail.");
    }

    require(!parse_experiment_script("repeat 16\nrepeat 16\nsend c2s 0xc -\nendrepeat\nendrepeat"), "Expanded statements must be bounded.");
    require(!parse_experiment_script("repeat 16\nrepeat 5\nsend c2s 0xc -\nendrepeat\nendrepeat"), "Expanded sends must be bounded.");
    require(!parse_experiment_script("repeat 6\nwait 10000\nendrepeat\nsend c2s 0xc -"), "Expanded delays must be bounded.");

    const auto expanded = parse_experiment_script("repeat 2\nsend c2s 0xc -\nendrepeat");

    require(expanded && expanded->sends == 2 && expanded->steps[0].line == 2 && expanded->steps[1].line == 2,
        "Repeated statements must preserve source line numbers.");

    string nested;
    for (int index = 0; index < 8; ++index) {
        nested += "repeat 16\n";
    }
    for (int index = 0; index < 8; ++index) {
        nested += "endrepeat\n";
    }

    require(parse_experiment_script(nested + "send c2s 0xc -").has_value(), "Empty nested repeat blocks must expand without exponential work.");
    require(!parse_experiment_script("repeat 1\n" + nested + "endrepeat\nsend c2s 0xc -"), "Combined block nesting must be bounded.");
    require(!parse_experiment_script("if 1 == 1\nawait c2s 52 1\nendif\ncapture n slotId\nsend c2s 0xc -"),
        "Capture after a conditional wait must be available on every path.");
    require(parse_experiment_script("if 1 == 1\nawait c2s 52 1\nelse\nawait c2s 52 1\nendif\ncapture n slotId\nsend c2s 0xc -").has_value(),
        "Waits in both branches must make capture available.");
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
        [](string) {});
    const auto start = runner.run(7, 772, fixture.source);

    require(start.contains("started"), "Control-flow script must validate.");

    context.run();

    require(sent == std::vector<unsigned>{5, 2, 7} && runner.status().contains("completed"),
        "Nested branches must select one path and repeat must reevaluate variables.");

    fixture.write("if 1 / 0 == 2\nsend c2s 0x34 0000\nendif");
    context.restart();
    runner.run(7, 772, fixture.source);
    context.run();

    require(sent.size() == 3 && runner.status().contains("failed at line 1"), "Condition evaluation errors must stop execution.");

    fixture.write("repeat 16\nsend c2s 0x34 0000\nendrepeat");
    context.restart();
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return sent.size() > 3; }, "The repeated script must queue its first send before Stop.");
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
    ExperimentRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {});
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; },
        "The selected branch must arm Await before its observation.");

    require(runner.status().contains("waiting at line 5"), "Only the selected branch may arm an await.");

    runner.observer()(7, slot_event());
    context.run();

    require(sends == 1 && runner.status().contains("completed"), "A matched branch must resume at its correct continuation.");
}

void test_replacement_identity_deadline_and_framing() {
    using m1tmc::PacketReplacement;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const m1tmc::MinecraftPacket replacement{52, {std::byte{0}, std::byte{0}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;

    require(rule.arm(replacement, context, 100, now).has_value(), "Valid replacement must arm.");
    require(!rule.arm(replacement, context, 100, now), "An active replacement must not be overwritten.");

    auto other = context;
    other.direction = PacketDirection::ServerToClient;
    auto passed = rule.offer(original, other, 1, frame, {}, now);

    require(passed.frame == frame && !passed.completion && rule.active(), "Wrong direction must preserve the original frame.");

    passed = rule.offer({53, {}}, context, 2, frame, {}, now);

    require(passed.frame == frame && !passed.completion, "Wrong packet IDs must not consume the rule.");

    auto replaced = rule.offer(original, context, 3, frame, {}, now);

    require(replaced.frame == std::vector<std::byte>{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{0}},
        "Replacement must substitute exactly one framed packet.");
    require(replaced.completion.has_value(), "A substituted packet must complete its one-shot rule.");
    require(replaced.completion->has_value(), "A substituted packet must report successful completion.");
    require(**replaced.completion == 3, "Completion must identify the exact substituted packet occurrence.");
    require(!rule.active(), "A successful one-shot replacement must disarm immediately.");
    require(rule.offer(original, context, 4, frame, {}, now).frame == frame, "Later packets must remain unchanged.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    auto timed_out = rule.offer(original, context, 5, frame, {}, now + std::chrono::milliseconds(100));

    require(timed_out.frame == frame && timed_out.completion && !*timed_out.completion && !rule.active(),
        "Deadline must preserve the original even if the timer callback is delayed.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    rule.cancel();

    require(rule.offer(original, context, 6, frame, {}, now).frame == frame, "Cancellation must leave no replacement behind.");
    require(!rule.arm({52, {std::byte{0}, std::byte{9}}}, context, 100, now), "Invalid typed replacements must be rejected before arming.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    other = context;
    other.protocol_version = 771;
    auto changed = rule.offer(original, other, 7, frame, {}, now);

    require(changed.frame == frame && changed.completion && !*changed.completion && !rule.active(), "Protocol changes must disarm and preserve traffic.");
    require(rule.arm(replacement, context, 100, now).has_value(), "Replacement must rearm after completion or cancellation.");

    auto compressed = rule.offer(original, context, 8, frame, 256, now);

    require(compressed.frame == std::vector<std::byte>{std::byte{4}, std::byte{0}, std::byte{52}, std::byte{0}, std::byte{0}},
        "Replacement must respect the compression envelope.");
}

void test_replacement_permission_isolation() {
    using m1tmc::PacketReplacement;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const m1tmc::MinecraftPacket replacement{52, {std::byte{0}, std::byte{0}}};
    auto permission = std::make_shared<std::atomic<bool>>(false);
    require(!rule.arm(replacement, context, 100, now, permission), "Cancelled submissions must never arm a forwarding replacement.");
    permission = std::make_shared<std::atomic<bool>>(true);
    require(rule.arm(replacement, context, 100, now, permission).has_value(), "A reviewed replacement must accept its own cancellation scope.");
    permission->store(false);
    const auto cancelled = rule.offer(original, context, 9, frame, {}, now);
    require(cancelled.frame == frame && !cancelled.replacement && cancelled.completion && !*cancelled.completion && !rule.active(),
        "Source cancellation before the forwarding decision must preserve the original even before a queued Stop runs.");
    const auto next_permission = std::make_shared<std::atomic<bool>>(true);
    require(rule.arm(replacement, context, 100, now, next_permission).has_value(), "A later arm must accept an independent permission.");
    permission->store(false);
    require(rule.offer(original, context, 10, frame, {}, now).replacement.has_value() && next_permission->load(),
        "An old cancellation token must not invalidate a later arm.");
}

void test_conditional_one_shot_replacement() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    const json slot_input{{"get", "/fields/slotId"}, {"type", "number"}, {"input", incoming}};
    const json slot_is_three{{"operation", "equal"}, {"inputs", json::array({slot_input, 3})}};
    for (const string decision : {"pass", "drop", "modify"}) {
        json configuration{{"input", "incoming"}, {"condition", slot_is_three}, {"decision", decision}, {"continuous", false}};
        if (decision == "modify") {
            configuration["field"] = "slotId";
            configuration["value"] = 4;
        }
        m1tmc::PacketReplacementRequest selected{original};
        selected.rule = *m1tmc::parse_packet_replacement_rule(configuration);
        require(rule.arm(selected, context, 100, now).has_value(), "Conditional one-shot decisions must arm without consuming an event.");
        auto event = slot_event();
        event.origin = m1tmc::PlayPacketOrigin::Received;
        for (unsigned value = 0; value < 3; ++value) {
            event.original.payload = {std::byte{0}, static_cast<std::byte>(value)};
            const std::vector<std::byte> original_frame{std::byte{3}, std::byte{52}, std::byte{0}, static_cast<std::byte>(value)};
            const auto passed =
                rule.offer({52, event.original.payload}, context, 20 + value, original_frame, {}, now + std::chrono::milliseconds(value * 40), &event);
            require(passed.frame == original_frame && !passed.completion && !passed.replacement && passed.decision.empty() && rule.active() &&
                    rule.deadline() == now + std::chrono::milliseconds(100),
                "False predicates must forward unchanged without completing, consuming or extending a one-shot arm.");
        }
        event.original.payload = {std::byte{0}, std::byte{3}};
        const std::vector<std::byte> matched_frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{3}};
        const auto accepted = rule.offer({52, event.original.payload}, context, 23, matched_frame, {}, now + std::chrono::milliseconds(99), &event);
        const auto expected_frame = decision == "drop" ? std::vector<std::byte>{}
            : decision == "modify"                     ? std::vector<std::byte>{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{4}}
                                                       : matched_frame;
        require(accepted.frame == expected_frame, "The first qualifying decision must produce its exact Pass, Drop or Modify frame.");
        require(accepted.completion.has_value(), "The first qualifying decision must consume its one-shot arm.");
        require(accepted.completion->has_value(), "The first qualifying decision must complete successfully.");
        require(**accepted.completion == 23, "Conditional completion must identify the first qualifying packet occurrence.");
        require(!rule.active(), "The first qualifying decision must disarm before another packet arrives.");
        const auto later = rule.offer({52, event.original.payload}, context, 24, matched_frame, {}, now + std::chrono::milliseconds(99), &event);
        require(later.frame == matched_frame && !later.completion && !later.replacement,
            "A second qualifying packet must pass after the one-shot has been consumed.");
        require(rule.arm(selected, context, 100, now).has_value(), "The deadline test must start with a fresh arm.");
        event.original.payload = {std::byte{0}, std::byte{2}};
        const std::vector<std::byte> false_frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{2}};
        for (const auto elapsed : {1, 50, 99}) {
            const auto ignored = rule.offer({52, event.original.payload}, context, 25, false_frame, {}, now + std::chrono::milliseconds(elapsed), &event);
            require(ignored.frame == false_frame && !ignored.selected && !ignored.completion && rule.active(),
                "Repeated false predicates must leave the original deadline running.");
        }
        event.original.payload = {std::byte{0}, std::byte{3}};
        const auto expired = rule.offer({52, event.original.payload}, context, 26, matched_frame, {}, now + std::chrono::milliseconds(100), &event);
        require(expired.frame == matched_frame && expired.completion && !*expired.completion && !rule.active(),
            "Even a qualifying packet at the exact deadline must pass unchanged and revoke the expired one-shot.");
        const auto allowed = std::make_shared<std::atomic<bool>>(true);
        require(rule.arm(selected, context, 100, now, allowed).has_value(), "A cancelled one-shot must not inherit earlier acceptance.");
        event.original.payload = {std::byte{0}, std::byte{2}};
        rule.offer({52, event.original.payload}, context, 27, false_frame, {}, now, &event);
        allowed->store(false);
        event.original.payload = {std::byte{0}, std::byte{3}};
        const auto revoked = rule.offer({52, event.original.payload}, context, 28, matched_frame, {}, now, &event);
        require(revoked.frame == matched_frame && revoked.completion && !*revoked.completion && !rule.active(),
            "Cancellation after false predicates must still prevent the first qualifying decision.");
    }
}

void test_continuous_drop_across_protocols_and_directions() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    const json first_byte{{"get", "/payload/0"}, {"type", "number"}, {"input", incoming}};
    const json predicate{{"operation", "equal"}, {"inputs", json::array({first_byte, 5})}};
    for (const auto protocol : {47, 772}) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const m1tmc::PacketContext bound{protocol, m1tmc::ProtocolState::Play, direction};
            for (const auto identifier : {32767, 32766}) {
                const auto configuration =
                    m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", predicate}, {"decision", "drop"}, {"continuous", true}});
                require(configuration.has_value(), "Native packet reads and comparisons must validate without an observation.");
                m1tmc::PacketReplacementRequest request{identifier, {}};
                request.rule = *configuration;
                const auto permission = std::make_shared<std::atomic<bool>>(true);
                require(rule.arm(request, bound, 100, now, permission).has_value(),
                    "Unknown packet IDs must support explicit Drop across registered versions and both directions.");
                m1tmc::PlayPacketEvent event;
                event.session_id = "test-session";
                event.origin = m1tmc::PlayPacketOrigin::Received;
                event.protocol_generation = 3;
                event.original = {bound, identifier, {}, {std::byte{5}}};
                const MinecraftPacket packet{identifier, event.original.payload};
                auto passed_event = event;
                passed_event.original.payload[0] = std::byte{4};
                const auto unchanged = rule.offer({identifier, passed_event.original.payload}, bound, 11, frame, {}, now, &passed_event);
                require(unchanged.frame == frame && unchanged.decision == "script_passed" && rule.active(),
                    "A false native predicate must pass the original without ending a continuous rule.");
                for (unsigned iteration = 0; iteration < 3; ++iteration) {
                    const auto dropped = rule.offer(packet, bound, 12 + iteration, frame, {}, now + std::chrono::hours(1), &event);
                    require(dropped.frame.empty() && dropped.completion && *dropped.completion && dropped.decision == "script_dropped" && rule.active(),
                        "Continuous Drop must suppress each original, remain active and have no one-shot timeout.");
                }
                permission->store(false);
                const auto cancelled = rule.offer(packet, bound, 15, frame, {}, now, &event);
                require(cancelled.frame == frame && cancelled.completion && !*cancelled.completion && !rule.active(),
                    "Cancellation must win before the next decision commits.");
            }
        }
    }
}

void test_calculated_field_replacement_fails_open() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    const json slot{{"get", "/fields/slotId"}, {"type", "number"}, {"input", incoming}};
    request.rule = *m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false},
        {"field", "slotId"}, {"value", {{"operation", "add"}, {"inputs", json::array({slot, 1})}}}});
    require(rule.arm(request, context, 100, now).has_value(), "A validated native calculation must arm a one-shot field edit.");
    const auto calculated = rule.offer(original, context, 16, frame, {}, now, &event);
    require(calculated.replacement && calculated.replacement->payload == std::vector<std::byte>{std::byte{0}, std::byte{6}} && !rule.active(),
        "Modify must use the actual arriving field and the existing typed encoder, then disarm one-shot.");
    require(rule.arm(request, context, 100, now).has_value(), "A later arm must not inherit the previous decision.");
    event.original.payload.clear();
    const auto malformed = rule.offer({52, {}}, context, 17, frame, {}, now, &event);
    require(malformed.frame == frame && malformed.completion && !*malformed.completion && !rule.active(),
        "Missing decoded fields must fail open and disarm, never fabricate a replacement.");
    require(rule.arm(request, context, 100, now).has_value(), "A valid expression must still enforce the arriving packet's typed field range.");
    event.original.payload = {std::byte{0}, std::byte{8}};
    const std::vector<std::byte> slot_eight{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{8}};
    const auto invalid_value = rule.offer({52, event.original.payload}, context, 18, slot_eight, {}, now, &event);
    require(invalid_value.selected && invalid_value.frame == slot_eight && invalid_value.completion && !*invalid_value.completion && !rule.active(),
        "An out-of-range calculated field must fail open through the existing codec, without forwarding both packets.");
    request.packet.identifier = 32767;
    require(rule.arm(request, context, 100, now).has_value(), "An unsupported layout can be checked safely at its first decision.");
    event.original.identifier = 32767;
    event.original.payload.clear();
    const auto unsupported = rule.offer({32767, {}}, context, 18, frame, {}, now, &event);
    require(unsupported.frame == frame && unsupported.completion && !*unsupported.completion && !rule.active(),
        "Unknown layouts must not acquire a field encoder.");
}

void test_registry_field_replacement_with_compression() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const json incoming{{"packet", "incoming"}};
    for (const auto protocol : {766, 772}) {
        const m1tmc::PacketContext metadata_context{protocol, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
        const auto id = m1tmc::test::play_packet_identifier(protocol, metadata_context.direction, "entity_metadata");
        const auto type = protocol == 766 ? std::byte{26} : std::byte{30};
        const MinecraftPacket metadata{id, {std::byte{42}, std::byte{17}, type, std::byte{3}, std::byte{255}}};
        const json value{{"get", "/fields/metadata[0].value.variantId"}, {"type", "number"}, {"input", incoming}};
        m1tmc::PacketReplacementRequest request{metadata};
        const auto parsed = m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", true},
            {"field", "metadata[0].value.variantId"}, {"value", {{"operation", "add"}, {"inputs", json::array({value, 1})}}}});
        require(parsed.has_value(), "Registry field calculations must meet the existing inline rule validation.");
        request.rule = *parsed;
        auto observed = slot_event();
        observed.origin = m1tmc::PlayPacketOrigin::Received;
        observed.original = {metadata_context, id, {}, metadata.payload};
        PacketReplacement transformation;
        const auto permission = std::make_shared<std::atomic<bool>>(true);
        require(transformation.arm(request, metadata_context, 100, now, permission).has_value(),
            "Registry-aware native interception must use the existing immutable rule path.");
        for (const auto compression : {std::optional<std::int32_t>{}, std::optional<std::int32_t>{1}}) {
            const auto wire = *m1tmc::encode_injected_packet(metadata, metadata_context, compression);
            const auto modified = transformation.offer(metadata, metadata_context, 50, wire, compression, now, &observed);
            auto expected = metadata;
            expected.payload[3] = std::byte{4};
            require(modified.replacement && modified.replacement->payload == expected.payload &&
                    modified.frame == *m1tmc::encode_injected_packet(expected, metadata_context, compression) && transformation.active(),
                "Incoming registry values must drive native edits and produce one correctly framed replacement with or without compression.");
            permission->store(false);
            require(transformation.offer(metadata, metadata_context, 51, wire, compression, now, &observed).frame == wire && !transformation.active(),
                "Cancelling the same rule must preserve the next original packet.");
            permission->store(true);
            require(transformation.arm(request, metadata_context, 100, now, permission).has_value(),
                "A later explicit arm must retain registry codec compatibility.");
        }
    }
}

void test_typed_replacement_assignments_are_atomic() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    request.packet.identifier = 32767;
    const m1tmc::PacketContext clientbound{772, m1tmc::ProtocolState::Play, PacketDirection::ServerToClient};
    const auto difficulty_id = m1tmc::test::play_packet_identifier(772, PacketDirection::ServerToClient, "difficulty");
    m1tmc::PacketReplacementRequest difficulty{difficulty_id, {std::byte{1}, std::byte{0}}};
    difficulty.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"field", "difficulty"}, {"value", 2}});
    require(rule.arm(difficulty, clientbound, 100, now).has_value(),
        "The generic transformer must accept a second known packet type and direction without packet-specific glue.");
    event.original = {clientbound, difficulty_id, {}, difficulty.packet.payload};
    const auto difficulty_edit = rule.offer(difficulty.packet, clientbound, 19, frame, {}, now, &event);
    require(difficulty_edit.replacement && difficulty_edit.replacement->payload == std::vector<std::byte>{std::byte{2}, std::byte{0}},
        "Existing Difficulty encoding must work through the same rule as Held Item Slot.");
    request.rule = *m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "pass"}, {"continuous", false}});
    event.original = {context, 32767, {}, {}};
    require(rule.arm(request, context, 100, now).has_value(), "Explicit Pass must be available without a schema.");
    const auto pass = rule.offer({32767, {}}, context, 20, frame, {}, now, &event);
    require(pass.frame == frame && pass.completion && *pass.completion && pass.decision == "script_passed" && !rule.active(),
        "One-shot Pass must preserve exact framing and consume only its own rule.");
    const json difficulty_value{{"get", "/fields/difficulty"}, {"type", "number"}, {"input", incoming}};
    const json locked{{"get", "/fields/difficultyLocked"}, {"type", "boolean"}, {"input", incoming}};
    const json assignments = json::array({{{"field", "difficultyLocked"}, {"value", {{"operation", "not"}, {"inputs", json::array({locked})}}}},
        {{"field", "difficulty"}, {"value", {{"operation", "add"}, {"inputs", json::array({difficulty_value, 1})}}}}});
    difficulty.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", true}, {"edits", assignments}});
    require(rule.arm(difficulty, clientbound, 100, now).has_value(), "Multiple typed assignments must use the existing native interception rule.");
    event.original = {clientbound, difficulty_id, {}, difficulty.packet.payload};
    const auto difficulty_frame = *m1tmc::encode_injected_packet(difficulty.packet, clientbound, {});
    for (unsigned iteration = 0; iteration < 2; ++iteration) {
        const auto modified = rule.offer(difficulty.packet, clientbound, 30 + iteration, difficulty_frame, {}, now, &event);
        require(modified.replacement && modified.replacement->payload == std::vector<std::byte>{std::byte{2}, std::byte{1}} && rule.active(),
            "Numeric and Boolean results must come from each original packet, without retaining edits from previous decisions.");
    }
    rule.cancel();
    difficulty.rule->edits[1].value = 9;
    require(rule.arm(difficulty, clientbound, 100, now).has_value(), "Incoming field ranges remain validated at the forwarding decision.");
    const auto rejected = rule.offer(difficulty.packet, clientbound, 32, difficulty_frame, {}, now, &event);
    require(rejected.frame == difficulty_frame && !rejected.replacement && rejected.completion && !*rejected.completion && !rule.active(),
        "An invalid second field must revoke the rule and forward the complete original, never the first partial edit.");
    m1tmc::PacketReplacementRequest rename{
        m1tmc::test::play_packet_identifier(772, PacketDirection::ClientToServer, "name_item"), {std::byte{1}, std::byte{'a'}}};
    const json name{{"get", "/fields/name"}, {"type", "string"}, {"input", incoming}};
    rename.rule = *m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false},
        {"edits", json::array({{{"field", "name"}, {"value", {{"operation", "concat"}, {"inputs", json::array({name, "\"\n"})}}}}})}});
    event.original = {context, rename.packet.identifier, {}, rename.packet.payload};
    require(rule.arm(rename, context, 100, now).has_value(), "String calculations must not require a numeric conversion.");
    const auto renamed = rule.offer(rename.packet, context, 33, *m1tmc::encode_injected_packet(rename.packet, context, {}), {}, now, &event);
    require(renamed.replacement && renamed.replacement->payload == m1tmc::test::encode_minecraft_string("a\"\n") && !rule.active(),
        "A native string operation must edit the actual incoming string through the shared encoder and consume one-shot once.");
    auto duplicated = assignments;
    duplicated.push_back(assignments[0]);
    require(!m1tmc::parse_packet_replacement_rule(
                {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"edits", duplicated}}),
        "Duplicate assignments must fail before a rule can arm.");
}

void test_raw_replacement_bounds_and_validation() {
    using m1tmc::PacketReplacement;
    using nlohmann::json;
    const auto now = PacketReplacement::Clock::now();
    const m1tmc::PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    const m1tmc::MinecraftPacket original{52, {std::byte{0}, std::byte{5}}};
    const std::vector<std::byte> frame{std::byte{3}, std::byte{52}, std::byte{0}, std::byte{5}};
    PacketReplacement rule;
    const json incoming{{"packet", "incoming"}};
    auto event = slot_event();
    event.origin = m1tmc::PlayPacketOrigin::Received;
    m1tmc::PacketReplacementRequest request{original};
    const json difficulty_value{{"get", "/fields/difficulty"}, {"type", "number"}, {"input", incoming}};
    const json locked{{"get", "/fields/difficultyLocked"}, {"type", "boolean"}, {"input", incoming}};
    const json assignments = json::array({{{"field", "difficultyLocked"}, {"value", {{"operation", "not"}, {"inputs", json::array({locked})}}}},
        {{"field", "difficulty"}, {"value", {{"operation", "add"}, {"inputs", json::array({difficulty_value, 1})}}}}});
    const json payload_input{{"get", "/payload"}, {"type", "bytes"}, {"input", incoming}};
    const json first_payload_byte{{"collection", "slice"}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", json::array({payload_input, 0, 1})}};
    const json raw_value{{"operation", "concat"}, {"inputs", json::array({first_payload_byte, json{{"bytes", json::array({0, 255})}}})}};
    for (const auto protocol : {47, 772}) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const m1tmc::PacketContext bound{protocol, m1tmc::ProtocolState::Play, direction};
            for (const auto identifier : {32767, 32766}) {
                for (const bool continuous : {false, true}) {
                    m1tmc::PacketReplacementRequest raw{identifier, {}};
                    const auto parsed = m1tmc::parse_packet_replacement_rule(
                        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", continuous}, {"payload", raw_value}});
                    require(parsed.has_value(), "Raw rules must validate without a packet schema or live packet.");
                    raw.rule = *parsed;
                    const auto permission = std::make_shared<std::atomic<bool>>(true);
                    require(rule.arm(raw, bound, 100, now, permission).has_value(), "Raw rules must arm through existing identity and permission checks.");
                    event.original = {bound, identifier, {}, {std::byte{128}, std::byte{7}}};
                    const MinecraftPacket actual{identifier, event.original.payload};
                    const auto original_frame = *m1tmc::encode_injected_packet(actual, bound, {});
                    const auto expected = *m1tmc::encode_injected_packet({identifier, {std::byte{128}, std::byte{0}, std::byte{255}}}, bound, {});
                    for (unsigned iteration = 0; iteration < 2; ++iteration) {
                        const auto result = rule.offer(actual, bound, 40 + iteration, original_frame, {}, now, &event);
                        const bool modifies = continuous || iteration == 0;
                        require(result.frame == (modifies ? expected : original_frame) && result.replacement.has_value() == modifies &&
                                (!result.replacement || result.replacement->identifier == identifier),
                            "Raw editing must preserve the packet ID and forward exactly one rebuilt frame, consuming only a one-shot.");
                    }
                    if (continuous) {
                        permission->store(false);
                        const auto cancelled = rule.offer(actual, bound, 42, original_frame, {}, now, &event);
                        require(
                            cancelled.frame == original_frame && !rule.active(), "Cancellation must revoke raw decisions before the next forwarding commit.");
                    }
                    rule.cancel();
                    raw.rule->payload =
                        json{{"collection", "slice"}, {"type", "bytes"}, {"valueType", "number"}, {"inputs", json::array({payload_input, 0, 3})}};
                    require(rule.arm(raw, bound, 100, now).has_value(), "Actual range bounds must be checked against the arriving packet.");
                    const auto invalid = rule.offer(actual, bound, 43, original_frame, {}, now, &event);
                    require(invalid.frame == original_frame && !invalid.replacement && invalid.completion && !*invalid.completion && !rule.active(),
                        "Out-of-bounds raw editing must fail open and revoke without partial replacement.");
                }
            }
        }
    }
    auto ambiguous =
        json{{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", false}, {"payload", raw_value}, {"edits", assignments}};
    require(!m1tmc::parse_packet_replacement_rule(ambiguous), "Raw payload and structured assignments must not be combined ambiguously.");
    request.packet = original;
    request.rule = *m1tmc::parse_packet_replacement_rule(
        {{"input", "incoming"}, {"condition", true}, {"decision", "modify"}, {"continuous", true}, {"payload", json{{"bytes", json::array({255})}}}});
    event.original = {context, original.identifier, {}, original.payload};
    require(rule.arm(request, context, 100, now).has_value(), "Known raw payloads retain existing envelope and packet validation.");
    const auto invalid_layout = rule.offer(original, context, 44, frame, {}, now, &event);
    require(invalid_layout.frame == frame && !invalid_layout.replacement && !rule.active(), "Raw mode must not weaken known packet validators.");
    request.packet = {32767, {}};
    request.rule->payload = payload_input;
    MinecraftPacket maximum{32767, std::vector<std::byte>(4096)};
    for (std::size_t index = 0; index < maximum.payload.size(); ++index) {
        maximum.payload[index] = static_cast<std::byte>(index % 256);
    }
    event.original = {context, maximum.identifier, {}, maximum.payload};
    const auto maximum_frame = *m1tmc::encode_injected_packet(maximum, context, {});
    require(rule.arm(request, context, 100, now).has_value(), "A raw rule must retain the existing 4 KiB payload bound.");
    const auto maximum_result = rule.offer(maximum, context, 45, maximum_frame, {}, now, &event);
    require(maximum_result.replacement && maximum_result.replacement->payload == maximum.payload && maximum_result.frame == maximum_frame,
        "Reading and forwarding a maximum-size raw payload must preserve every byte and the original envelope.");
    maximum.payload.push_back(std::byte{1});
    event.original.payload = maximum.payload;
    const auto oversized_frame = *m1tmc::encode_injected_packet(maximum, context, {});
    const auto oversized_result = rule.offer(maximum, context, 46, oversized_frame, {}, now, &event);
    require(oversized_result.frame == oversized_frame && !oversized_result.replacement && oversized_result.completion && !*oversized_result.completion &&
            !rule.active(),
        "An oversized incoming packet must fail open and revoke before building an interception value.");
    require(!m1tmc::parse_packet_replacement_rule({{"input", "incoming"}, {"condition", {{"variable", "x"}}}, {"decision", "drop"}, {"continuous", true}}),
        "Inline rules must reject state or external execution dependencies before arming.");
}

void test_replacement_runner() {
    ScriptFileFixture fixture;
    fixture.write("packet slot c2s 0x34 0000\nreplace-next slot 100\nsend slot");
    boost::asio::io_context context;
    unsigned sends = 0;
    unsigned cancellations = 0;
    unsigned arms = 0;
    ReplacementCompletion completion;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {},
        [&](uint64_t session, const m1tmc::PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout, ReplacementCompletion done,
            m1tmc::ExecutionPermission) -> std::expected<void, string> {
            require(session == 7 && packet.packet.identifier == 52 && direction == PacketDirection::ClientToServer && timeout == 100,
                "Replacement must bind the exact session, template and deadline.");

            ++arms;
            completion = std::move(done);
            return {};
        },
        [&](uint64_t session) {
            require(session == 7, "Cancellation must target the bound session.");

            ++cancellations;
            completion = {};
        });
    const auto wait_for_replacement = [&](unsigned expected_arms) {
        m1tmc::test::run_until(context, [&] { return arms >= expected_arms; }, "The scheduled replacement must arm before the deadline.");
        require(arms == expected_arms && completion && runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingReplacement,
            "Each run must arm exactly one replacement and wait for its outcome.");
    };
    runner.run(7, 772, fixture.source);
    wait_for_replacement(1);

    require(arms == 1 && sends == 0 && completion, "Replacement must wait before later sends.");

    auto stale = completion;
    completion(42);

    require(sends == 0, "Replacement completion must never send synchronously.");

    stale(42);
    context.run();

    require(sends == 1 && runner.status().contains("replaced=1"), "A completion must resume the run only once.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(2);
    stale = completion;
    runner.stop();
    stale(43);
    context.run();

    require(sends == 1 && cancellations == 1, "Stop must disarm and ignore stale completions.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(3);
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::Failed; },
        "The armed replacement must reach its actual timeout before the deadline.");

    require(sends == 1 && cancellations == 2 && runner.status().contains("timed out"), "Replacement timeout must disarm and prevent later sends.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(4);
    completion(std::unexpected("Session closed"));
    context.run();

    require(sends == 1 && runner.status().contains("Session closed"), "Session closure must fail the script.");

    context.restart();
    runner.run(7, 772, fixture.source);
    wait_for_replacement(5);
    stale(99);

    require(runner.status().contains("waiting for replacement"), "Old generations must not complete new replacements.");

    runner.stop();
    context.run();
    for (const auto& invalid : {
             "replace-next missing 100",
             "packet slot c2s 0x34 0000\nreplace-next slot 0",
             "packet slot c2s 0x34 0000\nreplace-next slot 10001",
             "packet slot c2s 0x34 0000\nreplace-next slot 100 extra",
         }) {
        require(!parse_experiment_script(invalid), "Invalid replacement syntax must fail.");
    }
    const auto previous_run = runner.snapshot().run_id;
    auto permission = std::make_shared<std::atomic<bool>>(false);
    runner.run(7, 772, fixture.source, nullptr, permission);
    require(runner.snapshot().run_id == previous_run, "A source-invalidated queued submission must not be accepted.");
    permission = std::make_shared<std::atomic<bool>>(true);
    runner.run(7, 772, fixture.source, nullptr, permission);
    permission->store(false);
    const auto previous_arms = arms;
    context.restart();
    m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped; },
        "Revoked permission must stop the queued submission before the deadline.");
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && arms == previous_arms,
        "Cancellation before the first scheduled step must prevent preparation and arming without becoming an execution failure.");
}

void test_inline_replacement_completion() {
    boost::asio::io_context context;
    unsigned sends = 0;
    unsigned replacements = 0;
    unsigned cancellations = 0;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {},
        [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done,
            m1tmc::ExecutionPermission) -> expected<void, string> {
            ++replacements;
            done(42);
            done(43);

            require(sends == 0, "Inline replacement completion must still defer the next step.");

            return {};
        },
        [&](uint64_t) { ++cancellations; });
    require(runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 100\nsend slot").contains("started"), "Inline replacement fixture must start.");

    context.run();

    require(sends == 1 && replacements == 1 && cancellations == 0, "Inline completion must not leave a replacement timeout armed.");
    require(runner.status().contains("completed") && runner.status().contains("replaced=1"), "Duplicate inline completions must count once.");
}

void test_completion_from_previous_step() {
    boost::asio::io_context context;
    unsigned sends = 0;
    std::vector<ReplacementCompletion> completions;
    ExperimentRunner runner(
        context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {},
        [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done,
            m1tmc::ExecutionPermission) -> expected<void, string> {
            completions.push_back(std::move(done));
            return {};
        },
        [](uint64_t) {});
    require(runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 1000\nreplace-next slot 1000\nsend slot").contains("started"),
        "Consecutive replacements must start.");

    m1tmc::test::run_until(context, [&] { return !completions.empty(); }, "The first replacement must arm before the deadline.");

    require(completions.size() == 1, "Only the first replacement may arm initially.");
    require(sends == 0, "No packet may be sent before the first replacement completes.");

    completions[0](41);
    m1tmc::test::run_until(context, [&] { return completions.size() >= 2; }, "The second replacement must arm after the first completes before the deadline.");

    require(
        completions.size() == 2 && runner.status().contains("waiting for replacement at line 3"), "The second replacement must arm after the first finishes.");

    completions[0](42);

    require(sends == 0 && runner.status().contains("replaced=1"), "An earlier step's completion must not finish the current replacement.");

    completions[1](43);
    context.run();

    require(sends == 1 && runner.status().contains("replaced=2"), "Each replacement must resume its own step exactly once.");
}

void test_packet_capture_parser() {
    for (const auto& source : {
             "capture-packet p\nsend p",
             "await c2s 52 100\ncapture-packet\nsend c2s 12 -",
             "await c2s 52 100\ncapture-packet c2s\nsend c2s 12 -",
             "await c2s 52 100\ncapture-packet p extra\nsend p",
             "await c2s 52 100\nif 1 == 1\ncapture-packet p\nendif\nsend p",
             "if 1 == 1\nawait c2s 52 100\nendif\ncapture-packet p\nsend p",
         }) {
        require(!parse_experiment_script(source), "Capture requires a definite match and an unconditionally declared template.");
    }

    require(
        parse_experiment_script("await c2s 52 100\ncapture-packet p\nset p slotId=0\nsend p").has_value(), "Captured layouts must be validated at runtime.");
    require(!parse_experiment_script("await c2s 52 100\ncapture-packet p\nset p broken\nsend p"), "Dynamic edits must still validate their syntax.");

    string source = "await c2s 52 100\n";
    for (int i = 0; i < 33; ++i) {
        source += "capture-packet p" + std::to_string(i) + "\n";
    }

    require(!parse_experiment_script(source + "send p0"), "Captured templates must share the template count limit.");
}

void test_packet_capture_snapshot() {
    boost::asio::io_context context;
    unsigned sends = 0;
    string trace;
    auto event = slot_event();
    event.original.identifier = 17;
    event.original.payload = {std::byte{1}, std::byte{1}, std::byte{0}, std::byte{16}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0}, std::byte{16},
        std::byte{0}, std::byte{1}, std::byte{0x90}, std::byte{7}, std::byte{2}, std::byte{0}, std::byte{0}};
    const auto payload = event.original.payload;
    ExperimentRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            require(session == 7 && packet.identifier == 17 && packet.payload == payload && direction == PacketDirection::ClientToServer,
                "Fresh capture must preserve the entire original packet and session.");

            return ++sends;
        },
        [&](string line) { trace += line + "\n"; });
    require(runner.run(7, 772, "await c2s 0x11 1000\ncapture-packet click\nsend click").contains("started"), "Fresh click capture must start.");

    require(context.run_one_for(std::chrono::seconds(1)) == 1, "Capture fixture dispatch must complete before the deadline.");
    require(runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket, "Capture must enter Await before its original packet is observed.");
    runner.observer()(7, event);
    event.original.payload.clear();

    require(sends == 0, "Capturing must never send inline.");

    context.run();

    require(
        sends == 1 && trace.contains("captured original packet 123, 16 payload bytes. Nothing sent."), "Capture trace must identify its independent snapshot.");
}

void test_packet_capture_multiple_matches() {
    boost::asio::io_context context;
    unsigned sends = 0;
    ExperimentRunner runner(
        context,
        [&](uint64_t, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            if (sends == 0) {
                require(packet.identifier == 52 && packet.payload == std::vector<std::byte>{std::byte{0}, std::byte{5}} &&
                        direction == PacketDirection::ClientToServer,
                    "A later await must not overwrite an earlier template.");
            } else {
                require(packet.identifier == 32767 && packet.payload.empty() && direction == PacketDirection::ServerToClient,
                    "A second capture must use its own match context.");
            }
            return ++sends;
        },
        [](string) {});
    require(runner
                .run(7, 772,
                    "await c2s 52 1000\n"
                    "capture-packet first\n"
                    "await s2c 32767 1000\n"
                    "capture-packet second\n"
                    "send first\n"
                    "send second")
                .contains("started"),
        "Multiple captures must start.");

    m1tmc::test::run_until(context, [&] {
        const auto state = runner.snapshot();
        return state.phase == m1tmc::ExperimentPhase::AwaitingPacket && state.active_source_line == 1;
    }, "The first capture must enter its own Await before observation delivery.");
    runner.observer()(7, slot_event());
    m1tmc::test::run_until(context, [&] {
        const auto state = runner.snapshot();
        return state.phase == m1tmc::ExperimentPhase::AwaitingPacket && state.active_source_line == 3;
    }, "The second capture must enter its own Await before observation delivery.");

    require(sends == 0 && runner.status().contains("waiting at line 3"), "First capture must not send before the second match.");

    auto event = slot_event();
    event.original.identifier = 32767;
    event.original.context.direction = PacketDirection::ServerToClient;
    event.original.payload.clear();
    runner.observer()(7, event);
    context.run();

    require(sends == 2, "Independent templates must both replay.");
}

void test_packet_capture_edit_and_limits() {
    const auto run = [](string_view scenario, const string& source, std::size_t size, bool success, string_view failure, bool edited) {
        boost::asio::io_context context;
        unsigned sends = 0;
        auto event = slot_event();
        if (size != 2) {
            event.original.identifier = 32767;
            event.original.payload.assign(size, std::byte{0x42});
            event.original.context.direction = PacketDirection::ServerToClient;
        }
        ExperimentRunner runner(
            context,
            [&](uint64_t, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
                require(packet.identifier == event.original.identifier && direction == event.original.context.direction,
                    "Capture must replace template ID and direction.");

                auto expected = event.original.payload;
                if (edited) {
                    expected[1] = std::byte{0};
                }

                require(packet.payload == expected, "Edits must affect only the captured template.");

                return ++sends;
            },
            [](string) {});
        require(runner.run(7, 772, source).contains("started"), "Capture test must parse.");

        m1tmc::test::run_until(context, [&] { return runner.snapshot().phase == m1tmc::ExperimentPhase::AwaitingPacket; }, string(scenario) + ": capture must enter Await before observation delivery.");
        require(sends == 0, string(scenario) + ": no packet may be sent before the capture observation.");
        runner.observer()(7, event);
        require(sends == 0, string(scenario) + ": observing a capture must not send inline.");
        context.run();

        const auto expected_phase = success ? m1tmc::ExperimentPhase::Completed : m1tmc::ExperimentPhase::Failed;
        require(sends == (success ? 1U : 0U) && runner.snapshot().phase == expected_phase && runner.status().contains(success ? "completed" : failure),
            string(scenario) + ": capture must enforce runtime limits before sending; sends=" + std::to_string(sends) + "; " + runner.status());

        if (edited) {
            require(event.original.payload[1] == std::byte{5}, "Template edits must preserve the source event.");
        }
    };
    run("editable capture", "await c2s 52 1000\ncapture-packet p\nset p slotId=0\nsend p", 2, true, "", true);
    run("invalid typed edit", "await c2s 52 1000\ncapture-packet p\nset p slotId=9\nsend p", 2, false, "failed at line 3", false);
    run("empty capture replacing a template", "packet p c2s 52 0000\nawait s2c 32767 1000\ncapture-packet p\nsend p", 0, true, "", false);
    run("oversized capture", "await s2c 32767 1000\ncapture-packet p\nsend p", 4097, false, "4 KiB", false);
    string source = "await s2c 32767 1000\n";
    for (int i = 0; i < 16; ++i) {
        source += "capture-packet p" + std::to_string(i) + "\n";
    }
    run("replacement at the template budget", source + "capture-packet p0\nsend p0", 4096, true, "", false);
    run("template budget overflow", source + "capture-packet overflow\nsend p0", 4096, false, "budget", false);
}

void test_buffer_run() {
    boost::asio::io_context context;
    unsigned sends = 0;
    ExperimentRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection) -> expected<uint64_t, string> {
            require(session == 7 && packet.payload == std::vector<std::byte>{std::byte{0}, std::byte{5}},
                "Buffer execution must preserve the submitted packet and target session.");

            return ++sends;
        },
        [](string) {});
    require(
        runner.run(0, 772, "send c2s 0x34 0005").contains("compatible Minecraft connection"), "Packet-sending buffer runs must still require a connection.");
    require(runner.run(7, 772, "invalid").contains("Line 1"), "Buffer syntax errors must be rejected without sending.");

    string source = "send c2s 0x34 0005";

    require(runner.run(7, 772, source).contains("started"), "Valid buffer must start.");

    source = "send c2s 0x34 0000";

    require(runner.run(8, 772, source).contains("already running"), "A buffer run must not retarget an active script.");

    context.run();

    require(sends == 1 && runner.status().contains("completed"), "Buffer run must finish once.");
}

void test_protocol_binding() {
    const auto legacy = parse_experiment_script("send c2s 52 0000");
    const auto explicit_version = parse_experiment_script("protocol   772\nsend c2s 52 0000");

    require(legacy && explicit_version && legacy->protocol_version == 772 && explicit_version->protocol_version == 772,
        "Legacy and explicit scripts must retain a concrete validated protocol.");

    for (const auto source : {"protocol 999999\nsend c2s 52 0000", "protocol -1\nsend c2s 52 0000", "protocol 772 extra\nsend c2s 52 0000",
             "protocol 772\nprotocol 772\nsend c2s 52 0000", "send c2s 52 0000\nprotocol 772"}) {
        require(!parse_experiment_script(source), "Unsupported, ambiguous, duplicate and late protocol declarations must fail before execution.");
    }
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return ++sends; }, [](const string&) {});

    require(runner.run(1, m1tmc::test::UNREGISTERED_PROTOCOL, "protocol 772\nsend c2s 52 0000").contains("supported protocol"),
        "An unsupported actual session must be rejected before scheduling any steps.");

    context.run();

    require(sends == 0 && runner.status().contains("idle"), "A rejected protocol binding must leave the runner and wire untouched.");
    require(runner.run(1, 772, "protocol 772\nsend c2s 52 0000").contains("started"), "A matching protocol declaration must permit execution.");

    context.restart();
    context.run();

    require(sends == 1 && runner.status().contains("completed"), "A bound script must complete through the normal send path.");
}

void test_runner() {
    ScriptFileFixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 1\nsend c2s 0x34 0000\n");
    boost::asio::io_context context;
    std::size_t sends = 0;
    std::vector<string> output;
    ExperimentRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            require(session == 7 && direction == PacketDirection::ClientToServer && packet.identifier == 52,
                "Every step must target the explicitly bound session and direction.");

            ++sends;
            return 100 + sends;
        },
        [&](string line) { output.push_back(std::move(line)); });
    require(m1tmc::load_experiment_script(fixture.path).has_value() && sends == 0, "Validation must have no network effects.");
    require(runner.run(7, 772, fixture.source).contains("started"), "Valid run must start.");
    require(runner.run(8, 772, fixture.source).contains("already running"), "Concurrent runs must be rejected.");

    context.run();

    require(sends == 2 && runner.status().contains("completed"), "Successful sequence must complete in order.");
    require(output.size() == 3 && output[0].contains("101") && output[1].contains("102") && output[2].contains("acceptance is not confirmed"),
        "Logs must identify sends without claiming Minecraft acceptance.");

    fixture.write("send c2s 0x34 0005\nbad-command");

    require(runner.run(7, 772, fixture.source).contains("Line 2"), "The entire file must validate before a run starts.");
    require(sends == 2, "A later syntax error must not allow earlier sends.");
}

void test_stop_restart_and_rejection() {
    ScriptFileFixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 500\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; }, [](string) {});
    runner.run(2, 772, fixture.source);
    m1tmc::test::run_until(context, [&] { return sends != 0; }, "The first send must be queued before testing Stop.");

    require(sends == 1, "First send must execute before the delayed steps.");
    require(runner.stop().contains("not undone"), "Stop must explain queued sends remain queued.");

    context.restart();
    context.run();

    require(sends == 1, "Cancellation must suppress pending callbacks.");

    runner.run(2, 772, fixture.source);
    runner.stop();
    fixture.write("send c2s 0x34 0000");
    runner.run(2, 772, fixture.source);
    context.restart();
    context.run();

    require(sends == 2, "A cancelled generation must not execute after restart.");

    fixture.write("send c2s 0x34 0005\nsend c2s 0x34 0000");
    context.restart();
    std::size_t attempts = 0;
    ExperimentRunner failing(
        context,
        [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            ++attempts;
            return std::unexpected("Session closed");
        },
        [](string) {});
    failing.run(2, 772, fixture.source);
    context.run();

    require(attempts == 1 && failing.status().contains("failed at line 1"), "Rejected sends must stop all later steps.");

    context.restart();
    {
        ExperimentRunner destroyed(
            context,
            [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
                ++attempts;
                return 1;
            },
            [](string) {});
        destroyed.run(2, 772, fixture.source);
    }
    context.run();

    require(attempts == 1, "Destroyed runners must not retain live command callbacks.");
}

void test_restart_from_send_callback() {
    boost::asio::io_context context;
    ExperimentRunner* current = nullptr;
    std::vector<uint64_t> sessions;
    ExperimentRunner runner(
        context,
        [&](uint64_t number, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            sessions.push_back(number);
            if (number == 1) {
                current->stop();

                require(current->run(2, 772, "send c2s 52 0002").contains("started"), "An explicit restart inside a send callback must bind the new session.");

                return std::unexpected("The previous session closed.");
            }
            return 102;
        },
        [](string) {});
    current = &runner;

    require(runner.run(1, 772, "send c2s 52 0001\nsend c2s 52 0003").contains("started"), "The original callback fixture must start.");

    context.run();

    require(sessions == std::vector<uint64_t>{1, 2} && runner.status().contains("completed") && runner.status().contains("queued=1"),
        "An old send result must not fail the new run or execute retired steps.");
}

void test_session_closure_cancels_pending_steps() {
    for (const string source :
        {"wait 1000\nsend c2s 52 0000", "await s2c 10 1000\nsend c2s 52 0000", "packet slot c2s 52 0000\nreplace-next slot 1000\nsend slot"}) {
        boost::asio::io_context context;
        unsigned sends = 0;
        unsigned messages = 0;
        ReplacementCompletion completion;
        ExperimentRunner runner(
            context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> { return ++sends; },
            [&](string line) {
                if (line.contains("session closed")) {
                    ++messages;
                }
            },
            [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done,
                m1tmc::ExecutionPermission) -> expected<void, string> {
                completion = std::move(done);
                return {};
            },
            [](uint64_t) {});
        require(runner.run(7, 772, source).contains("started"), "Closure fixture must start with a pending wait.");

        m1tmc::test::run_until(context, [&] { return runner.snapshot().active_source_line != 0; },
            "The closure fixture must enter its pending operation before session closure.");
        const auto closed = runner.closed_observer();
        closed(8);

        require(!runner.status().contains("session closed"), "Another session's closure must not stop the selected script.");

        closed(7);
        closed(7);
        if (completion) {
            completion(42);
        }
        context.restart();
        context.run();

        require(sends == 0 && messages == 1 && runner.status().contains("session closed"),
            "Closure must cancel every pending wait and ignore stale replacement completions once.");
    }
}

void test_restart_from_output_callback() {
    boost::asio::io_context context;
    ExperimentRunner* current = nullptr;
    std::vector<uint64_t> sessions;
    bool restarted = false;
    ExperimentRunner runner(
        context,
        [&](uint64_t number, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            sessions.push_back(number);
            return 100 + number;
        },
        [&](string line) {
            if (!restarted && line.contains("send 101")) {
                restarted = true;
                current->stop();

                require(current->run(2, 772, "send c2s 52 0002").contains("started"), "An output callback may explicitly restart on another session.");
            }
        });
    current = &runner;
    runner.run(1, 772, "send c2s 52 0001\nsend c2s 52 0003");
    m1tmc::test::run_until(context, [&] { return sessions.size() >= 2; }, "The restarted run must queue its first send before the deadline.");

    require(sessions == std::vector<uint64_t>{1, 2}, "Output from an old run must not overwrite or delay the new run's scheduled first step.");

    context.restart();
    context.run();

    require(runner.status().contains("completed") && runner.status().contains("queued=1"), "The restarted script must retain only its own results.");
}

void test_destroy_from_send_callback() {
    boost::asio::io_context context;
    std::unique_ptr<ExperimentRunner> runner;
    auto owner = std::make_shared<int>(42);
    const std::weak_ptr<int> lifetime = owner;
    unsigned sends = 0;
    runner = std::make_unique<ExperimentRunner>(
        context,
        [owner, lifetime, &runner, &sends](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            const auto saved_lifetime = lifetime;
            auto* saved_sends = &sends;
            ++*saved_sends;
            runner.reset();

            require(!saved_lifetime.expired(), "Destroying the runner must retain the currently executing send callback's captures until return.");

            return 101;
        },
        [](string) {});
    const auto observe = runner->observer();
    const auto closed = runner->closed_observer();
    runner->run(7, 772, "send c2s 52 0001\nsend c2s 52 0002");
    owner.reset();
    context.run();
    observe(7, {});
    closed(7);

    require(!runner && sends == 1 && lifetime.expired(), "Destroyed runners must release active callbacks and leave retained observers harmless.");
}

}

int main() {
    return m1tmc::test::run([&] {
        test_packet_capture_parser();
        test_packet_capture_snapshot();
        test_packet_capture_multiple_matches();
        test_packet_capture_edit_and_limits();
        test_buffer_run();
        test_parser();
        test_local_execution();
        test_replacement_identity_deadline_and_framing();
        test_replacement_permission_isolation();
        test_conditional_one_shot_replacement();
        test_continuous_drop_across_protocols_and_directions();
        test_calculated_field_replacement_fails_open();
        test_registry_field_replacement_with_compression();
        test_typed_replacement_assignments_are_atomic();
        test_raw_replacement_bounds_and_validation();
        test_replacement_runner();
        test_inline_replacement_completion();
        test_completion_from_previous_step();
        test_restart_from_send_callback();
        test_session_closure_cancels_pending_steps();
        test_restart_from_output_callback();
        test_destroy_from_send_callback();
        test_conditions_and_repeat_parser();
        test_branch_execution();
        test_branch_await();
        test_values();
        test_variable_scripts();
        test_await_parser();
        test_await_matching();
        test_await_timeout_and_stop();
        test_packet_input_values();
        test_native_inputs();
        test_packet_event_state();
        test_handshake_packet_handlers();
        test_owned_login_packet_handlers();
        test_configuration_packet_handlers();
        test_structured_state();
        test_collection_iteration();
        test_conditional_iteration();
        test_templates();
        test_runner();
        test_protocol_binding();
        test_stop_restart_and_rejection();
        return 0;
    });
}
