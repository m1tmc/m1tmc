// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramData.hpp"
#include "control/ObservationDatabase.hpp"
#include "control/Program.hpp"
#include "control/ProgramValue.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace m1tmc {

using nlohmann::json;
using std::string;
using std::runtime_error;
using std::filesystem::path;

string dataset_identifier_key(string name) {
    for (auto& ch : name) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }

    return name;
}

std::optional<string> DatasetDefinition::row_id() const {
    for (const auto* alias : {"rowid", "_rowid_", "oid"}) {
        if (!table || std::ranges::none_of(columns, [&](const auto& column) { return dataset_identifier_key(column.name) == alias; })) {
            return alias;
        }
    }

    return {};
}

static bool valid_identifier(const string& name) {
    return name.size() <= 128 &&
        name.find_first_not_of(' ') != string::npos &&
        std::ranges::none_of(name, [](unsigned char ch) { return ch < 32 || ch == 127; });
}

bool valid_dataset_table(const string& name) {
    return valid_identifier(name) && !dataset_identifier_key(name).starts_with("sqlite_");
}

string dataset_input_type(const string& type) {
    if (type == "integer_text") {
        return "string";
    }

    return type == "real" || type == "integer" ? "number" : type;
}

string dataset_storage_type(const string& type) {
    static const std::map<string, string> types{
        {"integer", "INTEGER"},
        {"integer_text", "INTEGER"},
        {"boolean", "INTEGER"},
        {"real", "REAL"},
        {"number", "ANY"},
        {"bytes", "BLOB"},
        {"list", "TEXT"},
        {"object", "TEXT"},
        {"string", "TEXT"}
    };

    if (!types.contains(type)) {
        throw std::invalid_argument("Unknown dataset column type.");
    }

    return types.at(type);
}

std::optional<std::int64_t> decimal_integer(const string& text) {
    std::int64_t result;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);

    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return {};
    }

    return result;
}

void validate_dataset(const DatasetDefinition& definition) {
    if (definition.table && !valid_dataset_table(*definition.table)) {
        throw std::invalid_argument("Invalid or reserved dataset table name.");
    }

    if (definition.columns.empty() || definition.columns.size() > 32) {
        throw std::invalid_argument("A dataset requires 1 to 32 columns.");
    }

    std::set<string> names;

    for (const auto& column : definition.columns) {
        if (!valid_identifier(column.name) || !names.insert(definition.table ? dataset_identifier_key(column.name) : column.name).second) {
            throw std::invalid_argument("Use distinct, nonempty column names of up to 128 bytes.");
        }

        if (!definition.table && !program_input_placeholder(column.type)) {
            throw std::invalid_argument("Observation columns require native types.");
        }

        dataset_storage_type(column.type);
    }
}

std::optional<string> dataset_value_error(const DatasetColumn& column, const json& value) {
    if (column.optional && value.is_null()) {
        return {};
    }

    if (!program_input_matches(value, dataset_input_type(column.type))) {
        return "Value has an incompatible type.";
    }

    if (column.type == "integer_text" && !decimal_integer(value.get_ref<const string&>())) {
        return "Expected signed 64-bit decimal text.";
    }

    if (column.type == "integer" && value.is_number_float() &&
        (std::abs(value.get<double>()) > 9007199254740991.0 || std::trunc(value.get<double>()) != value.get<double>())) {
        return "Expected an exact signed integer. Use integer_text for decimal text.";
    }

    if (value.is_number_unsigned() && value.get<std::uint64_t>() > INT64_MAX) {
        return "Unsigned value exceeds SQLite's signed 64-bit range.";
    }

    if (column.type == "real" && std::abs(value.get<double>()) > 9007199254740991.0) {
        return "Unsafe conversion to a real column.";
    }

    return {};
}

