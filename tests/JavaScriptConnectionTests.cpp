// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"
#include "TestSupport.hpp"
#include "app/ConnectionService.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <fstream>
#include <iostream>
#include <mutex>

namespace {

using m1tmc::ConnectionService;
using m1tmc::JavaScriptRuntime;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using m1tmc::ProxyOptions;
using m1tmc::test::require;
using std::byte;
using std::string;

class ScriptFile {
public:
    explicit ScriptFile(const string& source) {
        static unsigned sequence = 0;
        path = std::filesystem::temp_directory_path() /
            ("m1tmc-javascript-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++sequence) + ".js");
        std::ofstream output(path, std::ios::binary);
        output << source;
        require(output.good(), "The script fixture must be written completely.");
    }

    ~ScriptFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    ProxyOptions options() const {
        ProxyOptions result;
        result.script_path = path;
        result.play_log = m1tmc::PlayLogMode::None;
        return result;
    }

    std::filesystem::path path;
};

class Service : public ConnectionService {
public:
    using ConnectionService::ConnectionService;
    using ConnectionService::start_events;
    auto dispatcher() const { return observations ? observations->dispatcher() : nullptr; }
    auto runtime() const { return javascript; }

    void drain() {
        observations->dispatcher()->close();
        auto barrier = javascript->synchronize();
        require(barrier.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "The real dispatcher and JavaScript worker must drain promptly.");
        const auto result = barrier.get();
        if (!result) {
            throw std::runtime_error(result.error());
        }
    }
};

class Output : public std::streambuf {
public:
    Output() : previous(std::cout.rdbuf(this)) {}
    ~Output() { std::cout.rdbuf(previous); }

    string text() {
        std::lock_guard lock(mutex);
        return contents;
    }

protected:
    std::streamsize xsputn(const char* data, std::streamsize size) override {
        std::lock_guard lock(mutex);
        contents.append(data, static_cast<std::size_t>(size));
        return size;
    }

