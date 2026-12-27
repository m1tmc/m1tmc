// SPDX-License-Identifier: MPL-2.0

#include "control/PacketTestRun.hpp"

#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <sstream>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::steady_timer;
using boost::system::error_code;
using std::any_of;
using std::errc;
using std::expected;
using std::from_chars;
using std::istringstream;
using std::make_shared;
using std::max;
using std::min;
using std::nullopt;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::weak_ptr;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::chrono::system_clock;

namespace {

constexpr size_t MAXIMUM_TEST_RUN_ERROR_CHARACTERS = 512;
constexpr size_t MAXIMUM_CAPTURE_SESSION_CHARACTERS = 256;
constexpr uint64_t MICROSECONDS_PER_MILLISECOND = 1'000;

}

expected<void, string> validate_packet_test_run_options(const PacketTestRunOptions& options) {
    if (options.first_case == 0 || options.last_case < options.first_case || options.last_case > MAXIMUM_VARIATION_CASES) {
        return unexpected("Choose a case range within 1..64, with the first case no greater than the last.");
    }

    if (options.delay_ms > MAXIMUM_TEST_RUN_DELAY_MS) {
        return unexpected("Test delay must be within 0..10000 ms.");
    }

    if (options.response_ms > MAXIMUM_TEST_RUN_RESPONSE_MS) {
        return unexpected("Response window must be within 0..10000 ms; 0 disables observation.");
    }

    const size_t intervals = options.last_case - options.first_case;

    if (intervals * max(options.delay_ms, options.response_ms) + options.response_ms > MAXIMUM_TEST_RUN_PACING_MS) {
        return unexpected("Test pacing and response windows exceed 60000 ms. Choose fewer cases or shorter intervals.");
    }

    if (options.write_timeout_ms == 0 || options.write_timeout_ms > MAXIMUM_TEST_RUN_WRITE_TIMEOUT_MS) {
        return unexpected("Write confirmation timeout must be within 1..30000 ms.");
    }

    return {};
}

expected<PacketTestRunOptions, string> parse_packet_test_run_options(string_view text) {
    if (text.size() > MAXIMUM_TEST_RUN_INPUT_CHARACTERS) {
        return unexpected("Test settings exceed 128 characters.");
    }

    istringstream input{string(text)};
    string first;
    string last;
    string delay;
    string response;
    string extra;

    if (!(input >> first >> last >> delay)) {
        return unexpected("Use <first case> <last case> <delay ms> [response ms], for example: 1 4 250 500.");
    }

    input >> response;

    if (input >> extra) {
        return unexpected("Use <first case> <last case> <delay ms> [response ms], for example: 1 4 250 500.");
    }

    PacketTestRunOptions options;

    const auto read_unsigned = [](const string& value, auto& number) {
        const auto parsed = from_chars(value.data(), value.data() + value.size(), number);
        return parsed.ec == errc{} && parsed.ptr == value.data() + value.size();
    };

    if (!read_unsigned(first, options.first_case) ||
        !read_unsigned(last, options.last_case) ||
        !read_unsigned(delay, options.delay_ms) ||
        (!response.empty() && !read_unsigned(response, options.response_ms))) {
        return unexpected("Test settings must be unsigned decimal integers.");
    }

    const auto valid = validate_packet_test_run_options(options);

    if (!valid) {
        return unexpected(valid.error());
    }

    return options;
}

string_view packet_test_run_status_name(PacketTestRunStatus status) {
    switch (status) {
        case PacketTestRunStatus::Idle:
            return "idle";
        case PacketTestRunStatus::Running:
            return "running";
        case PacketTestRunStatus::Stopping:
            return "stopping";
        case PacketTestRunStatus::Completed:
            return "completed";
        case PacketTestRunStatus::Stopped:
            return "stopped";
        case PacketTestRunStatus::Failed:
            return "failed";
    }

    return "failed";
}