namespace {

string identifier(const string& name) {
    string result = "\"";

    for (char ch : name) {
        result += ch;
        if (ch == '"') {
            result += ch;
        }
    }

    return result + '"';
}

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

[[noreturn]] void database_error(sqlite3* db) {
    switch (sqlite3_errcode(db)) {
        case SQLITE_BUSY:
        case SQLITE_LOCKED:
            throw runtime_error("The database is locked. Close other writers and try again.");
        case SQLITE_FULL:
            throw runtime_error("The database or disk is full. Free space or choose another database.");
        case SQLITE_READONLY:
            throw runtime_error("The database is read only. Choose a writable file and folder.");
        default:
            throw runtime_error(sqlite3_errmsg(db));
    }
}

void execute(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        database_error(db);
    }
}

class Transaction {
public:
    explicit Transaction(sqlite3* db, const char* begin = "BEGIN IMMEDIATE") : db(db) {
        execute(db, begin);
    }

    ~Transaction() {
        if (!sqlite3_get_autocommit(db)) {
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() {
        execute(db, "COMMIT");
    }

private:
    sqlite3* db;
};

Connection open_file(const path& file, bool writable) {
    if (!file.is_absolute() || file.native().find(path::value_type{}) != path::string_type::npos) {
        throw runtime_error("Choose an absolute dataset path.");
    }

    static std::mutex creation;
    std::lock_guard lock(creation);
    bool created = false;

    if (writable && !std::filesystem::exists(file)) {
        std::ofstream reservation(file, std::ios::binary | std::ios::noreplace);
        created = reservation.is_open();
    }

    const auto name = file.u8string();
    sqlite3* raw = nullptr;
    const int flags = writable ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY;
    const auto code = sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &raw, flags | SQLITE_OPEN_NOMUTEX, nullptr);
    Connection db(raw, sqlite3_close);

    if (code != SQLITE_OK) {
        throw runtime_error("Cannot open the configured SQLite database. Check the file and folder permissions.");
    }

    sqlite3_busy_timeout(raw, 500);
    sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 2 * 1024 * 1024);
    execute(raw, "PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON");

    if (created) {
        execute(raw, "PRAGMA journal_mode=WAL");
    }

    if (writable) {
        execute(raw, "PRAGMA synchronous=FULL");
    }

    return db;
}

class Statement {
public:
    Statement(sqlite3* db, const string& sql) : db(db) {
        check(sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr));
    }

    ~Statement() {
        sqlite3_finalize(stmt);
    }

    void check(int code) const {
        if (code != SQLITE_OK) {
            database_error(db);
        }
    }

    bool next() {
        const auto code = sqlite3_step(stmt);

        if (code == SQLITE_ROW) {
            return true;
        }

        if (code != SQLITE_DONE) {
            database_error(db);
        }

        return false;
    }

    void bind(int index, const json& value, const string& type = {}) {
        if (value.is_null()) {
            check(sqlite3_bind_null(stmt, index));
        } else if (type == "integer_text") {
            check(sqlite3_bind_int64(stmt, index, *decimal_integer(value.get_ref<const string&>())));
        } else if (value.is_boolean()) {
            check(sqlite3_bind_int(stmt, index, value.get<bool>()));
        } else if (value.is_number_integer() || type == "integer") {
            check(sqlite3_bind_int64(stmt, index, value.get<std::int64_t>()));
        } else if (value.is_number_float()) {
            check(sqlite3_bind_double(stmt, index, value.get<double>()));
        } else if (type == "bytes") {
            const auto bytes = value.get<std::vector<unsigned char>>();

            if (bytes.empty()) {
                check(sqlite3_bind_zeroblob(stmt, index, 0));
            } else {
                check(sqlite3_bind_blob(stmt, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT));
            }
        } else {
            const auto text = value.is_string() ? value.get<string>() : value.dump();
            check(sqlite3_bind_text(stmt, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT));
        }
    }

    string text(int i) const {
        const auto* data = sqlite3_column_text(stmt, i);
        return data ? string(reinterpret_cast<const char*>(data), sqlite3_column_bytes(stmt, i)) : string{};
    }

    json value(int i, const string& type) const {
        switch (sqlite3_column_type(stmt, i)) {
            case SQLITE_INTEGER: {
                const auto n = sqlite3_column_int64(stmt, i);

                if (type == "integer_text") {
                    return std::to_string(n);
                }

                if (type == "boolean" && (n == 0 || n == 1)) {
                    return n == 1;
                }

                return n;
            }
            case SQLITE_FLOAT:
                return sqlite3_column_double(stmt, i);
            case SQLITE_TEXT:
                if (type == "object" || type == "list") {
                    auto parsed = json::parse(text(i), nullptr, false);
                    if (parsed.is_discarded()) {
                        throw runtime_error("Existing dataset value is invalid JSON.");
                    }
                    return parsed;
                }
                return text(i);
            case SQLITE_BLOB: {
                const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(stmt, i));
                const auto count = sqlite3_column_bytes(stmt, i);
                return count ? json(std::vector<unsigned char>(data, data + count)) : json::array();
            }
            default:
                return nullptr;
        }
    }

    sqlite3_stmt* stmt = nullptr;

