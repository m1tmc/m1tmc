#pragma once

#include "control/ExperimentRunner.hpp"

#include <chrono>
#include <deque>

namespace m1tmc {

bool experiment_observes_spatial_events_only(const ExperimentScript& script);

class ExperimentEvents {
public:
    using Clock = std::chrono::steady_clock;

    struct Pending {
        std::size_t index;
        Clock::time_point arrival;
        ExperimentEventInvocation event{};
        std::optional<std::string> packet_name;
        std::uint64_t tick = 0;
    };

    explicit ExperimentEvents(const ExperimentScript& script);
    void observe(const PlayPacketEvent& event);
    void observe(const WorldBlockObservation& event);
    Clock::time_point poll(Clock::time_point now);
    std::optional<Pending> next();
    void started(const Pending& pending);
    void clear();
    bool finished() const;
    bool pending() const { return !queue.empty(); }

    std::vector<ExperimentEventStats> stats;
    bool busy = false;
    bool idle = false;
    std::string loss;

private:
    struct Position {
        std::uint64_t lifetime;
        std::array<double, 3> coordinates;
    };

    struct Schedule {
        Clock::time_point due{};
        Clock::time_point eligible{};
        std::uint64_t ticks = 0;
    };

    Pending* reserve(std::size_t index, Clock::time_point arrival);
    void observe_positions(const PlayPacketEvent& event);

    const std::vector<ExperimentHandler>& handlers;
    std::vector<Schedule> schedules;
    std::deque<Pending> queue;
    std::map<std::int32_t, Position> positions;
    std::optional<std::uint64_t> world;
    std::optional<std::uint64_t> block_loss;
    std::uint64_t sequence = 0;
    std::uint64_t block_sequence = 0;
};

}