string_view packet_test_run_case_status_name(PacketTestRunCaseStatus status) {
    switch (status) {
        case PacketTestRunCaseStatus::Pending:
            return "pending";
        case PacketTestRunCaseStatus::Queued:
            return "queued";
        case PacketTestRunCaseStatus::Written:
            return "written";
        case PacketTestRunCaseStatus::Skipped:
            return "skipped";
        case PacketTestRunCaseStatus::Failed:
            return "failed";
        case PacketTestRunCaseStatus::Cancelled:
            return "cancelled";
        case PacketTestRunCaseStatus::Unconfirmed:
            return "unconfirmed";
    }

    return "failed";
}

struct PacketTestRunRunner::State : std::enable_shared_from_this<State> {
    enum class Wait {
        Send,
        Write,
        Responses
    };

    State(io_context& context, Send send, SessionReader sessions) : timer(context), send(std::move(send)), sessions(std::move(sessions)) {}

    bool pending_write() const {
        return any_of(record.cases.begin(), record.cases.end(), [](const PacketTestRunCase& item) {
            return item.status == PacketTestRunCaseStatus::Queued || item.status == PacketTestRunCaseStatus::Unconfirmed;
        });
    }

    expected<SessionSnapshot, string> check_session(uint64_t number, const PacketContext& context, bool bound = true) const {
        const auto current = sessions ? sessions(number) : nullopt;

        if (!current || current->number != number) {
            return unexpected("Test session is no longer active.");
        }

        if (!current->ready ||
            !current->encrypted ||
            current->state != context.state ||
            current->protocol != context.protocol_version) {
            return unexpected("A test run requires the original active encrypted Play session and protocol.");
        }

        if (bound &&
            binding &&
            (current->identity != binding->identity || current->protocol_generation != binding->protocol_generation)) {
            return unexpected("Test connection identity or protocol generation changed. Prepare a new run explicitly.");
        }

        return *current;
    }

    void cancel_timer() {
        ++generation;
        timer.cancel();
    }

    void cancel_remaining_cases() {
        for (auto& item : record.cases) {
            if (item.status == PacketTestRunCaseStatus::Pending) {
                item.status = PacketTestRunCaseStatus::Cancelled;
            }
        }
    }

    void close_response_window(PacketTestRunWindowStatus status) {
        if (!response_case) {
            return;
        }

        auto& responses = record.cases[*response_case].responses;
        const auto elapsed = duration_cast<microseconds>(steady_clock::now() - response_started).count();
        responses.elapsed_us = min<uint64_t>(static_cast<uint64_t>(elapsed), record.options.response_ms * MICROSECONDS_PER_MILLISECOND);
        responses.status = status;

        response_case.reset();
    }

    void finish(PacketTestRunStatus status, string message) {
        close_response_window(PacketTestRunWindowStatus::Interrupted);
        cancel_timer();

        record.status = status;
        record.message = std::move(message);
        cancel_remaining_cases();
    }

    void schedule(uint64_t delay, Wait action) {
        ++generation;
        timer.expires_after(milliseconds(delay));
        timer.async_wait([self = shared_from_this(), generation = generation, action](const error_code& error) {
            if (error || generation != self->generation) {
                return;
            }

            switch (action) {
                case Wait::Write:
                    self->write_timeout();
                    break;
                case Wait::Responses:
                    self->response_window_finished();
                    break;
                case Wait::Send:
                    self->advance();
                    break;
            }
        });
    }

    void schedule_next_case() {
        ++next_case;

        const bool remaining = any_of(record.cases.begin(), record.cases.end(), [](const PacketTestRunCase& candidate) {
            return candidate.status == PacketTestRunCaseStatus::Pending;
        });

        if (remaining) {
            const uint64_t delay = record.options.delay_ms > record.options.response_ms ? record.options.delay_ms - record.options.response_ms : 0;
            schedule(delay, Wait::Send);
        } else {
            finish(PacketTestRunStatus::Completed, "Test completed. Evidence records observed traffic; Minecraft acceptance remains unconfirmed.");
        }
    }

    void response_window_finished() {
        if (record.status != PacketTestRunStatus::Running || !response_case) {
            return;
        }

        close_response_window(PacketTestRunWindowStatus::Completed);
        schedule_next_case();
    }

