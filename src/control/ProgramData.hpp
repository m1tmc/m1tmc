// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace m1tmc {

struct DatasetColumn {
    std::string name;
    std::string type = "number";
    bool optional = false;
    bool operator==(const DatasetColumn&) const = default;
};

struct DatasetDefinition {
    std::optional<std::string> table;
    std::vector<DatasetColumn> columns;
    std::optional<std::string> row_id() const;
    bool operator==(const DatasetDefinition&) const = default;
};

using DatasetDefinitions = std::map<std::string, DatasetDefinition>;
using DatasetLocations = std::map<std::string, std::filesystem::path>;

std::string dataset_identifier_key(std::string name);
bool valid_dataset_table(const std::string& name);
std::string dataset_input_type(const std::string& type);
std::string dataset_storage_type(const std::string& type);
std::optional<std::int64_t> decimal_integer(const std::string& text);
std::optional<std::string> dataset_value_error(const DatasetColumn& column, const nlohmann::json& value);
void validate_dataset(const DatasetDefinition& definition);
void check_dataset_schema(const std::filesystem::path& path, const std::string& table, const std::vector<DatasetColumn>& columns);

struct DatasetStatus {
    std::uint64_t accepted = 0;
    std::uint64_t committed = 0;
    std::uint64_t rejected = 0;
    std::uint64_t overflow = 0;
    std::uint64_t unavailable = 0;
    std::uint64_t filtered = 0;
    std::map<std::string, std::uint64_t> counts;
    std::string issue;
    std::string failure;
    std::size_t line = 0;
    bool ready = false;
    bool closed = false;
    std::uint64_t cancelled = 0;
    std::uint64_t failed = 0;

    std::uint64_t pending() const {
        return accepted - committed - cancelled - failed;
    }
};

struct DatasetRow {
    std::string dataset;
    std::size_t line;
    nlohmann::json values;
    nlohmann::json evidence;
};

class ProgramStorage {
public:
    ProgramStorage(DatasetDefinitions definitions, DatasetLocations locations, nlohmann::json metadata);
    ~ProgramStorage();
    std::expected<void, std::string> insert(DatasetRow row);
    void query(const std::string& dataset, std::size_t limit, std::size_t line, bool newest_first = false);
    std::optional<nlohmann::json> take_result();
    DatasetStatus status() const;
    void finish(bool cancel, nlohmann::json stats = {});
    void join();

private:
    struct Worker;
    std::unique_ptr<Worker> worker;
};

enum class WebhookKind { Http, Discord };

struct WebhookDestination {
    WebhookKind kind = WebhookKind::Http;
    std::string endpoint;
    std::string authorization;
    int interval_ms = 10000;
    bool retry_uncertain = false;
};

struct WebhookResponse {
    int status = 0;
    bool network_error = false;
    bool timed_out = false;
    bool cancelled = false;
    std::int64_t retry_after_ms = 0;
    std::int64_t reset_after_ms = 0;
    bool exhausted = false;
    bool global_limit = false;
};

struct DeliveryStats {
    std::uint64_t accepted = 0;
    std::uint64_t attempted = 0;
    std::uint64_t succeeded = 0;
    std::uint64_t failed = 0;
    std::uint64_t uncertain = 0;
    std::uint64_t retried = 0;
    std::uint64_t rate_limited = 0;
    std::uint64_t throttled = 0;
    std::uint64_t overflow = 0;
    std::uint64_t cancelled = 0;
    std::uint64_t expired = 0;
    std::uint64_t invalid = 0;

    std::uint64_t pending() const {
        return accepted - succeeded - failed - cancelled - expired;
    }
};

using WebhookRequirements = std::map<std::string, WebhookKind>;
using WebhookAttempt = std::function<WebhookResponse(const std::string&, const std::string&, const std::atomic<bool>&)>;

struct WebhookBinding {
    WebhookKind kind;
    int interval_ms;
    bool retry_uncertain;
    WebhookAttempt attempt;
    std::string destination = {};
};

std::expected<void, std::string> validate_destination(const WebhookDestination& destination);
std::expected<std::string, std::string> encode_webhook(WebhookKind kind, const nlohmann::json& message);
WebhookResponse parse_webhook_response(int status, const std::map<std::string, std::string>& headers, const std::string& body);
WebhookResponse post_webhook(const WebhookDestination& destination, const std::string& body, const std::string& key, const std::atomic<bool>& cancelled);

struct WebhookReceipt {
    std::string run;
    std::string node;
    std::string connection;
    std::string state;
    int attempts;
    int http_status;
};

class DeliveryQueue {
public:
    DeliveryQueue();
    ~DeliveryQueue();
    bool begin(const std::string& run, std::map<std::string, WebhookBinding> bindings);
    std::shared_future<DeliveryStats> end(const std::string& run);
    bool authorized(const std::string& run) const;
    void enable(const std::string& connection);
    bool submit(const std::string& run, const std::string& node, const std::string& connection, WebhookKind kind, std::string body);
    DeliveryStats stats(const std::string& run = {}) const;
    std::vector<WebhookReceipt> receipts() const;

private:
    struct Worker;
    std::unique_ptr<Worker> worker;
};

struct ProgramAccess {
    DatasetLocations datasets;
    std::map<std::string, WebhookBinding> destinations;
    std::shared_ptr<DeliveryQueue> delivery;
    std::string run;
    std::map<std::size_t, std::string> nodes;
    nlohmann::json metadata = nlohmann::json::object();
    bool observe_expressions = false;
};

std::expected<ProgramAccess, std::string> load_program_access(const std::filesystem::path& file);
std::string operation_id();

}
