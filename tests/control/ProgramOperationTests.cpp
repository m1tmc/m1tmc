// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <fstream>
#include <sqlite3.h>
#include <thread>

namespace {

using namespace m1tmc;
using namespace std::chrono_literals;
using m1tmc::test::require;
using nlohmann::json;
using std::string;

void storage(const std::filesystem::path& file) {
    const auto multiline = parse_program(R"(let keys = [
    {name: "Red ]", values: [
        1,
        2
    ]},
    {name: "Green [", values: []}
]
show keys)");
    require(multiline && multiline->steps.size() == 2 && multiline->steps.front().line == 1 && multiline->steps.back().line == 8,
        "Keep physical source positions across nested collections and ignore brackets inside strings.");
    require(!parse_program("let keys = [\n1,\n2\nshow keys"), "Reject an unfinished list.");

    const string source = R"(dataset samples table "stats" ("x": integer, "name": string optional)
function save(n: number) -> number
    if n > 0
        insert samples {x: n}
    end
    return n
end
for each x in [1, 0, 9007199254740993]
    let value = save(x)
end
query rows from samples limit 10
show rows
query recent from samples latest limit 1
show recent
)";

    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    ProgramAccess access;
    access.datasets["samples"] = file;
    runner.run(0, 772, source);

    require(!runner.snapshot().run_id && !std::filesystem::exists(file), "Missing permissions cannot create a database.");

    const auto execute = [&] {
        context.restart();
        const auto started = runner.run(0, 772, source, nullptr, {}, {}, access);
        require(runner.snapshot().active(), started);
        context.run_for(3s);
        return runner.snapshot();
    };

    auto result = execute();
    require(result.phase == ProgramPhase::Completed && result.datasets.committed == 2, result.message);
    const auto& rows = result.shown_values->at(12)->value;

    require(rows.size() == 2 && rows[1]["x"] == 9007199254740993LL && rows[1]["name"].is_null(), "Queries must see earlier writes without rounding.");
    require(result.shown_values->at(14)->value == json::array({rows[1]}), "Apply the row limit after sorting newest first.");

    sqlite3* db = nullptr;
    require(sqlite3_open(file.string().c_str(), &db) == SQLITE_OK, "Reopen the database independently.");

    for (const string mode : {"delete", "wal"}) {
        const auto pragma = "PRAGMA journal_mode=" + mode;
        require(sqlite3_exec(db, pragma.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "Set the fixture journal mode.");
        require(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK, "Hold the database writer.");

        const auto busy = execute();
        require(busy.phase == ProgramPhase::Failed && busy.datasets.committed == 0, "Contention must fail within the worker deadline.");
        require(!busy.failure_source_line && !busy.message.contains("line 0") && busy.message.contains("Close other writers"),
            "A locked database during setup must explain recovery without blaming a source line.");
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);

        result = execute();
        require(result.phase == ProgramPhase::Completed && result.datasets.committed == 2, result.message);
        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &statement, nullptr);
        require(sqlite3_step(statement) == SQLITE_ROW && mode == reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)), "Preserve the journal mode.");
        sqlite3_finalize(statement);
    }

    sqlite3_close(db);
    const string history = R"(budget 512
dataset events table "events" ("ROWID": integer, "_rowid_": integer)
for each n in range(205) limit 205
    insert events {ROWID: 205 - n, _rowid_: 0}
