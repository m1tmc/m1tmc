// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/Program.hpp"
#include "control/MinecraftInterface.hpp"
#include "control/ProgramTrace.hpp"
#include "control/ProgramValue.hpp"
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

enum class ProgramPhase {
    Idle,
    Running,
    AwaitingPacket,
    AwaitingReplacement,
    Stopped,
    Completed,
    Failed,
    TimedOut
};

enum class ProgramStart { Immediate, Prepare };

enum class ProgramStepState { Pending, Entered, Skipped };

class ProgramEventState {
public:
    void invalidate() {
        const std::lock_guard lock(commit_mutex);
        valid = false;
    }

    bool available() const {
        return valid.load();
    }

private:
    friend class ProgramRunner;

    std::atomic<bool> valid{true};
    std::mutex commit_mutex;
    std::optional<Program> program;
    std::optional<SessionSnapshot> binding;
    std::string source;
    std::shared_ptr<const ProgramInputs> values;
    nlohmann::json recorded_binding;
    std::uint64_t recorded_sequence = 0;
    std::optional<std::uint64_t> spatial_world;
};

struct ProgramSpatialInvocation {
    std::string session_identity;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world = 0;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    std::int64_t timestamp_unix_us = 0;
    EntitySpatialObservation entity;
    std::array<double, 3> previous{};
    ProgramRegion region;
};

struct ProgramBlockInvocation {
    WorldBlockObservation observation;
    WorldBlockChange change;
};

struct ProgramEventInvocation {
    std::shared_ptr<ProgramEventState> state;
    PlayPacketEvent packet;
    std::optional<ProgramSpatialInvocation> spatial = {};
    std::optional<ProgramBlockInvocation> block = {};

    bool eligible_session(const SessionSnapshot& session) const;
};

struct ProgramEventStats {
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

struct ProgramSnapshot {
    std::uint64_t run_id = 0;
    std::uint64_t session = 0;
    std::int32_t protocol = 0;
    ProgramPhase phase = ProgramPhase::Idle;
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
    std::vector<ProgramStepState> step_states;
    std::vector<std::size_t> step_visits;
    std::shared_ptr<const ProgramInputs> session_values;
    std::shared_ptr<const ProgramInputs> result_values;
    std::shared_ptr<const ProgramTrace> trace;
    std::vector<std::shared_ptr<const ProgramTrace>> previous_traces;
    std::shared_ptr<const ProgramShownValues> shown_values;
    std::shared_ptr<const ProgramOutput> output;
    std::size_t active_source_line = 0;
    std::size_t failure_source_line = 0;
    std::uint64_t lost_observations = 0;
    std::vector<ProgramEventStats> handlers;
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
        return phase == ProgramPhase::Running || phase == ProgramPhase::AwaitingPacket || phase == ProgramPhase::AwaitingReplacement;
    }
};

class ProgramRunner {
public:
    using Interface = std::function<std::expected<InterfaceReceipt, std::string>(const SessionSnapshot&, const InterfaceRequest&)>;
    using NetworkDelay = std::function<std::expected<void, std::string>(const SessionSnapshot&, std::optional<std::uint64_t>, std::optional<std::uint64_t>, std::function<bool()>)>;
    using Send = std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection)>;
    using Replace = std::function<std::expected<void, std::string>(std::uint64_t, const PacketReplacementRequest&, PacketDirection, std::uint64_t, ReplacementCompletion, ExecutionPermission)>;
    using CancelReplacement = std::function<void(std::uint64_t)>;
    using Session = std::function<std::optional<SessionSnapshot>(std::uint64_t)>;
    using Entity = std::function<std::optional<EntityRecord>(std::uint64_t, std::int32_t)>;
    using Entities = std::function<EntitySnapshot(std::uint64_t, std::string_view, std::string_view)>;
    using World = std::function<std::shared_ptr<const WorldSnapshot>(std::uint64_t)>;

    ProgramRunner(boost::asio::io_context& context, Send send, std::function<void(std::string)> output, Replace replace = {}, CancelReplacement cancel = {}, Session session = {}, Entity entity = {}, World world = {}, NetworkDelay network_delay = {}, Entities entities = {}, Interface minecraft = {});
    ~ProgramRunner();

    ProgramRunner(const ProgramRunner&) = delete;
    ProgramRunner& operator=(const ProgramRunner&) = delete;

    std::string run(std::uint64_t session, std::int32_t protocol_version, std::string_view source, const ProgramEventInvocation* event = nullptr, ExecutionPermission permission = {}, const ProgramInputs& inputs = {}, const ProgramAccess& access = {}, ProgramStart start = ProgramStart::Immediate);
    std::expected<bool, std::string> activate();
    std::expected<void, std::string> run_recorded(std::string_view source, const CaptureRecord& record, std::shared_ptr<ProgramEventState> retained, bool record_values = false);
    static std::expected<void, std::string> validate_recorded(const Program& script);

    void drain();
    void wait_for_outputs();
    std::string stop();
    std::string status() const;
    ProgramSnapshot snapshot() const;
    ProgramPhase phase() const;

    std::function<void(std::uint64_t, const PlayPacketEvent&)> observer();
    void observe_blocks(std::uint64_t session, const WorldBlockObservation& event);
    std::function<void(std::uint64_t)> closed_observer();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