    int_type overflow(int_type value) override {
        if (!traits_type::eq_int_type(value, traits_type::eof())) {
            const auto character = traits_type::to_char_type(value);
            xsputn(&character, 1);
        }
        return traits_type::not_eof(value);
    }

private:
    std::streambuf* previous;
    std::mutex mutex;
    string contents;
};

auto received(PlayPacketEventSource& source, int id = 52, std::vector<byte> payload = {byte{0}, byte{5}}) {
    return source.make_received_event({id, std::move(payload)}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
}

void test_options_and_load_failures() {
    const std::vector<std::string_view> arguments{
        "--mode", "offline-intercept", "--script", "monitor file.js", "--play-log", "none", "127.0.0.1", "25565", "localhost", "25566"};
    const auto options = m1tmc::parse_proxy_options(arguments);
    require(options && options->script_path == "monitor file.js",
        "The normal Community CLI must accept an explicit JavaScript file independently of packet logging.");
    Service unconfigured;
    unconfigured.start_events();
    require(!unconfigured.runtime(), "Normal proxy use must not create or execute JavaScript implicitly.");
    unconfigured.stop_proxy();

    for (const auto& source : {string("function {"), string("throw new Error('load failure')"), string(256 * 1024 + 1, ' ')}) {
        ScriptFile file(source);
        Service service(file.options());
        bool failed = false;
        try {
            service.start_events();
        } catch (const std::runtime_error& error) {
            failed = string(error.what()).find("JavaScript") != string::npos;
        }
        require(failed && !service.dispatcher(), "Invalid, throwing and oversized script files must fail startup before packet delivery.");
        service.stop_proxy();
    }
    ScriptFile file("");
    auto missing = file.options();
    missing.script_path = file.path.string() + ".missing";
    Service service(missing);
    bool failed = false;
    try {
        service.start_events();
    } catch (const std::runtime_error&) {
        failed = true;
    }
    require(failed, "A missing explicit script must not silently start an unmonitored proxy.");
}

void test_service_delivery_decoding_and_provenance() {
    Output output;
    ScriptFile file(R"JS(
        let count = 0;
        const retained = [];
        m1tmc.onPacket(packet => {
            if (packet.proxyGeneration !== '1' || packet.protocolVersion !== 772 || packet.state !== 'play') throw Error('context');
            if (packet.protocolGeneration !== '17') throw Error('observed generation');
            if (!(packet.payload instanceof Uint8Array)) throw Error('bytes');
            if (packet.origin === 'received' && packet.id === 52 && packet.payload.length === 2) {
                const field = packet.decoded.fields.find(field => field.name === 'slotId');
                if (packet.decoded.status !== 'complete' || field.integer !== '5' || field.offset !== 0 || field.length !== 2) throw Error('decoded field');
            }
            if (packet.id === 9999 && (packet.name !== null || packet.decoded.status !== 'unknown' || packet.payload[0] !== 91)) throw Error('unknown');
            if (packet.decodeError !== null && (packet.decoded.status !== 'malformed' || packet.decoded.fields.length)) throw Error('malformed');
            if ((packet.delivery || packet.interception) && packet.decoded !== null) throw Error('secondary event');
            retained.push(packet);
            if (retained[0].payload.join(',') !== '0,5') throw Error('lifetime');
            m1tmc.log(JSON.stringify({count: ++count, session: packet.sessionId, sequence: packet.sequence, origin: packet.origin}));
        });
    )JS");
    Service service(file.options());
    service.start_events();
    auto dispatcher = service.dispatcher();
    PlayPacketEventSource first;
    PlayPacketEventSource second;
    auto packet = received(first);
    packet.protocol_generation = 17;
    require(dispatcher->publish(packet), "Production output dispatch must accept the original received observation.");
    packet.original.payload[1] = byte{99};
    const auto context = packet.original.context;
    const auto deliver = [&](m1tmc::PlayPacketEvent event) {
        event.protocol_generation = 17;
        return dispatcher->publish(std::move(event));
    };
    require(deliver(received(first, 9999, {byte{91}})), "Unknown packets must remain observable.");
    require(deliver(received(first, 52, {byte{0}})), "Malformed packet payloads must remain observable with errors.");
    require(deliver(received(second)), "Independent sessions must retain distinct source identities.");
    require(deliver(first.make_injected_event({52, {byte{0}, byte{5}}}, context)), "Injected events must retain their explicit provenance.");
    require(deliver(first.make_interception_event(context, 52, 1, "forward", 1, 2)),
        "Interception feedback must remain distinguishable from original observations.");
    require(deliver(first.make_delivery_event(1, context, 52, true, "")), "Delivery feedback must retain its source identity.");
    service.drain();
    require(service.runtime()->snapshot().processed_packets == 7 && dispatcher->sink_failures() == 0,
        "One output event must cause exactly one script delivery, without duplicate subscriptions.");
    require(service.status_lines().front().find("processed 7") != string::npos, "The existing status surface must report scripting health.");
    service.stop_proxy();
    const auto log = output.text();
    require(log.find("JavaScript: {\"count\":7") != string::npos && log.find(first.identity()) != string::npos && log.find(second.identity()) != string::npos &&
            log.find("JavaScript error:") == string::npos,
        "The actual asynchronous CLI/TUI reporting path must expose logs and isolated session identities.");
}

void test_restart_shutdown_and_errors() {
    Output output;
    ScriptFile file("m1tmc.onPacket(p => m1tmc.log(p.proxyGeneration + ':' + p.sequence));");
    Service service(file.options());
    PlayPacketEventSource source;
    service.start_events();
    const auto old_dispatcher = service.dispatcher();
    const auto old_runtime = service.runtime();
    const auto old_sink = old_runtime->packet_sink();
    require(old_dispatcher->publish(received(source)), "An active subscription must accept an event.");
    service.drain();
    service.stop_proxy();
    require(old_runtime->snapshot().stopped && !old_sink(received(source)), "Stopping the proxy must terminate callbacks and invalidate retained endpoints.");
    service.start_events();
    require(
        !old_dispatcher->publish(received(source)) && !old_sink(received(source)), "Old dispatch and runtime callbacks must not reach a replacement runtime.");
    require(service.dispatcher()->publish(received(source)), "A manually restarted proxy must create a new subscription.");
    service.drain();
    require(service.runtime()->snapshot().processed_packets == 1, "The replacement runtime must receive only its own packet deliveries.");
    auto active_dispatcher = service.dispatcher();
    service.stop_proxy();
    require(!active_dispatcher->publish(received(source)), "Retained dispatchers must be harmless after teardown.");
    require(output.text().find("JavaScript: 3:") != string::npos, "Restarted runtime identity and globals must be fresh, without old deliveries.");
    service.stop_proxy();

    ScriptFile throwing("m1tmc.onPacket(() => { throw Error('callback failure'); });");
    Service failing(throwing.options());
    failing.start_events();
    require(failing.dispatcher()->publish(received(source)), "Callback errors must be tested through the actual application subscription.");
    failing.dispatcher()->close();
    auto barrier = failing.runtime()->synchronize();
    require(barrier.wait_for(std::chrono::seconds(3)) == std::future_status::ready && !barrier.get(),
        "Callback failure must stop script delivery, not crash the application.");
    failing.stop_proxy();
    require(output.text().find("JavaScript error: Error: callback failure") != string::npos,
        "Callback exceptions must reach the normal log output, including at shutdown.");
}

void test_backpressure_and_raw_limits() {
    Output output;
    ScriptFile file("m1tmc.onPacket(p => m1tmc.log(p.payload.length));");
    Service service(file.options());
    service.start_events();
    PlayPacketEventSource source;
    auto large = received(source, 9999, std::vector<byte>(65537, byte{1}));
    require(service.dispatcher()->publish(std::move(large)), "The normal event output queue must accept a packet above the script-specific payload budget.");
    require(service.dispatcher()->publish(received(source)), "An oversized scripting event must not break subsequent ordinary delivery.");
    service.drain();
    const auto status = service.runtime()->snapshot();
    require(
        status.dropped_packets == 1 && status.processed_packets == 1, "Script budgets must drop only the unsupported event without altering packet output.");
    service.stop_proxy();
    require(
        output.text().find("JavaScript dropped events: 1") != string::npos, "Script-side event loss must be reported explicitly through the CLI/TUI output.");
}

void test_idle_reporting_and_teardown() {
    Output output;
    ScriptFile file("m1tmc.log('idle output'); m1tmc.onPacket(() => {});");
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        Service service(file.options());
        service.start_events();
        auto dispatcher = service.dispatcher();
        if (cycle == 0) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (output.text().find("JavaScript: idle output") == string::npos && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            require(output.text().find("JavaScript: idle output") != string::npos,
                "The output worker must report script logs while idle, without running the proxy I/O context or waiting for another packet.");
        }
        service.stop_proxy();
        PlayPacketEventSource source;
        require(!dispatcher->publish(received(source)), "Teardown must cancel idle reporting and close retained event subscriptions.");
    }
}

void test_async_proxy_stop() {
    Output output;
    ScriptFile file(R"JS(
        setTimeout(() => m1tmc.log('unexpected timer'), 86400000);
        m1tmc.onPacket(async first => {
            const next = await m1tmc.waitPacket(packet => packet.id === first.id, {session: first, timeoutMs: 86400000});
            m1tmc.log('unexpected continuation');
        });
    )JS");
    Service service(file.options());
    service.start_events();
    const auto runtime = service.runtime();
    PlayPacketEventSource source;
    auto packet = received(source);
    packet.protocol_generation = 1;
    require(service.dispatcher()->publish(std::move(packet)), "Application-owned scripting must accept an observation that starts asynchronous work.");
    service.drain();
    require(runtime->snapshot().pending_timers == 2, "The application runtime must retain the timer and future packet timeout independently.");
    service.stop_proxy();
    require(runtime->snapshot().stopped && runtime->snapshot().pending_timers == 0 && output.text().find("unexpected") == string::npos,
        "Proxy stop must dispose pending timers and asynchronous continuations without running them.");
}

void test_file_modules_and_session_state() {
    Output output;
    ScriptFile helper(R"JS(
        export function count(packet) {
            const state = m1tmc.sessionState(packet, () => ({observations: 0}));
            return ++state.observations;
        }
    )JS");
    ScriptFile entry(
        "import {count} from './" + helper.path.filename().string() + "'; m1tmc.onPacket(packet => m1tmc.log(packet.sessionId + ':' + count(packet)));");
    Service service(entry.options());
    service.start_events();
    PlayPacketEventSource first;
    PlayPacketEventSource second;
    for (auto* source : {&first, &second, &first}) {
        auto event = received(*source);
        event.protocol_generation = 1;
        require(service.dispatcher()->publish(std::move(event)), "File-backed modules must receive the real application event subscription.");
    }
    service.drain();
    require(service.runtime()->snapshot().loaded_source_files == 2 && service.runtime()->snapshot().processed_packets == 3,
        "The application must load its entry and dependency once without duplicating packet delivery.");
    service.stop_proxy();
    const auto log = output.text();
    require(log.find("JavaScript: " + first.identity() + ":1") != string::npos && log.find("JavaScript: " + first.identity() + ":2") != string::npos &&
            log.find("JavaScript: " + second.identity() + ":1") != string::npos && log.find("JavaScript error:") == string::npos,
        "The normal script option must support imported functions and independent session state.");
}

void test_encrypted_proxy_delivery() {
    Output output;
    ScriptFile file(R"JS(
        m1tmc.onPacket(p => {
            if (p.origin !== 'received' || p.injected || p.proxyGeneration !== '1') throw Error('original provenance');
            if (p.protocolGeneration === null || BigInt(p.protocolGeneration) < 1n) throw Error('protocol generation');
            if (p.name === 'held_item_slot') {
                const field = p.decoded.fields.find(f => f.name === 'slotId');
                if (p.direction !== 'c2s' || p.protocolVersion !== 772 || p.decoded.status !== 'complete') throw Error('live context');
                m1tmc.log('slot:' + field.integer + ':' + p.payload.join(','));
            } else if (p.id === 32767) {
                if (p.decoded.status !== 'unknown') throw Error('unknown schema');
                m1tmc.log('unknown:' + p.payload[0]);
            }
        });
    )JS");
    Service service(file.options());
    service.start_events();
    {
        m1tmc::test::proxy::Fixture fixture(m1tmc::ProxyMode::AgentIntercept, service.dispatcher());
        fixture.enter_play();
        const auto slot = m1tmc::test::proxy::framed({52, {byte{0}, byte{7}}}, m1tmc::test::proxy::COMPRESSION);
        fixture.client_packet(slot);
        fixture.expect_upstream(slot);
        const auto unknown = m1tmc::test::proxy::framed({32767, {byte{91}}}, m1tmc::test::proxy::COMPRESSION);
        fixture.server_packet(unknown);
        fixture.expect_client(unknown);
    }
    service.drain();
    require(service.runtime()->snapshot().processed_packets == 3, "The live proxy path must not duplicate original events.");
    service.stop_proxy();
    const auto log = output.text();
    require(log.find("JavaScript: slot:5:0,5") != string::npos && log.find("JavaScript: slot:7:0,7") != string::npos &&
            log.find("JavaScript: unknown:91") != string::npos && log.find("JavaScript error:") == string::npos,
        "Real encrypted/compressed forwarding must deliver each original packet once to the application script without modifying forwarded bytes.");
}

}

int main(int argc, char** argv) {
    if (argc == 2 && string(argv[1]) == "--sockets") {
        try {
            test_encrypted_proxy_delivery();
        } catch (const boost::system::system_error& error) {
            if (error.code() == boost::system::errc::operation_not_permitted) {
                std::cerr << "Sandbox blocked encrypted socket integration: " << error.what() << '\n';
                return 77;
            }
            throw;
        }
        return 0;
    }
    test_options_and_load_failures();
    test_service_delivery_decoding_and_provenance();
    test_restart_shutdown_and_errors();
    test_backpressure_and_raw_limits();
    test_idle_reporting_and_teardown();
    test_async_proxy_stop();
    test_file_modules_and_session_state();
}