end
query recent from events latest limit 2
show recent
)";
    access.datasets["events"] = file;
    context.restart();
    const auto started = runner.run(0, 772, history, nullptr, {}, {}, access);
    require(runner.snapshot().active(), started);
    context.run_for(3s);
    const auto recent = runner.snapshot();
    require(recent.phase == ProgramPhase::Completed && recent.datasets.committed == 205, recent.message);
    require(recent.shown_values->at(7)->value == json::parse(R"([{"ROWID":1,"_rowid_":0},{"ROWID":2,"_rowid_":0}])"),
        "Read past the first 200 writes using the unshadowed SQLite row ID.");
    require(!parse_program(R"(dataset a table "t" ("RowID": number, "_rowid_": number, "oid": number)
query rows from a latest limit 1)"), "Never silently sort by a user column.");
    require(!parse_program("dataset a table \"t\" (\"x\": number)\nquery rows from a latest limit 201"), "Latest queries must also be bounded.");
    require(!parse_program("dataset a table \"t\" (\"ID\": number, \"id\": string)\ninsert a {}"), "Column names must be distinct.");
    require(!parse_program("dataset a table \"t\" (\"x\": number)\ninsert a {x: 1, y: 2}"), "Literal rows cannot silently discard undeclared columns.");
    require(!parse_program("dataset a table \"t\" (\"x\": number)\nquery rows from a limit 201"), "Queries must be bounded.");
    require(!parse_program("dataset a table \"t\" (\"x\": number)\nintercept c2s 52 500 as p pass"), "Inline rules must stay isolated.");
}

void observation_failure(const std::filesystem::path& file, bool oversized) {
    DatasetDefinitions definitions{{"samples", {{}, {{"first", "string"}, {"second", "string"}}}}};
    DatasetLocations locations{{"samples", file}};
    ProgramStorage store(definitions, locations, {{"id", "sample"}, {"workflow", "test"}});
    const int count = oversized ? 140 : 1;
    const json values{{"first", string(4000, 'x')}, {"second", string(4000, 'y')}};

    for (int i = 0; i < count; ++i) {
        const auto evidence = json::array({
            1,
            0,
            "test",
            "1",
            "1",
            772,
            "1",
            "play",
            "serverbound",
            std::to_string(i),
            52,
            "slot",
            2,
            nullptr,
            nullptr,
            "complete",
            "",
            "{}",
            oversized ? values.dump() : R"({"first":false,"second":"ok"})",
            "packet"
        });

        require(store.insert({"samples", 3, values, evidence}).has_value(), "Queue observation rows before reading.");
    }

    store.query("samples", 200, 4);
    store.finish(false);
    store.join();

    const auto status = store.status();
    const auto expected = oversized ? "query exceeds" : "declared type of first";
    require(status.closed && status.line == 4 && status.failure.contains(expected), "Retain the original query diagnostic. " + status.failure);
    require(!store.take_result() && status.committed == static_cast<std::uint64_t>(count) && !status.pending(), "Never publish a partial query or undo earlier commits.");

    sqlite3* db = nullptr;
    require(sqlite3_open_v2(file.string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "Inspect a failed observation file.");
    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(db, "SELECT state,reason,(SELECT count(*) FROM records),stats_json FROM collection", -1, &statement, nullptr);
    require(sqlite3_step(statement) == SQLITE_ROW, "The collection must remain readable.");
    const string state = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
    const string reason = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
    const auto rows = sqlite3_column_int(statement, 2);
    const auto stats = json::parse(reinterpret_cast<const char*>(sqlite3_column_text(statement, 3)));
    sqlite3_finalize(statement);
    sqlite3_close(db);

    require(state == "failed" && reason.contains(expected) && rows == count && stats.at("committed") == count, "Store the failed state and keep all committed observations.");

    ProgramStorage refused(definitions, locations, {{"id", "retry"}, {"workflow", "test"}});
    refused.finish(false);
    refused.join();
    require(refused.status().failure.contains("did not close cleanly"), "Do not append to failed evidence.");
}

void observation_interruption(const std::filesystem::path& file, bool cancel) {
    DatasetDefinitions definitions{{"samples", {{}, {{"first", "string"}}}}};
    DatasetLocations locations{{"samples", file}};
    ProgramStorage store(definitions, locations, {{"id", "first"}, {"workflow", "test"}});
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!store.status().ready && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(2ms);
    }
    require(store.status().ready, "Open the observation database before interference.");

    sqlite3* db = nullptr;
    require(sqlite3_open(file.string().c_str(), &db) == SQLITE_OK, "Open a second connection.");
    if (!cancel) {
        require(sqlite3_exec(db, "ALTER TABLE collection ADD COLUMN unexpected TEXT", nullptr, nullptr, nullptr) == SQLITE_OK, "Change the active observation schema.");
    }
    sqlite3_close(db);

    store.query("samples", 1, 7);
    store.finish(cancel);
    store.join();
    const auto status = store.status();
    require(status.closed && !store.take_result(), "Interrupted reads cannot publish a result.");

    if (cancel) {
        require(status.failure.empty(), "Cancellation must release the read transaction.");
        ProgramStorage reopened(definitions, locations, {{"id", "second"}, {"workflow", "test"}});
        reopened.finish(false);
        reopened.join();
        require(reopened.status().failure.empty(), "Reopen a collection after a clean stop.");
    } else {
        require(status.line == 7 && status.failure.starts_with("Observation schema changed") && status.failure.contains("unconfirmed"), "Do not update altered tables or lose the original error.");
    }
}

