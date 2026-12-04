// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaign.hpp"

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

constexpr size_t MAXIMUM_CAMPAIGN_ERROR_CHARACTERS = 512;
constexpr size_t MAXIMUM_CAPTURE_SESSION_CHARACTERS = 256;
constexpr uint64_t MICROSECONDS_PER_MILLISECOND = 1'000;

}

expected<void, string> validate_packet_campaign_options(const PacketCampaignOptions& options) {
    if (options.first_case == 0 || options.last_case < options.first_case || options.last_case > MAXIMUM_MUTATION_CASES) {
        return unexpected("Choose a case range within 1..64, with the first case no greater than the last.");
    }

    if (options.delay_ms > MAXIMUM_CAMPAIGN_DELAY_MS) {
        return unexpected("Campaign delay must be within 0..10000 ms.");
    }

    if (options.response_ms > MAXIMUM_CAMPAIGN_RESPONSE_MS) {
        return unexpected("Response window must be within 0..10000 ms; 0 disables observation.");
    }

    const size_t intervals = options.last_case - options.first_case;

    if (intervals * max(options.delay_ms, options.response_ms) + options.response_ms > MAXIMUM_CAMPAIGN_PACING_MS) {
        return unexpected("Campaign pacing and response windows exceed 60000 ms. Choose fewer cases or shorter timing.");
    }

    if (options.write_timeout_ms == 0 || options.write_timeout_ms > MAXIMUM_CAMPAIGN_WRITE_TIMEOUT_MS) {
        return unexpected("Write confirmation timeout must be within 1..30000 ms.");
    }

    return {};
}

expected<PacketCampaignOptions, string> parse_packet_campaign_options(string_view text) {
    if (text.size() > MAXIMUM_CAMPAIGN_INPUT_CHARACTERS) {
        return unexpected("Campaign settings exceed 128 characters.");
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

    PacketCampaignOptions options;

    const auto read_unsigned = [](const string& value, auto& number) {
        const auto parsed = from_chars(value.data(), value.data() + value.size(), number);
        return parsed.ec == errc{} && parsed.ptr == value.data() + value.size();
    };

    if (!read_unsigned(first, options.first_case) ||
        !read_unsigned(last, options.last_case) ||
        !read_unsigned(delay, options.delay_ms) ||
        (!response.empty() && !read_unsigned(response, options.response_ms))) {
        return unexpected("Campaign settings must be unsigned decimal integers.");
    }

    const auto valid = validate_packet_campaign_options(options);

    if (!valid) {
        return unexpected(valid.error());
    }

    return options;
}

string_view packet_campaign_status_name(PacketCampaignStatus status) {
    switch (status) {
        case PacketCampaignStatus::Idle:
            return "idle";
        case PacketCampaignStatus::Running:
            return "running";
        case PacketCampaignStatus::Stopping:
            return "stopping";
        case PacketCampaignStatus::Completed:
            return "completed";
        case PacketCampaignStatus::Stopped:
            return "stopped";
        case PacketCampaignStatus::Failed:
            return "failed";
    }

    return "failed";
}

string_view packet_campaign_case_status_name(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Pending:
            return "pending";
        case PacketCampaignCaseStatus::Queued:
            return "queued";
        case PacketCampaignCaseStatus::Written:
            return "written";
        case PacketCampaignCaseStatus::Skipped:
            return "skipped";
        case PacketCampaignCaseStatus::Failed:
            return "failed";
        case PacketCampaignCaseStatus::Cancelled:
            return "cancelled";
        case PacketCampaignCaseStatus::Unconfirmed:
            return "unconfirmed";
    }

    return "failed";
}

struct PacketCampaignRunner::State : std::enable_shared_from_this<State> {
    enum class Wait {
        Send,
        Write,
        Responses
    };

    State(io_context& context, Send send, SessionReader sessions) : timer(context), send(std::move(send)), sessions(std::move(sessions)) {}

    bool pending_write() const {
        return any_of(record.cases.begin(), record.cases.end(), [](const PacketCampaignCase& item) {
            return item.status == PacketCampaignCaseStatus::Queued || item.status == PacketCampaignCaseStatus::Unconfirmed;
        });
    }

