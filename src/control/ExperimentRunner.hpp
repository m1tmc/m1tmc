// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExperimentScript.hpp"
#include "control/ExperimentTrace.hpp"
#include "control/ExperimentValue.hpp"
#include "control/PacketReplacement.hpp"
#include "control/SessionSnapshot.hpp"
#include "events/PlayPacketEvent.hpp"
#include "research/EntityTracker.hpp"
#include "research/WorldTracker.hpp"

#include <boost/asio/io_context.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace m1tmc {

enum class ExperimentPhase {
    Idle,
    Running,
    AwaitingPacket,
    AwaitingReplacement,
    Stopped,
    Completed,
    Failed,
    TimedOut
};

enum class ExperimentStart { Immediate, Prepare };

enum class ExperimentStepState { Pending, Entered, Skipped };

class ExperimentEventState {
public:
    void invalidate() {
        const std::lock_guard lock(commit_mutex);
        valid = false;
    }

    bool available() const {
        return valid.load();
    }

private:
    friend class ExperimentRunner;

    std::atomic<bool> valid{true};
    std::mutex commit_mutex;
    std::optional<ExperimentScript> program;
    std::optional<SessionSnapshot> binding;
    std::string source;
    std::shared_ptr<const ExperimentInputs> values;
    nlohmann::json recorded_binding;
    std::uint64_t recorded_sequence = 0;
    std::optional<std::uint64_t> spatial_world;
};

struct ExperimentSpatialInvocation {
    std::string session_identity;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world = 0;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    std::int64_t timestamp_unix_us = 0;
    EntitySpatialObservation entity;
    std::array<double, 3> previous{};
    ExperimentRegion region;
};

struct ExperimentBlockInvocation {
    WorldBlockObservation observation;
    WorldBlockChange change;
};

struct ExperimentEventInvocation {
    std::shared_ptr<ExperimentEventState> state;
    PlayPacketEvent packet;
    std::optional<ExperimentSpatialInvocation> spatial = {};
    std::optional<ExperimentBlockInvocation> block = {};

    bool eligible_session(const SessionSnapshot& session) const;
};

struct ExperimentEventStats {
    std::uint64_t invoked = 0;
    std::uint64_t filtered = 0;
    std::uint64_t skipped = 0;
    std::uint64_t dropped = 0;
    std::uint64_t cooldown = 0;
    std::size_t pending = 0;
    std::string target_issue;
};

struct TemporalStats {
    std::uint64_t resets = 0;
    std::uint64_t evicted = 0;
    std::uint64_t expired = 0;
    std::uint64_t truncated = 0;
    std::uint64_t invalid = 0;
    std::uint64_t ordering = 0;
};

struct TemporalStatus {
    std::string node;
    std::size_t keys = 0;
    std::size_t samples = 0;
    nlohmann::json last;
};

struct ExperimentSnapshot {
    std::uint64_t run_id = 0;
    std::uint64_t session = 0;
    std::int32_t protocol = 0;
    ExperimentPhase phase = ExperimentPhase::Idle;
    std::size_t step = 0;
    std::size_t total_steps = 0;
    std::size_t source_line = 0;
    std::size_t queued = 0;
    std::size_t replaced = 0;
    std::size_t written = 0;
    std::size_t write_failed = 0;
    std::size_t unconfirmed = 0;
    std::string message;
    std::string write_error;
    std::size_t source_step = 0;
    std::vector<ExperimentStepState> step_states;
    std::vector<std::size_t> step_visits;
    std::shared_ptr<const ExperimentInputs> session_values;
    std::shared_ptr<const ExperimentInputs> result_values;
    std::shared_ptr<const ExperimentTrace> trace;
    std::shared_ptr<const ExperimentShownValues> shown_values;
    std::size_t active_source_line = 0;
    std::size_t failure_source_line = 0;
    std::uint64_t lost_observations = 0;
    std::vector<ExperimentEventStats> handlers;
    std::size_t handler_line = 0;
    DatasetStatus datasets;
    DeliveryStats deliveries;
    TemporalStats temporal;
    std::vector<TemporalStatus> histories;
    bool preparing = false;
    bool listening = false;
    bool storage_open = false;

    bool outputs_pending() const {
        return datasets.pending() || deliveries.pending() || (!active() && storage_open);
    }

    bool active() const {
        return phase == ExperimentPhase::Running || phase == ExperimentPhase::AwaitingPacket || phase == ExperimentPhase::AwaitingReplacement;
    }
};

class ExperimentRunner {
public:
    using NetworkDelay = std::function<std::expected<void, std::string>(const SessionSnapshot&, std::optional<std::uint64_t>, std::optional<std::uint64_t>, std::function<bool()>)>;
    using Send = std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection)>;
    using Replace = std::function<std::expected<void, std::string>(std::uint64_t, const PacketReplacementRequest&, PacketDirection, std::uint64_t, ReplacementCompletion, ExecutionPermission)>;
    using CancelReplacement = std::function<void(std::uint64_t)>;
    using Session = std::function<std::optional<SessionSnapshot>(std::uint64_t)>;
    using Entity = std::function<std::optional<EntityRecord>(std::uint64_t, std::int32_t)>;
    using Entities = std::function<EntitySnapshot(std::uint64_t, std::string_view, std::string_view)>;
    using World = std::function<std::shared_ptr<const WorldSnapshot>(std::uint64_t)>;

    ExperimentRunner(boost::asio::io_context& context, Send send, std::function<void(std::string)> output, Replace replace = {}, CancelReplacement cancel = {}, Session session = {}, Entity entity = {}, World world = {}, NetworkDelay network_delay = {}, Entities entities = {});
    ~ExperimentRunner();

    ExperimentRunner(const ExperimentRunner&) = delete;
    ExperimentRunner& operator=(const ExperimentRunner&) = delete;

    std::string run(std::uint64_t session, std::int32_t protocol_version, std::string_view source, const ExperimentEventInvocation* event = nullptr, ExecutionPermission permission = {}, const ExperimentInputs& inputs = {}, const ProgramAccess& access = {}, ExperimentStart start = ExperimentStart::Immediate);
    std::expected<bool, std::string> activate();
    std::expected<void, std::string> run_recorded(std::string_view source, const CaptureRecord& record, std::shared_ptr<ExperimentEventState> retained, bool record_values = false);
    static std::expected<void, std::string> validate_recorded(const ExperimentScript& script);

    void drain();
    void wait_for_outputs();
    std::string stop();
    std::string status() const;
    ExperimentSnapshot snapshot() const;
    ExperimentPhase phase() const;

    std::function<void(std::uint64_t, const PlayPacketEvent&)> observer();
    void observe_blocks(std::uint64_t session, const WorldBlockObservation& event);
    std::function<void(std::uint64_t)> closed_observer();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