void storage_failure_before_cancellation(const std::filesystem::path& directory) {
    const auto first = directory / "first.sqlite";
    const auto second = directory / "second.sqlite";
    const DatasetDefinition schema{{}, {{"value", "number"}}};
    ProgramStorage store({{"first", schema}, {"second", schema}}, {{"first", first}, {"second", second}}, {{"id", "failure"}, {"workflow", "test"}});
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!store.status().ready && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(2ms);
    }
    require(store.status().ready, "Both observation databases must be open.");

    sqlite3* db = nullptr;
    require(sqlite3_open(second.string().c_str(), &db) == SQLITE_OK, "Open the second database independently.");
    require(sqlite3_exec(db, "ALTER TABLE collection ADD COLUMN unexpected TEXT", nullptr, nullptr, nullptr) == SQLITE_OK, "Invalidate the second observation schema.");
    sqlite3_close(db);

    require(sqlite3_open(first.string().c_str(), &db) == SQLITE_OK, "Open the first database independently.");
    require(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK, "Hold finalization while the runner observes the write failure.");
    require(store.insert({"second", 7, {{"value", 42}}, {}}).has_value(), "Queue the write to the altered database.");
    while (store.status().failure.empty() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(2ms);
    }
    const auto failed = store.status();
    const auto late = store.insert({"second", 8, {{"value", 43}}, {}});
    store.finish(true);
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    store.join();

    require(!failed.closed && failed.failure.starts_with("Observation schema changed"), "The failed write must be visible before finalization.");
    require(!late, "A failed storage worker must reject new rows during cleanup.");
    const auto result = store.status();
    require(result.closed && result.failed == 1 && result.cancelled == 0 && !result.pending(), "Stopping after a write failure must preserve the failed row count.");
}

void show_limits() {
    boost::asio::io_context context;
    std::vector<string> lines;
    ProgramRunner runner(context, {}, [&](string line) {
        if (line.starts_with("Script line ")) {
            lines.push_back(std::move(line));
        }
    });
    const auto source = "budget 16384\nwhile false limit 2048\n    break\nend\nshow range(40)\nshow {a: {b: {c: {d: 2}}}}\nshow \"" + string(127, 'a') + "星\"\nshow [1, 2]";
    const auto started = runner.run(0, 772, source);
    require(runner.snapshot().active(), started);
    context.run();
    const auto result = runner.snapshot();
    require(result.phase == ProgramPhase::Completed && lines.size() == 4, result.message);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        const auto& entry = *result.shown_values->at(index + 5);
        require(entry.truncated == (index < 3) && lines[index].ends_with(entry.display()), "Show the bounded preview at its statement.");
        require(entry.display().starts_with("[truncated] ") == entry.truncated, "Label incomplete results before the value.");
    }
    require(parse_program("budget 16384\nwhile false limit 5461\nshow 1\nend").has_value(), "The condition, show and end fit exactly in the largest budget.");
    require(!parse_program("budget 16384\nwhile false limit 5462\nshow 1\nend"), "Include the last condition check when reserving loop steps.");
    require(!parse_program("budget 16384\nwhile false limit 16385\nshow 1\nend"), "Reject while limits beyond the largest execution budget.");
    require(!parse_program("budget 16384\nfor each n in [] limit 1025\nshow 1\nend"), "Iteration retains its smaller collection bound.");
}