    void begin_response_window(size_t position) {
        response_case = position;
        response_started = steady_clock::now();
        response_deadline = response_started + milliseconds(record.options.response_ms);
        record.cases[position].responses.status = PacketTestRunWindowStatus::Open;
        schedule(record.options.response_ms, Wait::Responses);
    }

    void observe_response(const PlayPacketEvent& event) {
        if (record.status != PacketTestRunStatus::Running || !response_case) {
            return;
        }

        if (steady_clock::now() >= response_deadline) {
            response_window_finished();

            return;
        }

        auto& item = record.cases[*response_case];

        if (!item.send_sequence ||
            event.sequence <= *item.send_sequence ||
            event.original.context.protocol_version != record.context.protocol_version) {
            return;
        }

        const auto elapsed = duration_cast<microseconds>(steady_clock::now() - response_started).count();

        record_test_run_response(item.responses, event, static_cast<uint64_t>(elapsed));

        if (item.responses.disconnect_packets) {
            finish(PacketTestRunStatus::Failed, "Server disconnect packet observed. Future cases cancelled; evidence retained.");
        }
    }

    void write_timeout() {
        for (auto& item : record.cases) {
            if (item.status == PacketTestRunCaseStatus::Queued) {
                item.status = PacketTestRunCaseStatus::Unconfirmed;
                item.error = "Write confirmation timed out; this packet may still be written.";
            }
        }

        finish(PacketTestRunStatus::Failed, "Write confirmation timed out. Future cases cancelled; the queued write remains unconfirmed.");
    }

    void advance() {
        if (record.status != PacketTestRunStatus::Running || pending_write() || response_case) {
            return;
        }

        if (permission && !permission->load()) {
            stop();

            return;
        }

        while (next_case < record.cases.size() && record.cases[next_case].status == PacketTestRunCaseStatus::Skipped) {
            ++next_case;
        }

        if (next_case == record.cases.size()) {
            finish(PacketTestRunStatus::Completed, "Test completed. Written confirms a socket write, not Minecraft acceptance.");

            return;
        }

        const uint64_t run = record.run_id;
        const size_t position = next_case;
        const auto active = check_session(record.session, record.context);

        if (record.run_id != run || record.status != PacketTestRunStatus::Running) {
            return;
        }

        if (!active) {
            auto& item = record.cases[position];
            item.status = PacketTestRunCaseStatus::Failed;
            item.error = active.error();
            finish(PacketTestRunStatus::Failed, active.error());

            return;
        }

        record.cases[position].status = PacketTestRunCaseStatus::Queued;
        const MinecraftPacket packet = *batch.cases[record.cases[position].index - 1].packet;
        const auto queue = send;
        const auto queued = queue(record.session, packet, record.context.direction, record.source_sequence);

        if (record.run_id != run) {
            return;
        }
        auto& item = record.cases[position];

        if (!queued) {
            item.status = PacketTestRunCaseStatus::Failed;
            item.error = queued.error().substr(0, MAXIMUM_TEST_RUN_ERROR_CHARACTERS);

            finish(PacketTestRunStatus::Failed, item.error);

            return;
        }

        item.send_sequence = *queued;

        if (record.status == PacketTestRunStatus::Running || record.status == PacketTestRunStatus::Stopping) {
            schedule(record.options.write_timeout_ms, Wait::Write);
        }
    }