private:
    sqlite3* db;
};

int pragma(sqlite3* db, const string& name) {
    Statement query(db, "PRAGMA " + name);
    query.next();
    return sqlite3_column_int(query.stmt, 0);
}

void check_triggers(sqlite3* db, const string& table) {
    Statement triggers(db, "SELECT 1 FROM sqlite_schema WHERE type='trigger' AND tbl_name=? COLLATE NOCASE");
    triggers.bind(1, table);

    if (triggers.next()) {
        throw runtime_error("Table " + table + " has triggers that could change the submitted rows.");
    }
}

void prepare_table(sqlite3* db, const DatasetDefinition& definition, bool create) {
    if (pragma(db, "application_id") == 0x4d314444) {
        throw runtime_error("Use separate files for custom tables and packet observations.");
    }

    const auto& table = *definition.table;
    Statement existing(db, "SELECT type, strict FROM pragma_table_list WHERE schema='main' AND name=? COLLATE NOCASE");
    existing.bind(1, table);

    if (!existing.next()) {
        if (create) {
            string sql = "CREATE TABLE main." + identifier(table) + " (";

            for (const auto& column : definition.columns) {
                sql += identifier(column.name) + " " + dataset_storage_type(column.type);
                sql += column.optional ? "," : " NOT NULL,";
            }

            sql.back() = ')';
            execute(db, (sql + " STRICT").c_str());
        }
        return;
    }

    if (existing.text(0) != "table") {
        throw runtime_error("Choose an ordinary SQLite table.");
    }

    check_triggers(db, table);
    Statement fields(db, "SELECT name,type,\"notnull\",pk,hidden FROM pragma_table_xinfo(?,'main') ORDER BY cid");
    fields.bind(1, table);

    for (const auto& column : definition.columns) {
        const auto type = dataset_storage_type(column.type);

        if (!fields.next() ||
            fields.text(0) != column.name ||
            sqlite3_stricmp(fields.text(1).c_str(), type.c_str()) != 0 ||
            fields.text(4) != "0" ||
            (type == "ANY" && existing.text(1) != "1") ||
            (column.optional && (fields.text(2) != "0" || fields.text(3) != "0"))) {
            throw runtime_error("Table " + table + " does not match column " + column.name + ".");
        }
    }

    if (fields.next()) {
        throw runtime_error("Table " + table + " has extra columns.");
    }
}

std::int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

class Output {
public:
    Output(const DatasetDefinition& definition, const path& file, json metadata)
        : schema(definition), connection(open_file(file, true)), db(connection.get()) {
        Transaction transaction(db);

        if (schema.table) {
            prepare_table(db, schema, true);
            string names;
            string parameters;

            for (const auto& column : schema.columns) {
                if (!names.empty()) {
                    names += ',';
                    parameters += ',';
                }

                names += identifier(column.name);
                parameters += '?';
            }

            insert = "INSERT OR ABORT INTO main." + identifier(*schema.table) + "(" + names + ") VALUES(" + parameters + ")";
            select = "SELECT " + names + " FROM main." + identifier(*schema.table);
        } else {
            open_observations(std::move(metadata));
            insert = INSERT_OBSERVATION;
            select = "SELECT computed_values_json FROM records WHERE computed_values_json IS NOT NULL";
        }

        version = pragma(db, "schema_version");
        transaction.commit();
    }