void query_functions(const std::filesystem::path& file) {
    const string source = R"(dataset samples table "stats" ("x": integer)
function save(n: number) -> number
    insert samples {x: n}
    wait 1
    query rows from samples limit 10
    return length(rows)
end
function collect(start: number) -> object
    let counts = []
    for each n in [0, 1]
        let index = save(start + n)
        counts = append(counts, index)
    end
    return {counts: counts}
end
let report = {z: collect(9007199254740993), a: save(3)}
insert samples {x: save(4) + save(5)} where save(6) > 0
show false and save(7) > 0
query rows from samples limit 10
show report
show rows
)";

    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    ProgramAccess access;
    access.datasets["samples"] = file;

    const auto program = parse_program(source);
    require(program && !std::filesystem::exists(file), program ? "Checking a program cannot open storage." : program.error());

    const auto denied = runner.run(0, 772, source);
    require(denied.contains("Authorize") && !std::filesystem::exists(file), "Function calls cannot bypass dataset grants.");

    const auto started = runner.run(0, 772, source, nullptr, {}, {}, access);
    require(runner.snapshot().active(), started);
    context.run_for(3s);
    const auto result = runner.snapshot();

    require(result.phase == ProgramPhase::Completed && !result.outputs_pending() && result.datasets.committed == 7, result.message);
    const auto& shown = *result.shown_values;
    require(shown.at(20)->value == json{{"z", {{"counts", {1, 2}}}}, {"a", 3}}, "Object fields must run in source order across nested queries.");

    json values = json::array();
    for (const auto& row : shown.at(21)->value) {
        values.push_back(row.at("x"));
    }

    require(
        values == json::array({9007199254740993ULL, 9007199254740994ULL, 3, 6, 4, 5, 11}),
        "Each selected operand must insert exactly once, with the filter before the row and no work on the skipped branch."
    );
}

void preparation(const std::filesystem::path& file) {
    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    ProgramAccess access;
    access.datasets["samples"] = file;
    const string source = R"(input amount number
dataset samples table "stats" ("value": integer)
every 20ms limit 1
    insert samples {value: amount}
end
)";
    auto permission = std::make_shared<std::atomic<bool>>(true);
    const auto message = runner.run(0, 772, source, nullptr, permission, {{"amount", 7}}, access, ProgramStart::Prepare);
    require(runner.snapshot().preparing, message);

    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!runner.snapshot().datasets.ready && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }

    std::this_thread::sleep_for(40ms);
    context.poll();
    const auto prepared = runner.snapshot();
    require(prepared.datasets.ready && !prepared.datasets.accepted && !prepared.handlers.front().invoked, "Preparation must not start timers or insert rows.");

    context.restart();
    require(runner.activate().value_or(false) && !runner.activate(), "A prepared definition can activate only once.");
    context.run_for(1s);
    const auto done = runner.snapshot();
    require(done.phase == ProgramPhase::Completed && done.datasets.committed == 1 && !done.outputs_pending(), done.message);

    runner.run(0, 772, "show 1", nullptr, permission, {}, {}, ProgramStart::Prepare);
    permission->store(false);
    require(!runner.activate(), "Revocation must win over deferred activation.");
    runner.stop();

    require(!parse_program("on packet any\nwebhook \"out\" http event\nend"), "Whole packets cannot be posted directly.");
    const std::string result = "await-result r c2s 52 100\nwebhook \"out\" http ";
    require(parse_program(result + "{outcome: r.status, count: r.candidates, missing: r.lost}").has_value(), "Wait outcomes can be reported separately from the packet.");
    require(!parse_program(result + "{value: r.packet}"), "A wait result cannot expose a whole packet to a webhook.");
    require(!parse_program(result + "{value: r.packet.payload}"), "A wait result cannot expose raw packet bytes to a webhook.");

    require(!parse_program("on packet any\nwebhook \"out\" http {v: event.payload}\nend"), "Packet payloads require protection in textual programs.");
    require(!parse_program("on packet any\nlet copy = event\nwebhook \"out\" http copy\nend"), "Aliasing a whole packet must preserve the outbound check.");
    require(parse_program("every 1s\nwebhook \"out\" http {n: event.tick}\nend").has_value(), "Timer metadata is available to output programs.");
    require(parse_program("on packet any\nwebhook \"out\" http {v: event.payloadSize}\nend").has_value(), "Packet size is selectable metadata.");
}

