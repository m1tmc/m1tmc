// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "scripting/JavaScriptRuntime.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <fstream>
#include <iostream>

namespace {

using m1tmc::JavaScriptLimits;
using m1tmc::JavaScriptRuntime;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using m1tmc::test::require;
using std::byte;
using std::string;
using std::chrono::milliseconds;
using std::filesystem::path;

struct ManualClock {
    std::atomic<std::int64_t> elapsed{0};

    auto now() const { return std::chrono::steady_clock::time_point(milliseconds(elapsed.load())); }
};

class Files {
public:
    Files() {
        static unsigned sequence = 0;
        root = std::filesystem::temp_directory_path() /
            ("m1tmc-js-modules-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + '-' + std::to_string(++sequence));
        require(std::filesystem::create_directory(root), "The module fixture must own a new directory.");
    }

    ~Files() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    path write(const string& name, const string& source) {
        const auto file = root / path(name);
        std::filesystem::create_directories(file.parent_path());
        std::ofstream output(file, std::ios::binary);
        output << source;
        require(output.good(), "The fixture source must be written completely.");
        return file;
    }

    path root;
};

auto finish(std::future<JavaScriptRuntime::Result> future) {
    require(
        future.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "Module loading and scheduling must complete within a finite host deadline.");
    return future.get();
}

void succeeded(JavaScriptRuntime::Result result) {
    if (!result) {
        throw std::runtime_error(result.error());
    }
}

void start_file(JavaScriptRuntime& runtime, const path& file) {
    succeeded(runtime.start());
    succeeded(finish(runtime.load_file(file)));
}

void settle(JavaScriptRuntime& runtime) {
    for (unsigned turn = 0; turn < 8; ++turn) {
        const auto result = finish(runtime.synchronize());
        if (!result) {
            for (const auto& message : runtime.take_messages()) {
                std::cerr << message.text << '\n';
            }
        }
        succeeded(result);
    }
}

auto packet(PlayPacketEventSource& source, unsigned slot = 5, std::uint64_t generation = 1) {
    auto event = source.make_received_event({52, {byte{0}, static_cast<byte>(slot)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    event.protocol_generation = generation;
    return event;
}

void dispatch(JavaScriptRuntime& runtime, PlayPacketEvent event) {
    PlayPacketEventDispatcher dispatcher(runtime.packet_sink(), {}, runtime.session_sink(), runtime.loss_sink());
    require(dispatcher.publish(std::move(event)), "Stateful automation must receive actual Community packet events through the dispatcher.");
    dispatcher.close();
    settle(runtime);
}

void invalidate(JavaScriptRuntime& runtime, const PlayPacketEventSource& source, std::uint64_t generation, bool closed) {
    PlayPacketEventDispatcher dispatcher(runtime.packet_sink(), {}, runtime.session_sink(), runtime.loss_sink());
    require(dispatcher.publish_session({source.identity(), {772, ProtocolState::Play, PacketDirection::ClientToServer}, generation, closed}),
        "Session state cleanup must follow the actual typed lifecycle path.");
    dispatcher.close();
    settle(runtime);
}

auto logs(JavaScriptRuntime& runtime) {
    std::vector<string> result;
    for (const auto& message : runtime.take_messages()) {
        require(!message.error, message.text);
        result.push_back(message.text);
    }
    return result;
}

void test_module_graph_and_cache() {
    Files files;
    const auto entry = files.write("project/main.mjs", R"JS(
        import {increment, metadata} from './lib/count er.js';
        import * as alias from './lib/../lib/count er.js';
        if (!import.meta.main || !import.meta.url.startsWith('file:///')) throw Error('entry metadata');
        if (metadata.main || !metadata.url.includes('count%20er.js')) throw Error('dependency metadata');
        if (increment() !== 1 || alias.increment() !== 2 || globalThis.evaluations !== 1) throw Error('module singleton');
        m1tmc.onPacket(async () => {
            const module = await import('./lib/count er.js');
            m1tmc.log('cached:' + module.increment() + ':' + m1tmc.runtimeStats().loadedSourceFiles);
        });
    )JS");
    const auto dependency = files.write("project/lib/count er.js", R"JS(
        globalThis.evaluations = (globalThis.evaluations ?? 0) + 1;
        let count = 0;
        export function increment() { return ++count; }
        export const metadata = import.meta;
    )JS");
    JavaScriptRuntime runtime;
    start_file(runtime, entry);
    require(runtime.snapshot().loaded_source_files == 2 && runtime.snapshot().loaded_source_bytes > 0,
        "Canonical module aliases must share one cached source and one module instance.");
    std::filesystem::remove(dependency);
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    require(logs(runtime) == std::vector<string>{"cached:3:2"}, "Already imported modules must remain immutable and usable after their source is removed.");

    Files cyclic;
    const auto cycle = cyclic.write("main.js", "import {get} from './a.js'; m1tmc.log(get());");
    cyclic.write("a.js", "import {suffix} from './b.js'; export const prefix = 'A'; export function get() { return prefix + suffix(); }");
    cyclic.write("b.js", "import {prefix} from './a.js'; export function suffix() { return prefix === 'A' ? 'B' : '?'; }");
    JavaScriptRuntime other;
    start_file(other, cycle);
    require(logs(other) == std::vector<string>{"AB"}, "ES-module cycles, exports and .js entry detection must use QuickJS semantics.");
}

void test_import_errors_and_boundaries() {
    const std::vector<string> forbidden{
        "node:fs", "std", "os", "https://example.invalid/a.js", "/tmp/a.js", "../outside.js", "./data.json", "./plugin.so", "./bad\\name.js", "./missing.js"};
    for (const auto& name : forbidden) {
        Files files;
        files.write("outside.js", "throw Error('outside executed');");
        const auto entry = files.write("project/main.mjs", "import " + nlohmann::json(name).dump() + ";");
        JavaScriptRuntime runtime;
        succeeded(runtime.start());
        const auto result = finish(runtime.load_file(entry));
        const auto expected = name == "./missing.js" ? "project/missing.js" : name;
        require(!result && result.error().find(expected) != string::npos,
            "Import errors must identify the failed specifier '" + name +
                "' without executing out-of-scope code: " + (result ? "unexpected success" : result.error()));
    }
    Files files;
    const auto entry = files.write("main.mjs", "import './broken.js';");
    files.write("broken.js", "export function {");
    JavaScriptRuntime syntax;
    succeeded(syntax.start());
    const auto failure = finish(syntax.load_file(entry));
    require(!failure && failure.error().find("broken.js") != string::npos && failure.error().find("SyntaxError") != string::npos,
        "Imported syntax errors must retain the module filename and useful exception information.");

    files.write("main.mjs", "import value from './broken.js' with {type: 'json'};");
    JavaScriptRuntime attributes;
    succeeded(attributes.start());
    const auto unsupported = finish(attributes.load_file(entry));
    require(
        !unsupported && unsupported.error().find("import attributes") != string::npos, "Unsupported import types must not be silently treated as JavaScript.");

    JavaScriptRuntime memory_only;
    succeeded(memory_only.start());
    const auto denied = finish(memory_only.load("import './module.js';", "virtual.mjs"));
    require(
        !denied && denied.error().find("load_file") != string::npos, "Programmatic source loading must not implicitly grant access to the working directory.");
}

void test_symlinks_and_regular_files() {
    Files files;
    files.write("outside.js", "throw Error('outside executed');");
    const auto entry = files.write("project/main.mjs", "import './alias.js';");
    std::error_code error;
    std::filesystem::create_symlink(files.root / "outside.js", files.root / "project/alias.js", error);
    if (!error) {
        JavaScriptRuntime runtime;
        succeeded(runtime.start());
        const auto result = finish(runtime.load_file(entry));
        require(!result && result.error().find("outside the entry directory") != string::npos, "Symlinks must not escape the source root.");
    } else {
        std::cout << "SKIP: symlink creation unavailable: " << error.message() << '\n';
    }
    std::filesystem::create_directory(files.root / "directory.js");
    JavaScriptRuntime directory;
    succeeded(directory.start());
    const auto result = finish(directory.load_file(files.root / "directory.js"));
    require(!result && result.error().find("regular file") != string::npos, "Directories must not be opened as JavaScript source streams.");

    const auto legacy = files.write("legacy.script", "m1tmc.log('legacy');");
    JavaScriptRuntime global;
    start_file(global, legacy);
    require(logs(global) == std::vector<string>{"legacy"}, "Explicit legacy script files must retain their previous extension-independent behavior.");
}

void test_state_isolation_and_cleanup() {
    JavaScriptRuntime runtime({}, 7);
    succeeded(runtime.start());
    succeeded(finish(runtime.load(R"JS(
        const retained = new Map();
        class State {
            constructor() { this.count = 0; this.samples = []; this.cache = new Map(); }
        }
        m1tmc.onPacket(packet => {
            if (!m1tmc.isSessionActive(packet)) {
                try { m1tmc.sessionState(packet); } catch (error) { m1tmc.log(error.name); }
                return;
            }
            const state = m1tmc.sessionState(packet, () => new State());
            const again = m1tmc.sessionState(packet, () => { throw Error('duplicate initializer'); });
            if (state !== again || !(state instanceof State)) throw Error('ordinary state object identity');
            if (retained.has(packet.sessionId) && packet.protocolGeneration === '2' && retained.get(packet.sessionId) === state) throw Error('old state reused');
            retained.set(packet.sessionId, state);
            state.count += 1;
            state.samples.push(packet.payload[1]);
            state.cache.set('self', state);
            m1tmc.log(packet.protocolGeneration + ':' + state.count + ':' + m1tmc.runtimeStats().sessionStates);
        });
    )JS")));
    PlayPacketEventSource first;
    PlayPacketEventSource second;
    dispatch(runtime, packet(first));
    dispatch(runtime, packet(second));
    dispatch(runtime, packet(first));
    require(logs(runtime) == std::vector<string>{"1:1:1", "1:1:2", "1:2:2"},
        "Independent sessions must preserve their own objects, classes, Maps and arrays across ordinary packets.");
    invalidate(runtime, first, 2, false);
    dispatch(runtime, packet(first, 6, 2));
    require(logs(runtime) == std::vector<string>{"2:1:2"}, "A protocol-generation change must create fresh state without resetting another session.");
    invalidate(runtime, first, 2, true);
    dispatch(runtime, packet(first, 6, 2));
    require(logs(runtime) == std::vector<string>{"SessionInvalidatedError"}, "Closed sessions and late old packets must not recreate state.");
    invalidate(runtime, second, 1, true);
    runtime.close();
    require(runtime.snapshot().stopped, "Session state teardown must complete cleanly after every session closes.");
}

void test_state_factories_and_diagnostics() {
    JavaScriptRuntime runtime({}, 2);
    succeeded(runtime.start());
    succeeded(finish(runtime.load(R"JS(
        const remove = m1tmc.onPacket(packet => {
            remove();
            try {
                m1tmc.sessionState(packet, () => m1tmc.sessionState(packet));
                throw Error('recursive initializer accepted');
            } catch (error) {
                if (!(error instanceof TypeError)) throw error;
            }
            if (m1tmc.runtimeStats().sessionStates !== 0) throw Error('failed state retained');
            if (m1tmc.sessionState(packet, () => undefined) !== undefined) throw Error('undefined state');
            m1tmc.sessionState(packet, () => { throw Error('undefined state reinitialized'); });
            if (m1tmc.isSessionActive({...packet, proxyGeneration: 'stale'}) || m1tmc.isSessionActive(null)) throw Error('invalid context accepted');
            const wait = m1tmc.waitPacket(() => true, {session: packet});
            wait.catch(error => {
                if (error.operation !== 'waitPacket' || error.sessionId !== packet.sessionId || error.protocolGeneration !== '1' || error.proxyGeneration !== '2') throw Error('operation provenance');
                const stats = m1tmc.runtimeStats();
                if (stats.sessionStates !== 0 || stats.pendingPacketWaits !== 0 || stats.memoryUsedBytes <= 0 || stats.memoryLimitBytes !== 33554432) throw Error('runtime statistics');
                m1tmc.log(error.name);
            });
        });
    )JS")));
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    invalidate(runtime, source, 1, true);
    require(logs(runtime) == std::vector<string>{"SessionInvalidatedError"},
        "State release must precede asynchronous rejection handlers, with useful operation identity and statistics.");
}

void test_limits_and_async_modules() {
    for (unsigned kind = 0; kind < 4; ++kind) {
        Files files;
        const string main = "import './helper.js';";
        const string helper = "export const value = 7;";
        const auto entry = files.write("main.mjs", main);
        files.write("helper.js", helper);
        JavaScriptLimits limits;
        if (kind == 0) {
            limits.module_files = 1;
        } else if (kind == 1) {
            limits.module_bytes = main.size() + helper.size() - 1;
        } else if (kind == 2) {
            limits.source_bytes = main.size();
        } else {
            limits.module_files = 2;
            limits.module_bytes = main.size() + helper.size();
            limits.source_bytes = helper.size();
        }
        JavaScriptRuntime runtime(limits);
        succeeded(runtime.start());
        const auto result = finish(runtime.load_file(entry));
        if (kind == 3) {
            succeeded(result);
            require(runtime.snapshot().loaded_source_files == 2 && runtime.snapshot().loaded_source_bytes == main.size() + helper.size(),
                "Sources exactly at the file and byte budgets must remain usable.");
        } else {
            require(
                !result && result.error().find("limit") != string::npos, "Module file, aggregate-byte and individual-source budgets must each be enforced.");
        }
    }

    Files files;
    const auto entry = files.write("main.mjs", "await m1tmc.delay(10); throw Error('after-await failure');");
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    start_file(runtime, entry);
    require(runtime.snapshot().pending_timers == 1, "Top-level await must suspend on the existing scheduler without blocking script loading.");
    clock.elapsed = 10;
    require(!finish(runtime.synchronize()), "A later entry-module rejection must terminate the runtime.");
    runtime.close();
    const auto errors = runtime.take_messages();
    require(!errors.empty() && errors.back().error && errors.back().text.find("after-await failure") != string::npos &&
            errors.back().text.find("main.mjs") != string::npos,
        "Asynchronous module failures must retain source filename and stack details.");

    files.write("main.mjs", "try { await import('./absent.js'); } catch (error) { m1tmc.log('caught:' + error.name); }");
    JavaScriptRuntime recovered;
    start_file(recovered, entry);
    require(logs(recovered) == std::vector<string>{"caught:ReferenceError"}, "A handled dynamic import failure must permit normal continuation.");
}

void test_bundled_program() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    start_file(runtime, path(M1TMC_JAVASCRIPT_EXAMPLE_DIRECTORY) / "main.mjs");
    PlayPacketEventSource first;
    PlayPacketEventSource second;
    dispatch(runtime, packet(first));
    dispatch(runtime, packet(second, 3));
    dispatch(runtime, packet(first, 6));
    require(logs(runtime) == std::vector<string>{first.identity() + ": slot 5 -> 6"},
        "The real multi-module program must independently analyze and await related packet fields per session.");
    dispatch(runtime, packet(first, 6));
    invalidate(runtime, first, 1, true);
    dispatch(runtime, packet(second, 4));
    require(logs(runtime) == std::vector<string>{first.identity() + ": waitPacket SessionInvalidatedError", second.identity() + ": slot 3 -> 4"},
        "A disconnected session must clean up without disrupting another session's pending algorithm.");
    dispatch(runtime, packet(second, 4));
    clock.elapsed = 5000;
    settle(runtime);
    require(logs(runtime) == std::vector<string>{second.identity() + ": waitPacket TimeoutError"},
        "The example must handle exact asynchronous deadlines using the shared scheduler.");
    runtime.close();
    require(runtime.snapshot().stopped && runtime.snapshot().pending_timers == 0, "Closing a multi-module program must clear all callbacks and pending work.");
}

void test_module_callback_failures_and_cancellation() {
    Files files;
    const auto entry = files.write("main.mjs", "import {observe} from './helper.js'; m1tmc.onPacket(observe);");
    files.write("helper.js", "export async function observe() { await m1tmc.delay(0); throw Error('imported callback failure'); }");
    JavaScriptRuntime runtime;
    start_file(runtime, entry);
    PlayPacketEventSource source;
    require(runtime.publish(packet(source)), "An imported async callback must receive the ordinary packet path.");
    bool failed = false;
    for (unsigned turn = 0; turn < 8 && !failed; ++turn) {
        failed = !finish(runtime.synchronize());
    }
    require(failed, "An unhandled imported callback rejection must stop delivery.");
    runtime.close();
    const auto messages = runtime.take_messages();
    require(!messages.empty() && messages.back().error && messages.back().text.find("imported callback failure") != string::npos &&
            messages.back().text.find("helper.js:1") != string::npos,
        "Async callback diagnostics must retain the dependency filename and line.");

    files.write("helper.js", "m1tmc.log('module active'); while (true) {} export function observe() {}");
    JavaScriptLimits limits;
    limits.turn_time = std::chrono::seconds(2);
    JavaScriptRuntime cancelled(limits);
    succeeded(cancelled.start());
    auto loading = cancelled.load_file(entry);
    bool active = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!active && std::chrono::steady_clock::now() < deadline) {
        for (const auto& message : cancelled.take_messages()) {
            active = active || message.text == "module active";
        }
        std::this_thread::yield();
    }
    cancelled.cancel();
    const auto result = finish(std::move(loading));
    cancelled.close();
    require(active && !result && cancelled.snapshot().stopped && !cancelled.publish(packet(source)),
        "Host cancellation must interrupt active dependency evaluation and reject retained event endpoints.");
}

}

int main() {
    const std::vector<std::pair<const char*, void (*)()>> tests{{"module graph and cache", test_module_graph_and_cache},
        {"import boundaries", test_import_errors_and_boundaries}, {"symlinks and regular files", test_symlinks_and_regular_files},
        {"session state", test_state_isolation_and_cleanup}, {"factories and diagnostics", test_state_factories_and_diagnostics},
        {"limits and async modules", test_limits_and_async_modules}, {"bundled program", test_bundled_program},
        {"module callback failures and cancellation", test_module_callback_failures_and_cancellation}};
    try {
        for (const auto& [name, test] : tests) {
            std::cout << "RUN: " << name << std::endl;
            test();
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
