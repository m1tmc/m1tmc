#include "ExperimentTestSupport.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <sqlite3.h>
#include <thread>

namespace {

using namespace m1tmc;
using namespace std::chrono_literals;
using m1tmc::test::require;
using nlohmann::json;
using std::string;

void storage(const std::filesystem::path& file) {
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
)";

    boost::asio::io_context context;
    ExperimentRunner runner(context, {}, {});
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
    require(result.phase == ExperimentPhase::Completed && result.datasets.committed == 2, result.message);
    const auto& rows = result.shown_values->at(12)->value;

    require(rows.size() == 2 && rows[1]["x"] == 9007199254740993LL && rows[1]["name"].is_null(), "Queries must see earlier writes without rounding.");

    sqlite3* db = nullptr;
    require(sqlite3_open(file.string().c_str(), &db) == SQLITE_OK, "Reopen the database independently.");

    for (const string mode : {"delete", "wal"}) {
        const auto pragma = "PRAGMA journal_mode=" + mode;
        require(sqlite3_exec(db, pragma.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "Set the fixture journal mode.");
        require(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK, "Hold the database writer.");

        const auto busy = execute();
        require(busy.phase == ExperimentPhase::Failed && busy.datasets.committed == 0, "Contention must fail within the worker deadline.");
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);

        result = execute();
        require(result.phase == ExperimentPhase::Completed && result.datasets.committed == 2, result.message);
        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &statement, nullptr);
        require(sqlite3_step(statement) == SQLITE_ROW && mode == reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)), "Preserve the journal mode.");
        sqlite3_finalize(statement);
    }

    sqlite3_close(db);
    require(!parse_experiment_script("dataset a table \"t\" (\"ID\": number, \"id\": string)\ninsert a {}"), "Column names must be distinct.");
    require(!parse_experiment_script("dataset a table \"t\" (\"x\": number)\ninsert a {x: 1, y: 2}"), "Literal rows cannot silently discard undeclared columns.");
    require(!parse_experiment_script("dataset a table \"t\" (\"x\": number)\nquery rows from a limit 201"), "Queries must be bounded.");
    require(!parse_experiment_script("dataset a table \"t\" (\"x\": number)\nintercept c2s 52 500 as p pass"), "Inline rules must stay isolated.");
}

void delivery() {
    boost::asio::io_context context;
    ExperimentRunner first(context, {}, {});
    ExperimentRunner second(context, {}, {});
    ProgramAccess access;
    access.delivery = std::make_shared<DeliveryQueue>();
    const string program = "webhook \"updates\" http {text: \"test\"}";
    const auto denied = first.run(0, 772, program, nullptr, {}, {}, access);
    require(!first.snapshot().active() && denied.contains("Authorize"), "Programs cannot create destinations.");
    require(!validate_destination({WebhookKind::Http, "http://example.invalid/", {}}), "Cleartext is limited to loopback.");
    require(!validate_destination({WebhookKind::Http, "http://127.0.0.1/", "bad\r\nvalue"}), "Credentials must fit on one header line.");

    std::atomic<bool> attempted = false;
    access.destinations["updates"] = {WebhookKind::Http, 1000, false, [&](const auto&, const auto&, const auto& cancelled) {
        attempted = true;
        const auto deadline = std::chrono::steady_clock::now() + 2s;

        while (!cancelled && std::chrono::steady_clock::now() < deadline) {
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
    require(limited.phase == ExperimentPhase::Failed && limited.deliveries.throttled == 1 && first.snapshot().active(), "Independent programs share destination rate limits.");

    first.stop();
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
    require(failed.phase == ExperimentPhase::Completed && failed.deliveries.failed == 1, "Completed evaluation must report a failed HTTP response separately.");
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
)m1t"
#ifdef M1TMC_HAS_JAVASCRIPT
        "    javascript scale (n: number = count) -> (answer: number) using \"x => ({answer: x.n * 2})\"\n"
#else
        "    let scale = {answer: count * 2}\n"
#endif
        R"m1t(    if sizes.changed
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

    ExperimentRunner runner(context, {}, {}, {}, {}, [&](auto) { return session; });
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

        storage(directory / "samples.sqlite");
        handlers(directory / "slots.sqlite");
        delivery();

        std::filesystem::remove_all(directory);
        return 0;
    });
}