void recipient_access(const std::filesystem::path& file) {
    const string shared = "12345678-1234-4234-8234-123456789abc";
    const string local = "87654321-4321-4321-8321-cba987654321";
    const json destination{{"kind", "http"}, {"endpoint", "http://127.0.0.1:8123/test"}};
    json settings{{"webhooks", {{local, destination}}}};
    const auto load = [&] {
        std::ofstream(file) << settings.dump();
        return load_program_access(file);
    };

    auto access = load();
    require(access && access->destinations.contains(local) && !access->destinations.contains(shared), "A local grant cannot authorize a different program name.");

    settings["webhook_bindings"] = {{shared, local}};
    access = load();
    require(access && access->destinations.size() == 1 && access->destinations.at(shared).destination == local, "Expose only the explicitly bound requirement.");
    require(access->delivery->stats().accepted == 0, "Reading private bindings cannot send anything.");

    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    const auto rejected = runner.run(0, 772, "webhook \"" + shared + "\" discord \"message\"", nullptr, {}, {}, *access);
    require(!runner.snapshot().run_id && rejected.contains("Authorize"), "An HTTP grant cannot satisfy Discord.");

    settings["webhook_bindings"][shared] = "unknown";
    require(!load(), "Reject an unresolved local ID.");
    settings["webhook_bindings"] = json::array();
    require(!load(), "Invalid bindings must not fall back to authorizing all destinations.");
    settings["webhook_bindings"] = json::object();
    const auto refused = load();
    require(refused && !refused->delivery && refused->destinations.empty(), "An empty binding set must deny all deliveries.");
}

void destination_turnover() {
    const WebhookBinding binding{WebhookKind::Http, 1000, false, [](const auto&, const auto&, const auto&) {
        return WebhookResponse{204};
    }};
    const auto retire = [&](DeliveryQueue& queue, int count) {
        for (int i = 0; i < count; ++i) {
            const auto name = std::to_string(i);
            require(queue.begin(name, {{name, binding}}), "Admit a temporary destination.");
            queue.end(name);
        }
    };

    for (int count : {254, 255, 256}) {
        DeliveryQueue queue;
        retire(queue, count);
        require(queue.begin("new", {{"a", binding}, {"b", binding}}), "Admit both destinations together.");
        require(queue.authorized("new"), "Cleanup must retain all incoming bindings after " + std::to_string(count) + " destinations.");
        queue.end("new");
    }

    std::promise<void> entered;
    std::promise<void> release;
    auto ready = entered.get_future();
    auto resume = release.get_future();
    DeliveryQueue queue;
    const WebhookBinding blocked{WebhookKind::Http, 1000, false, [&](const auto&, const auto&, const auto& cancelled) {
        entered.set_value();
        resume.wait_for(5s);
        return WebhookResponse{0, false, false, cancelled.load()};
    }};
    require(queue.begin("old", {{"slow", blocked}}) && queue.submit("old", "notice", "slow", WebhookKind::Http, "{}"), "Start a delivery.");
    require(ready.wait_for(2s) == std::future_status::ready, "Wait for the in-flight callback.");
    auto settlement = queue.end("old");
    std::this_thread::sleep_for(1050ms);
    retire(queue, 300);
    const auto pending = queue.stats("old").pending();
    const bool reused = queue.begin("old", {{"slow", binding}});
    release.set_value();
    require(settlement.wait_for(2s) == std::future_status::ready, "Delivery must settle after cancellation.");
    const auto final = settlement.get();
    require(pending == 1 && !reused && final.cancelled == 1 && final.uncertain == 1 && !final.pending(), "Preserve ownership until callback completion.");
    require(queue.stats("old").cancelled == 1 && !queue.stats().pending(), "Retire only after pending delivery has settled.");
    require(queue.begin("old", {{"slow", binding}}) && !queue.submit("old", "notice", "slow", WebhookKind::Http, "{}"), "Retain throttling after callback completion.");
    queue.end("old");
}