    void observe(uint64_t number, const PlayPacketEvent& event) {
        if (number != record.session) {
            return;
        }

        if (record.status == PacketTestRunStatus::Running || record.status == PacketTestRunStatus::Stopping || pending_write()) {
            const auto active = check_session(number, record.context);

            const bool wrong_event = binding && ((!binding->identity.empty() && event.session_id != binding->identity) ||
                (event.protocol_generation && *event.protocol_generation != binding->protocol_generation));

            if (!active || wrong_event) {
                for (auto& item : record.cases) {
                    if (item.status == PacketTestRunCaseStatus::Queued) {
                        item.status = PacketTestRunCaseStatus::Unconfirmed;
                        item.error = "Connection binding changed before write confirmation; the queued write remains unconfirmed.";
                    }
                }
                finish(PacketTestRunStatus::Failed, "Test connection or protocol generation changed. Future cases cancelled; unrelated events are excluded.");

                return;
            }

            if (permission && !permission->load()) {
                stop();
            }
        }

        if (record.run_id &&
            record.capture_session_id.empty() &&
            event.session_id.size() <= MAXIMUM_CAPTURE_SESSION_CHARACTERS) {
            record.capture_session_id = event.session_id;
        }

        if (!event.delivery) {
            observe_response(event);

            return;
        }

        for (size_t position = 0; position < record.cases.size(); ++position) {
            auto& item = record.cases[position];
            if (item.send_sequence != event.delivery->send_sequence ||
                (item.status != PacketTestRunCaseStatus::Queued && item.status != PacketTestRunCaseStatus::Unconfirmed)) {
                continue;
            }

            cancel_timer();

            if (!event.delivery->written) {
                item.status = PacketTestRunCaseStatus::Failed;
                item.error = event.delivery->error.substr(0, MAXIMUM_TEST_RUN_ERROR_CHARACTERS);

                if (item.error.empty()) {
                    item.error = "Packet write failed.";
                }

                finish(PacketTestRunStatus::Failed, item.error);

                return;
            }

            item.status = PacketTestRunCaseStatus::Written;
            item.written_timestamp_unix_us = event.timestamp_unix_us;
            item.error.clear();

            if (record.status == PacketTestRunStatus::Stopping) {
                item.responses.status = record.options.response_ms ? PacketTestRunWindowStatus::Interrupted : PacketTestRunWindowStatus::Disabled;
                finish(PacketTestRunStatus::Stopped, "Test stopped. The previously queued packet was written; no future cases will run.");
            } else if (record.status == PacketTestRunStatus::Running) {
                if (record.options.response_ms) {
                    begin_response_window(position);
                } else {
                    item.responses.status = PacketTestRunWindowStatus::Disabled;
                    schedule_next_case();
                }
            } else {
                record.message = "Test remains stopped after failure. The previously unconfirmed write was later confirmed.";
            }

            return;
        }
    }

    void session_closed(uint64_t number) {
        if (number != record.session || !record.run_id) {
            return;
        }

        record.session_closed = true;
        record.session_closed_timestamp_unix_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();

        if (response_case && steady_clock::now() >= response_deadline) {
            response_window_finished();
        }

        if (response_case) {
            record.cases[*response_case].responses.session_closed = true;
        }

        if (record.status != PacketTestRunStatus::Running &&
            record.status != PacketTestRunStatus::Stopping &&
            !pending_write()) {
            return;
        }

        for (auto& item : record.cases) {
            if (item.status == PacketTestRunCaseStatus::Queued || item.status == PacketTestRunCaseStatus::Unconfirmed) {
                item.status = PacketTestRunCaseStatus::Failed;
                item.error = "Session closed before write confirmation.";
            }
        }

        finish(PacketTestRunStatus::Failed, "Test session closed. No future cases will run.");
    }

    string stop() {
        if (record.status == PacketTestRunStatus::Running) {
            if (pending_write()) {
                record.status = PacketTestRunStatus::Stopping;
                record.message = "Future cases cancelled. The already queued packet may still be written.";
                cancel_remaining_cases();
            } else {
                finish(PacketTestRunStatus::Stopped, "Test stopped. No future cases will run.");
            }
        }

        return record.message.empty() ? "No test is running." : record.message;
    }

    steady_timer timer;
    Send send;
    SessionReader sessions;
    PacketVariantBatch batch;
    std::optional<SessionSnapshot> binding;
    ExecutionPermission permission;

    PacketTestRunSnapshot record;
    size_t next_case = 0;
    uint64_t next_run = 1;
    uint64_t generation = 0;
    std::optional<size_t> response_case;
    steady_clock::time_point response_started;
    steady_clock::time_point response_deadline;
};