    void open_observations(json metadata) {
        metadata["columns"] = json::array();

        for (const auto& column : schema.columns) {
            metadata["columns"].push_back({{"name", column.name}, {"type", column.type}, {"optional", column.optional}});
        }

        run = metadata.at("id").get<string>();
        Statement tables(db, "SELECT 1 FROM sqlite_schema LIMIT 1");

        if (tables.next()) {
            if (pragma(db, "application_id") != 0x4d314444 || (pragma(db, "user_version") != 2 && pragma(db, "user_version") != 1)) {
                throw runtime_error("Choose a packet observation database or a new file.");
            }

            check_triggers(db, "records");
            check_triggers(db, "collection");
            Statement previous(db, "SELECT state,config_json FROM collection ORDER BY rowid DESC LIMIT 1");

            if (!previous.next() || previous.text(0) != "stopped") {
                throw runtime_error("Dataset is active or did not close cleanly. Inspect the existing file and choose a new file to continue.");
            }

            const auto prior = json::parse(previous.text(1));

            if (!prior.contains("workflow") || prior.at("columns") != metadata.at("columns")) {
                throw runtime_error("Dataset columns differ from this output.");
            }
        } else {
            execute(db, CREATE_OBSERVATION_DATABASE);
        }

        Statement start(db, "INSERT INTO collection VALUES(?1,?2,?3,?3,'collecting','','{}')");
        start.bind(1, run);
        start.bind(2, metadata);
        start.bind(3, now_us());
        start.next();
    }

    void verify() {
        if (pragma(db, "schema_version") != version) {
            if (!schema.table) {
                throw runtime_error("Observation schema changed during execution.");
            }

            prepare_table(db, schema, false);
            version = pragma(db, "schema_version");
        }
    }

    void update(const string& state, std::size_t count, json stats = {}, const string& reason = {}) {
        if (schema.table) {
            return;
        }

        Statement change(db, "UPDATE collection SET updated_unix_us=?,state=?,stats_json=?,reason=? WHERE id=? AND state='collecting'");
        change.bind(1, now_us());
        change.bind(2, state);
        stats["committed"] = count;
        change.bind(3, stats);
        change.bind(4, reason);
        change.bind(5, run);
        change.next();

        if (sqlite3_changes(db) != 1) {
            throw runtime_error("The active observation collection changed during execution.");
        }
    }

    bool write(const std::vector<DatasetRow>& rows, const std::atomic<bool>& cancelled) {
        Transaction transaction(db);
        verify();
        Statement statement(db, insert);

        for (const auto& row : rows) {
            if (cancelled) {
                return false;
            }

            int index = 0;

            if (schema.table) {
                for (const auto& column : schema.columns) {
                    statement.bind(++index, row.values.at(column.name), column.type);
                }
            } else {
                statement.bind(++index, run);

                for (const auto& item : row.evidence) {
                    statement.bind(++index, item);
                }
            }

            statement.next();
            statement.check(sqlite3_reset(statement.stmt));
        }

        update("collecting", committed + rows.size());
        transaction.commit();
        committed += rows.size();
        return true;
    }