    expected<SessionSnapshot, string> check_session(uint64_t number, const PacketContext& context, bool bound = true) const {
        const auto current = sessions ? sessions(number) : nullopt;

        if (!current || current->number != number) {
            return unexpected("Campaign session is no longer active.");
        }

        if (!current->ready ||
            !current->encrypted ||
            current->state != context.state ||
            current->protocol != context.protocol_version) {
            return unexpected("Campaign requires the original active encrypted Play session and protocol.");
        }

        if (bound &&
            binding &&
            (current->identity != binding->identity || current->protocol_generation != binding->protocol_generation)) {
            return unexpected("Campaign connection identity or protocol generation changed. Prepare a new run explicitly.");
        }

        return *current;
    }

    void cancel_timer() {
        ++generation;
        timer.cancel();
    }

    void cancel_remaining_cases() {
        for (auto& item : record.cases) {
            if (item.status == PacketCampaignCaseStatus::Pending) {
                item.status = PacketCampaignCaseStatus::Cancelled;
            }
        }
    }

    void close_response_window(PacketCampaignWindowStatus status) {
        if (!response_case) {
            return;
        }

        auto& responses = record.cases[*response_case].responses;
        const auto elapsed = duration_cast<microseconds>(steady_clock::now() - response_started).count();
        responses.elapsed_us = min<uint64_t>(static_cast<uint64_t>(elapsed), record.options.response_ms * MICROSECONDS_PER_MILLISECOND);
        responses.status = status;

        response_case.reset();
    }

    void finish(PacketCampaignStatus status, string message) {
        close_response_window(PacketCampaignWindowStatus::Interrupted);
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

        const bool remaining = any_of(record.cases.begin(), record.cases.end(), [](const PacketCampaignCase& candidate) {
            return candidate.status == PacketCampaignCaseStatus::Pending;
        });

        if (remaining) {
            const uint64_t delay = record.options.delay_ms > record.options.response_ms ? record.options.delay_ms - record.options.response_ms : 0;
            schedule(delay, Wait::Send);
        } else {
            finish(PacketCampaignStatus::Completed, "Campaign completed. Evidence records observed traffic; Minecraft acceptance remains unconfirmed.");
        }
    }

    void response_window_finished() {
        if (record.status != PacketCampaignStatus::Running || !response_case) {
            return;
        }

        close_response_window(PacketCampaignWindowStatus::Completed);
        schedule_next_case();
    }

    void begin_response_window(size_t position) {
        response_case = position;
        response_started = steady_clock::now();
        response_deadline = response_started + milliseconds(record.options.response_ms);
        record.cases[position].responses.status = PacketCampaignWindowStatus::Open;
        schedule(record.options.response_ms, Wait::Responses);
    }