void delivery() {
    boost::asio::io_context context;
    ProgramRunner first(context, {}, {});
    ProgramRunner second(context, {}, {});
    ProgramAccess access;
    access.delivery = std::make_shared<DeliveryQueue>();
    const string program = "webhook \"updates\" http {text: \"test\"}";
    const auto denied = first.run(0, 772, program, nullptr, {}, {}, access);
    require(!first.snapshot().active() && denied.contains("Authorize"), "Programs cannot create destinations.");
    require(!validate_destination({WebhookKind::Http, "http://example.invalid/", {}}), "Cleartext is limited to loopback.");
    require(!validate_destination({WebhookKind::Http, "http://127.0.0.1/", "bad\r\nvalue"}), "Credentials must fit on one header line.");

    std::atomic<bool> attempted = false;
    std::atomic<bool> release = false;
    access.destinations["updates"] = {WebhookKind::Http, 1000, false, [&](const auto&, const auto&, const auto& cancelled) {
        attempted = true;
        const auto deadline = std::chrono::steady_clock::now() + 2s;

        while (!release && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }

        return WebhookResponse{0, false, false, cancelled.load()};
    }};

    first.run(0, 772, program, nullptr, {}, {}, access);
    context.run_for(100ms);
    const auto submitting = first.snapshot();
    require(attempted && submitting.active() && submitting.deliveries.pending() == 1, "Acceptance cannot claim external success.");

    second.run(0, 772, program, nullptr, {}, {}, access);
    context.run_for(100ms);
    const auto limited = second.snapshot();
    require(limited.phase == ProgramPhase::Failed && limited.deliveries.throttled == 1 && first.snapshot().active(), "Independent programs share destination rate limits.");

    first.stop();
    const auto stopping = first.snapshot();
    require(!stopping.active() && stopping.outputs_pending(), "Stopping must retain unresolved delivery evidence.");
    first.run(0, 772, "show 1");
    require(first.snapshot().run_id == stopping.run_id, "A pending delivery cannot be overwritten by a new program.");

    release = true;
    const auto deadline = std::chrono::steady_clock::now() + 2s;

    while (first.snapshot().deliveries.pending() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }

    const auto stopped = first.snapshot();
    require(stopped.deliveries.cancelled == 1 && stopped.deliveries.uncertain == 1 && !stopped.deliveries.succeeded, "Cancellation during delivery leaves acceptance uncertain.");

    access.destinations["other"] = {WebhookKind::Http, 1000, false, [](const auto&, const auto&, const auto&) {
        return WebhookResponse{403};
    }};

    context.restart();
    second.run(0, 772, "webhook \"other\" http {text: \"test\"}", nullptr, {}, {}, access);
    context.run_for(1s);
    const auto failed = second.snapshot();
    require(failed.phase == ProgramPhase::Completed && failed.deliveries.failed == 1, "Completed evaluation must report a failed HTTP response separately.");
}

void notify_once() {
    const string source = R"(function notify(message: string)
    if message == ""
        return
    end
    wait 1
    webhook "notice" discord message
end
function summarize() -> number
    call notify("@everyone sample")
    return 42
end
call notify("")
show summarize()
)";

    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    ProgramAccess access;
    access.delivery = std::make_shared<DeliveryQueue>();
    std::vector<json> messages;
    access.destinations["notice"] = {WebhookKind::Http, 1000, false, [&](const auto& body, const auto&, const auto&) {
        messages.push_back(json::parse(body));
        return WebhookResponse{204};
    }};

    const auto checked = parse_program(source);
    require(checked && checked->webhooks.at("notice") == WebhookKind::Discord, "Reachable nested calls must require their actual destination kind.");
    runner.run(0, 772, source, nullptr, {}, {}, access);
    require(!runner.snapshot().run_id && messages.empty(), "An HTTP grant cannot authorize a Discord operation.");

    access.destinations.at("notice").kind = WebhookKind::Discord;
    const auto started = runner.run(0, 772, source, nullptr, {}, {}, access);
    require(runner.snapshot().active(), started);
    context.run_for(3s);
    runner.wait_for_outputs();

    const auto result = runner.snapshot();
    require(
        result.phase == ProgramPhase::Completed &&
        result.shown_values->begin()->second->value == 42 &&
        result.deliveries.succeeded == 1 &&
        !result.outputs_pending() &&
        messages.size() == 1 &&
        messages.front().at("content") == "@everyone sample" &&
        messages.front().at("allowed_mentions").at("parse") == json::array() &&
        messages.front().at("tts") == false,
        "A suspended call must submit one message with mentions disabled and retain its caller's result."
    );
}

