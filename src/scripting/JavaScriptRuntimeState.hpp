// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "scripting/JavaScriptRuntime.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc {

struct JavaScriptRuntime::State {
    enum class Kind {
        Load,
        Call,
        Packet,
        Session,
        Barrier
    };

    struct Task {
        Kind kind = Kind::Barrier;
        std::string source;
        std::string filename;
        bool from_file = false;
        std::string input;
        std::unique_ptr<std::promise<CallResult>> call_completion;
        PlayPacketEvent event;
        PlayPacketSessionEvent session;
        std::uint64_t loss_epoch = 0;
        std::optional<std::string> name;
        std::size_t bytes = sizeof(Task);
        std::optional<std::promise<Result>> turn_completion;

        void reject(std::string_view error) {
            if (call_completion) {
                call_completion->set_value(std::unexpected(std::string(error)));
            } else if (turn_completion) {
                turn_completion->set_value(std::unexpected(std::string(error)));
            }
        }

        void cancel_before_execution() {
            reject(call_completion ? "JavaScript call cancelled before execution." : "JavaScript runtime stopped before this task executed.");
        }
    };

    State(JavaScriptLimits limits, std::uint64_t proxy_generation, SchedulerClock clock);

    void run(std::promise<Result> startup);
    std::future<Result> submit_with_result(Task task);
    void submit(Task& task);
    bool publish(const PlayPacketEvent& event);
    bool publish_session(const PlayPacketSessionEvent& event);
    void notify_loss(bool lifecycle);
    void stop();
    void message(bool error, std::string text);

    struct Engine;

    JavaScriptLimits limits;
    std::uint64_t proxy_generation;
    SchedulerClock clock;
    std::atomic<std::uint64_t> loss_epoch{0};
    std::atomic<bool> lifecycle_lost{false};
    std::atomic<bool> cancelled{false};
    bool started = false;
    bool load_requested = false;
    mutable std::mutex mutex;
    std::condition_variable ready;
    std::deque<Task> queue;
    std::size_t queued_bytes = 0;
    std::deque<JavaScriptMessage> messages;
    JavaScriptSnapshot status;
};

}