PacketTestRunRunner::PacketTestRunRunner(io_context& context, Send send, SessionReader sessions) : state(make_shared<State>(context, std::move(send), std::move(sessions))) {
}

PacketTestRunRunner::~PacketTestRunRunner() {
    state->stop();

    state->cancel_timer();
    state->send = {};
    state->sessions = {};
}

expected<void, string> PacketTestRunRunner::start(uint64_t number, const PacketVariantBatch& batch, const PacketTestRunOptions& options, ExecutionPermission permission) {
    if (state->record.status == PacketTestRunStatus::Running ||
        state->record.status == PacketTestRunStatus::Stopping ||
        state->pending_write()) {
        return unexpected("A test run or unconfirmed write is still active. Wait for its delivery or session closure.");
    }

    if (!state->send || !state->sessions) {
        return unexpected("Packet testing is unavailable.");
    }

    const auto valid = validate_packet_test_run_options(options);

    if (!valid) {
        return valid;
    }

    const auto verified = validate_packet_variants(batch);

    if (!verified) {
        return verified;
    }

    if (options.last_case > batch.cases.size()) {
        return unexpected("The selected range exceeds the set of packet variants.");
    }

    if (permission && !permission->load()) {
        return unexpected("Test execution approval was revoked. Nothing queued.");
    }

    const auto active = state->check_session(number, batch.source.context, false);

    if (!active) {
        return unexpected(active.error());
    }

    PacketTestRunSnapshot record;
    record.session = number;
    if (active->identity.size() <= MAXIMUM_CAPTURE_SESSION_CHARACTERS) {
        record.capture_session_id = active->identity;
    }

    record.batch_id = batch.id;
    record.context = batch.source.context;
    record.source_sequence = batch.source.source_sequence;
    record.options = options;
    record.status = PacketTestRunStatus::Running;
    record.message = "Test running. Stop cancels future cases; an already queued packet may still be written.";

    size_t sendable = 0;

    for (size_t index = options.first_case; index <= options.last_case; ++index) {
        const auto& candidate = batch.cases[index - 1];
        PacketTestRunCase item{index, PacketTestRunCaseStatus::Pending, {}, {}};

        if (packet_variant_can_stage(candidate)) {
            item.packet = candidate.packet;
            ++sendable;
        } else {
            item.status = PacketTestRunCaseStatus::Skipped;
            item.error = candidate.reason.substr(0, MAXIMUM_TEST_RUN_ERROR_CHARACTERS);
        }

        record.cases.push_back(std::move(item));
    }

    if (sendable == 0) {
        return unexpected("The selected range has no sendable cases. Nothing sent.");
    }

    state->cancel_timer();
    record.run_id = state->next_run++;
    state->record = std::move(record);
    state->batch = batch;
    state->binding = *active;
    state->permission = std::move(permission);

    state->next_case = 0;
    state->schedule(0, State::Wait::Send);

    return {};
}

string PacketTestRunRunner::stop() {
    return state->stop();
}

PacketTestRunSnapshot PacketTestRunRunner::snapshot() const {
    auto record = state->record;

    if (state->response_case) {
        const auto elapsed = duration_cast<microseconds>(steady_clock::now() - state->response_started).count();
        record.cases[*state->response_case].responses.elapsed_us = min<uint64_t>(static_cast<uint64_t>(elapsed), record.options.response_ms * MICROSECONDS_PER_MILLISECOND);
    }

    return record;
}

std::function<void(uint64_t, const PlayPacketEvent&)> PacketTestRunRunner::observer() {
    return [state = weak_ptr<State>(state)](uint64_t number, const PlayPacketEvent& event) {
        const auto runner = state.lock();

        if (runner) {
            runner->observe(number, event);
        }
    };
}

std::function<void(uint64_t)> PacketTestRunRunner::closed_observer() {
    return [state = weak_ptr<State>(state)](uint64_t number) {
        const auto runner = state.lock();

        if (runner) {
            runner->session_closed(number);
        }
    };
}

}