    std::optional<json> query(std::size_t limit, bool newest_first, const std::atomic<bool>& cancelled) {
        Transaction transaction(db, "BEGIN");
        verify();
        string sql = select;
        if (newest_first) {
            const auto key = schema.row_id();
            if (!key) {
                throw runtime_error("The dataset has no accessible row ID.");
            }
            sql += " ORDER BY " + *key + " DESC";
        }
        Statement query(db, sql + " LIMIT ?");
        query.bind(1, limit);
        auto rows = json::array();
        std::size_t bytes = 2;

        while (query.next()) {
            if (cancelled) {
                return {};
            }

            json row = schema.table ? json::object() : json::parse(query.text(0), nullptr, false);
            if (!row.is_object()) {
                throw runtime_error("Existing observation does not contain a valid object.");
            }

            int index = 0;

            for (const auto& column : schema.columns) {
                if (schema.table) {
                    row[column.name] = query.value(index++, column.type);
                }

                if (!row.contains(column.name)) {
                    throw runtime_error("Existing row is missing column " + column.name + ".");
                }

                const auto& value = row.at(column.name);
                const bool valid = schema.table ? !dataset_value_error(column, value) :
                    (column.optional && value.is_null()) || program_input_matches(value, column.type);

                if (!valid) {
                    throw runtime_error("Existing row does not match the declared type of " + column.name + ".");
                }
            }

            if (!validate_program_native_value(row)) {
                throw runtime_error("Dataset query exceeds native value limits.");
            }

            bytes += row.dump().size() + (rows.empty() ? 0 : 1);
            if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
                throw runtime_error("Dataset query exceeds native value limits.");
            }

            rows.push_back(std::move(row));
        }

        if (cancelled) {
            return {};
        }

        if (!validate_program_native_value(rows)) {
            throw runtime_error("Dataset query exceeds native value limits.");
        }

        transaction.commit();
        return rows;
    }

    DatasetDefinition schema;
    Connection connection;
    sqlite3* db;
    int version = 0;
    string run;
    string insert;
    string select;
    std::size_t committed = 0;
};

}

void check_dataset_schema(const path& file, const string& table, const std::vector<DatasetColumn>& columns) {
    const DatasetDefinition schema{table, columns};
    validate_dataset(schema);

    if (!file.is_absolute() || !std::filesystem::is_directory(file.parent_path())) {
        throw runtime_error("Choose an existing folder for the database.");
    }

    if (std::filesystem::exists(file)) {
        const auto db = open_file(file, false);
        execute(db.get(), "BEGIN");
        prepare_table(db.get(), schema, false);
    }
}

struct ProgramStorage::Worker {
    static constexpr std::size_t batch_size = 64;

    struct Request {
        DatasetRow row;
        std::size_t bytes;
        std::size_t limit;
        bool newest_first = false;
    };

    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Request> requests;
    std::size_t bytes = 0;
    DatasetStatus status;
    json final_stats;
    std::optional<json> result;
    std::atomic<bool> cancelled = false;
    bool finishing = false;
    std::thread thread;

    void run(const DatasetDefinitions& definitions, const DatasetLocations& locations, const json& metadata) {
        std::map<string, std::shared_ptr<Output>> outputs;
        std::map<std::pair<path, string>, std::shared_ptr<Output>> opened;
        std::size_t line = 0;

        try {
            for (const auto& [name, schema] : definitions) {
                if (cancelled) {
                    break;
                }

                const auto& file = locations.at(name);
                auto& output = opened[{file.lexically_normal(), dataset_identifier_key(schema.table.value_or(""))}];

                if (!output) {
                    output = std::make_shared<Output>(schema, file, metadata);
                } else if (output->schema != schema) {
                    throw runtime_error("Incompatible declarations for the same dataset.");
                }

                outputs[name] = output;
            }

            std::unique_lock lock(mutex);
            status.ready = true;

            while (!cancelled) {
                ready.wait(lock, [&] { return finishing || !requests.empty(); });

                if (cancelled || requests.empty()) {
                    break;
                }

                const auto name = requests.front().row.dataset;
                auto& output = *outputs.at(name);
                line = requests.front().row.line;
                const auto limit = requests.front().limit;

                if (limit) {
                    const bool newest_first = requests.front().newest_first;
                    requests.pop_front();
                    lock.unlock();
                    auto rows = output.query(limit, newest_first, cancelled);
                    lock.lock();
                    if (cancelled) {
                        break;
                    }

                    result = std::move(rows);
                    continue;
                }

                ready.wait_for(lock, std::chrono::milliseconds(2), [&] {
                    return finishing || requests.size() >= batch_size || requests.back().limit;
                });

                if (cancelled) {
                    break;
                }

                std::vector<DatasetRow> batch;
                batch.reserve(batch_size);

                while (!requests.empty() && batch.size() < batch_size && !requests.front().limit && outputs.at(requests.front().row.dataset).get() == &output) {
                    bytes -= requests.front().bytes;
                    batch.push_back(std::move(requests.front().row));
                    requests.pop_front();
                }

                lock.unlock();
                if (!output.write(batch, cancelled)) {
                    break;
                }

                lock.lock();
                status.committed += batch.size();

                for (const auto& row : batch) {
                    ++status.counts[row.dataset];
                }
            }
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex);
            status.failure = error.what();
            status.line = line;
        }