void handlers(const std::filesystem::path& file) {
    const string source = R"m1t(dataset samples table "slots" ("known": boolean, "size": integer)
state count = 0

on packet serverbound id 52
    count = count + 1
    history sizes number value event.payloadSize
    window traffic 5s value event.payloadSize
    insert samples {known: sizes.known, size: traffic.sum}
end

on packet clientbound
    history sizes number value event.payloadSize
    let scale = {answer: count * 2}
    if sizes.changed
        webhook "alerts" http {previous: sizes.previous, doubled: scale.answer}
    end
end
)m1t";

    boost::asio::io_context context;
    PlayPacketEventSource input;
    SessionSnapshot session{7, ProtocolState::Play, 772, true, true};
    session.identity = input.identity();
    session.protocol_generation = 3;
    json posted;
    ProgramAccess access;
    access.datasets["samples"] = file;
    access.delivery = std::make_shared<DeliveryQueue>();
    access.destinations["alerts"] = {WebhookKind::Http, 1000, false, [&](const auto& body, const auto&, const auto&) {
        posted = json::parse(body);
        return WebhookResponse{204};
    }};

    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return session; });
    const auto enabled = runner.run(7, 772, source, nullptr, {}, {}, access);
    require(runner.snapshot().active(), enabled);

    auto slot = input.make_received_event({52, {std::byte{0}, std::byte{3}}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    slot.protocol_generation = 3;
    auto reply = input.make_received_event({65535, {std::byte{5}}}, {772, ProtocolState::Play, PacketDirection::ServerToClient});
    reply.protocol_generation = 3;
    const auto publish = runner.observer();

    publish(7, slot);
    publish(7, reply);
    context.run_for(350ms);

    const auto result = runner.snapshot();
    require(result.active() && result.datasets.committed == 1 && result.deliveries.succeeded == 1, runner.status());
    require(posted == json{{"previous", 2}, {"doubled", 2}}, "Both handlers share history and state.");

    publish(7, reply);
    slot.sequence = reply.sequence + 1;
    slot.received_at = std::chrono::steady_clock::now();
    slot.dropped_events_before = 4;
    publish(7, slot);
    context.run_for(150ms);

    const auto lost = runner.snapshot();
    require(lost.temporal.ordering == 1 && lost.temporal.resets > 0 && lost.datasets.committed == 2, runner.status());
    require(lost.histories.at(0).last.at("known") == false && lost.histories.at(1).last.at("complete") == false, "Lost observations break comparable history.");

    ++session.protocol_generation;
    context.run_for(250ms);
    require(!runner.snapshot().active(), "A program bound to the old protocol generation must stop.");
}

}

int main() {
    return m1tmc::test::run([] {
        const auto directory = m1tmc::test::temporary_directory("m1tmc-program-");

        preparation(directory / "prepared.sqlite");
        storage(directory / "samples.sqlite");
        observation_failure(directory / "oversized.sqlite", true);
        observation_failure(directory / "invalid.sqlite", false);
        observation_interruption(directory / "cancelled.sqlite", true);
        observation_interruption(directory / "changed.sqlite", false);
        storage_failure_before_cancellation(directory);
        show_limits();
        recipient_access(directory / "private.json");
        destination_turnover();
        query_functions(directory / "function.sqlite");
        handlers(directory / "slots.sqlite");
        delivery();
        notify_once();

        std::filesystem::remove_all(directory);
        return 0;
    });
}