    void observe_response(const PlayPacketEvent& event) {
        if (record.status != PacketCampaignStatus::Running || !response_case) {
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

        record_campaign_response(item.responses, event, static_cast<uint64_t>(elapsed));

        if (item.responses.disconnect_packets) {
            finish(PacketCampaignStatus::Failed, "Server disconnect packet observed. Future cases cancelled; evidence retained.");
        }
    }

    void write_timeout() {
        for (auto& item : record.cases) {
            if (item.status == PacketCampaignCaseStatus::Queued) {
                item.status = PacketCampaignCaseStatus::Unconfirmed;
                item.error = "Write confirmation timed out; this packet may still be written.";
            }
        }

        finish(PacketCampaignStatus::Failed, "Write confirmation timed out. Future cases cancelled; the queued write remains unconfirmed.");
    }

    void advance() {
        if (record.status != PacketCampaignStatus::Running || pending_write() || response_case) {
            return;
        }

        if (permission && !permission->load()) {
            stop();

            return;
        }

        while (next_case < record.cases.size() && record.cases[next_case].status == PacketCampaignCaseStatus::Skipped) {
            ++next_case;
        }

        if (next_case == record.cases.size()) {
            finish(PacketCampaignStatus::Completed, "Campaign completed. Written confirms a socket write, not Minecraft acceptance.");

            return;
        }

        const uint64_t run = record.run_id;
        const size_t position = next_case;
        const auto active = check_session(record.session, record.context);

        if (record.run_id != run || record.status != PacketCampaignStatus::Running) {
            return;
        }

        if (!active) {
            auto& item = record.cases[position];
            item.status = PacketCampaignCaseStatus::Failed;
            item.error = active.error();
            finish(PacketCampaignStatus::Failed, active.error());

            return;
        }

        record.cases[position].status = PacketCampaignCaseStatus::Queued;
        const MinecraftPacket packet = *batch.cases[record.cases[position].index - 1].packet;
        const auto queue = send;
        const auto queued = queue(record.session, packet, record.context.direction, record.source_sequence);

        if (record.run_id != run) {
            return;
        }
        auto& item = record.cases[position];

        if (!queued) {
            item.status = PacketCampaignCaseStatus::Failed;
            item.error = queued.error().substr(0, MAXIMUM_CAMPAIGN_ERROR_CHARACTERS);

            finish(PacketCampaignStatus::Failed, item.error);

            return;
        }

        item.send_sequence = *queued;

        if (record.status == PacketCampaignStatus::Running || record.status == PacketCampaignStatus::Stopping) {
            schedule(record.options.write_timeout_ms, Wait::Write);
        }
    }

    void observe(uint64_t number, const PlayPacketEvent& event) {
        if (number != record.session) {
            return;
        }

        if (record.status == PacketCampaignStatus::Running || record.status == PacketCampaignStatus::Stopping || pending_write()) {
            const auto active = check_session(number, record.context);

            const bool wrong_event = binding && ((!binding->identity.empty() && event.session_id != binding->identity) ||
                (event.protocol_generation && *event.protocol_generation != binding->protocol_generation));

            if (!active || wrong_event) {
                for (auto& item : record.cases) {
                    if (item.status == PacketCampaignCaseStatus::Queued) {
                        item.status = PacketCampaignCaseStatus::Unconfirmed;
                        item.error = "Connection binding changed before write confirmation; the queued write remains unconfirmed.";
                    }
                }
                finish(PacketCampaignStatus::Failed, "Campaign connection or protocol generation changed. Future cases cancelled; unrelated events are excluded.");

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
                (item.status != PacketCampaignCaseStatus::Queued && item.status != PacketCampaignCaseStatus::Unconfirmed)) {
                continue;
            }

            cancel_timer();

            if (!event.delivery->written) {
                item.status = PacketCampaignCaseStatus::Failed;
                item.error = event.delivery->error.substr(0, MAXIMUM_CAMPAIGN_ERROR_CHARACTERS);

                if (item.error.empty()) {
                    item.error = "Packet write failed.";
                }

                finish(PacketCampaignStatus::Failed, item.error);

                return;
            }

            item.status = PacketCampaignCaseStatus::Written;
            item.written_timestamp_unix_us = event.timestamp_unix_us;
            item.error.clear();

            if (record.status == PacketCampaignStatus::Stopping) {
                item.responses.status = record.options.response_ms ? PacketCampaignWindowStatus::Interrupted : PacketCampaignWindowStatus::Disabled;
                finish(PacketCampaignStatus::Stopped, "Campaign stopped. The previously queued packet was written; no future cases will run.");
            } else if (record.status == PacketCampaignStatus::Running) {
                if (record.options.response_ms) {
                    begin_response_window(position);
                } else {
                    item.responses.status = PacketCampaignWindowStatus::Disabled;
                    schedule_next_case();
                }
            } else {
                record.message = "Campaign remains stopped after failure. The previously unconfirmed write was later confirmed.";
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

        if (record.status != PacketCampaignStatus::Running &&
            record.status != PacketCampaignStatus::Stopping &&
            !pending_write()) {
            return;
        }

        for (auto& item : record.cases) {
            if (item.status == PacketCampaignCaseStatus::Queued || item.status == PacketCampaignCaseStatus::Unconfirmed) {
                item.status = PacketCampaignCaseStatus::Failed;
                item.error = "Session closed before write confirmation.";
            }
        }

        finish(PacketCampaignStatus::Failed, "Campaign session closed. No future cases will run.");
    }

    string stop() {
        if (record.status == PacketCampaignStatus::Running) {
            if (pending_write()) {
                record.status = PacketCampaignStatus::Stopping;
                record.message = "Future cases cancelled. The already queued packet may still be written.";
                cancel_remaining_cases();
            } else {
                finish(PacketCampaignStatus::Stopped, "Campaign stopped. No future cases will run.");
            }
        }

        return record.message.empty() ? "No campaign is running." : record.message;
    }

    steady_timer timer;
    Send send;
    SessionReader sessions;
    PacketMutationBatch batch;
    std::optional<SessionSnapshot> binding;
    ExecutionPermission permission;

    PacketCampaignSnapshot record;
    size_t next_case = 0;
    uint64_t next_run = 1;
    uint64_t generation = 0;
    std::optional<size_t> response_case;
    steady_clock::time_point response_started;
    steady_clock::time_point response_deadline;
};

PacketCampaignRunner::PacketCampaignRunner(io_context& context, Send send, SessionReader sessions) : state(make_shared<State>(context, std::move(send), std::move(sessions))) {
}

PacketCampaignRunner::~PacketCampaignRunner() {
    state->stop();

    state->cancel_timer();
    state->send = {};
    state->sessions = {};
}

expected<void, string> PacketCampaignRunner::start(uint64_t number, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission) {
    if (state->record.status == PacketCampaignStatus::Running ||
        state->record.status == PacketCampaignStatus::Stopping ||
        state->pending_write()) {
        return unexpected("A campaign or unconfirmed write is still active. Wait for its delivery or session closure.");
    }

    if (!state->send || !state->sessions) {
        return unexpected("Campaign workspace is unavailable.");
    }

    const auto valid = validate_packet_campaign_options(options);

    if (!valid) {
        return valid;
    }

    const auto verified = validate_packet_mutations(batch);

    if (!verified) {
        return verified;
    }

    if (options.last_case > batch.cases.size()) {
        return unexpected("The selected range exceeds the mutation batch.");
    }

    if (permission && !permission->load()) {
        return unexpected("Campaign execution approval was revoked. Nothing queued.");
    }

    const auto active = state->check_session(number, batch.source.context, false);

    if (!active) {
        return unexpected(active.error());
    }

    PacketCampaignSnapshot record;
    record.session = number;
    if (active->identity.size() <= MAXIMUM_CAPTURE_SESSION_CHARACTERS) {
        record.capture_session_id = active->identity;
    }

    record.batch_id = batch.id;
    record.context = batch.source.context;
    record.source_sequence = batch.source.source_sequence;
    record.options = options;
    record.status = PacketCampaignStatus::Running;
    record.message = "Campaign running. Stop cancels future cases; an already queued packet may still be written.";

    size_t sendable = 0;

    for (size_t index = options.first_case; index <= options.last_case; ++index) {
        const auto& candidate = batch.cases[index - 1];
        PacketCampaignCase item{index, PacketCampaignCaseStatus::Pending, {}, {}};

        if (packet_mutation_can_stage(candidate)) {
            item.packet = candidate.packet;
            ++sendable;
        } else {
            item.status = PacketCampaignCaseStatus::Skipped;
            item.error = candidate.reason.substr(0, MAXIMUM_CAMPAIGN_ERROR_CHARACTERS);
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

string PacketCampaignRunner::stop() {
    return state->stop();
}

PacketCampaignSnapshot PacketCampaignRunner::snapshot() const {
    auto record = state->record;

    if (state->response_case) {
        const auto elapsed = duration_cast<microseconds>(steady_clock::now() - state->response_started).count();
        record.cases[*state->response_case].responses.elapsed_us = min<uint64_t>(static_cast<uint64_t>(elapsed), record.options.response_ms * MICROSECONDS_PER_MILLISECOND);
    }

    return record;
}

std::function<void(uint64_t, const PlayPacketEvent&)> PacketCampaignRunner::observer() {
    return [state = weak_ptr<State>(state)](uint64_t number, const PlayPacketEvent& event) {
        const auto runner = state.lock();

        if (runner) {
            runner->observe(number, event);
        }
    };
}

std::function<void(uint64_t)> PacketCampaignRunner::closed_observer() {
    return [state = weak_ptr<State>(state)](uint64_t number) {
        const auto runner = state.lock();

        if (runner) {
            runner->session_closed(number);
        }
    };
}

}