        bool unconfirmed = false;
        for (auto& [key, output] : opened) {
            if (output && !output->schema.table) {
                try {
                    Transaction transaction(output->db);
                    output->verify();
                    json stats;
                    {
                        std::lock_guard lock(mutex);
                        stats = final_stats;
                    }

                    output->update(status.failure.empty() ? "stopped" : "failed", output->committed, std::move(stats), status.failure);
                    transaction.commit();
                } catch (const std::exception& error) {
                    std::lock_guard lock(mutex);
                    if (status.failure.empty()) {
                        status.failure = error.what();
                    }
                    if (!unconfirmed) {
                        unconfirmed = true;
                        status.failure += " Final collection status is unconfirmed.";
                    }
                }
            }
        }

        outputs.clear();
        opened.clear();

        std::lock_guard lock(mutex);
        if (cancelled) {
            status.cancelled = status.accepted - status.committed;
        } else {
            status.failed = status.accepted - status.committed;
        }

        requests.clear();
        status.closed = true;
    }
};

ProgramStorage::ProgramStorage(DatasetDefinitions definitions, DatasetLocations locations, json metadata) : worker(std::make_unique<Worker>()) {
    worker->thread = std::thread(&Worker::run, worker.get(), std::move(definitions), std::move(locations), std::move(metadata));
}

ProgramStorage::~ProgramStorage() {
    finish(true);
    join();
}

void ProgramStorage::join() {
    if (worker->thread.joinable()) {
        worker->thread.join();
    }
}

std::expected<void, string> ProgramStorage::insert(DatasetRow row) {
    const auto bytes = sizeof(row) + row.values.dump().size() + row.evidence.dump().size();
    std::lock_guard lock(worker->mutex);

    if (worker->status.closed || worker->finishing || !worker->status.failure.empty()) {
        return std::unexpected("Dataset storage stopped.");
    }

    if (bytes > 256 * 1024 || worker->requests.size() >= 1024 || worker->bytes + bytes > 8 * 1024 * 1024) {
        ++worker->status.overflow;
        return std::unexpected("Dataset row or queue limit exceeded.");
    }

    worker->requests.push_back({std::move(row), bytes, 0});
    worker->bytes += bytes;
    ++worker->status.accepted;

    if (worker->requests.size() == 1 || worker->requests.size() == Worker::batch_size) {
        worker->ready.notify_one();
    }

    return {};
}

void ProgramStorage::query(const string& dataset, std::size_t limit, std::size_t line, bool newest_first) {
    std::lock_guard lock(worker->mutex);
    worker->requests.push_back({{dataset, line, {}, {}}, 0, limit, newest_first});
    worker->ready.notify_one();
}

std::optional<json> ProgramStorage::take_result() {
    std::lock_guard lock(worker->mutex);
    return std::exchange(worker->result, {});
}

DatasetStatus ProgramStorage::status() const {
    std::lock_guard lock(worker->mutex);
    return worker->status;
}

void ProgramStorage::finish(bool cancel, json stats) {
    std::lock_guard lock(worker->mutex);

    if (!worker->finishing) {
        worker->final_stats = std::move(stats);
        worker->finishing = true;
    }

    if (cancel) {
        worker->result.reset();
        if (worker->status.failure.empty()) {
            worker->cancelled = true;
        }
    }

    worker->ready.notify_one();
}

}
