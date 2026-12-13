// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace m1tmc {

inline constexpr char JAVASCRIPT_CALL_TIMEOUT[] = "JavaScript call timeout exceeded.";

struct JavaScriptLimits {
    std::size_t memory_bytes = 32 * 1024 * 1024;
    std::size_t stack_bytes = 256 * 1024;
    std::size_t source_bytes = 256 * 1024;
    std::size_t packet_bytes = 64 * 1024;
    std::size_t queued_tasks = 128;
    std::size_t queued_bytes = 4 * 1024 * 1024;
    std::size_t callbacks = 16;
    std::size_t jobs_per_turn = 1024;
    std::size_t messages = 128;
    std::size_t message_bytes = 4096;
    std::size_t timers = 256;
    std::size_t packet_waits = 128;
    std::size_t sessions = 128;
    std::size_t module_files = 64;
    std::size_t module_bytes = 1024 * 1024;
    std::size_t value_bytes = 64 * 1024;
    std::chrono::milliseconds call_timeout{5000};
    std::chrono::milliseconds turn_time{50};
};

struct JavaScriptMessage {
    bool error = false;
    std::string text;
};

struct JavaScriptSnapshot {
    bool accepting_events = false;
    bool executing = false;
    bool stopped = false;
    std::size_t queued_tasks = 0;
    std::uint64_t processed_packets = 0;
    std::uint64_t dropped_packets = 0;
    std::uint64_t dropped_messages = 0;
    std::size_t pending_timers = 0;
    std::size_t loaded_source_files = 0;
    std::size_t loaded_source_bytes = 0;
};

class JavaScriptRuntime {
public:
    using CallResult = std::expected<nlohmann::json, std::string>;
    using Result = std::expected<void, std::string>;
    using PacketSink = std::function<bool(const PlayPacketEvent&)>;
    using SessionSink = std::function<bool(const PlayPacketSessionEvent&)>;
    using LossSink = std::function<void(bool)>;
    using SchedulerClock = std::function<std::chrono::steady_clock::time_point()>;

    explicit JavaScriptRuntime(JavaScriptLimits limits = {}, std::uint64_t proxy_generation = 0, SchedulerClock clock = {});
    ~JavaScriptRuntime();

    JavaScriptRuntime(const JavaScriptRuntime&) = delete;
    JavaScriptRuntime& operator=(const JavaScriptRuntime&) = delete;

    Result start();
    std::future<Result> load(std::string source, std::string filename = "script.js");
    std::future<Result> load_file(std::filesystem::path path);
    std::future<CallResult> invoke(std::string function, nlohmann::json input, std::string filename = "custom-node.js");

    bool publish(const PlayPacketEvent& event);
    PacketSink packet_sink() const;
    SessionSink session_sink() const;
    LossSink loss_sink() const;

    std::future<Result> synchronize();
    void cancel();
    void close();

    std::vector<JavaScriptMessage> take_messages();
    JavaScriptSnapshot snapshot() const;

private:
    struct State;

    std::shared_ptr<State> state;
    std::mutex lifecycle_mutex;
    std::thread worker;
};

}
