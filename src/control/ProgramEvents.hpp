// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ProgramRunner.hpp"

#include <chrono>
#include <deque>

namespace m1tmc {

bool program_accepts_observation_session(const Program& script);
bool program_packet_matches(const ProgramHandler& handler, const PacketContext& context, std::int32_t identifier);

class ProgramEvents {
public:
    using Clock = std::chrono::steady_clock;

    struct Pending {
        std::size_t index;
        Clock::time_point arrival;
        ProgramEventInvocation event{};
        std::optional<std::string> packet_name;
        std::uint64_t tick = 0;
        std::uint64_t epoch = 0;
        Clock::time_point observed{};
        nlohmann::json snapshot;
        std::size_t sub_index = 0;
        std::optional<MenuClick> click = {};
        std::weak_ptr<const std::string> opening = {};
    };

    explicit ProgramEvents(const Program& script);
    void start_timers();
    void menu_opened(const std::weak_ptr<const std::string>& opening);
    void observe(const PlayPacketEvent& event, bool recovering_wait = false);
    void observe(const WorldBlockObservation& event);
    void observe(const MenuClick& click);
    Clock::time_point poll(Clock::time_point now);
    std::optional<Pending> next();
    void started(const Pending& pending);
    void clear();
    bool finished() const;
    bool pending() const { return !queue.empty(); }

    std::vector<ProgramEventStats> stats;
    bool busy = false;
    bool idle = false;
    std::string loss;
    std::uint64_t malformed = 0;
    std::uint64_t ordering = 0;

private:
    struct Position {
        std::uint64_t lifetime;
        std::array<double, 3> coordinates;
    };

    struct Schedule {
        Clock::time_point due{};
        Clock::time_point eligible{};
        std::uint64_t ticks = 0;
        std::weak_ptr<const std::string> opening;
        std::vector<std::string> packet_names;
    };

    Pending* reserve(std::size_t index, Clock::time_point arrival);
    void observe_positions(const PlayPacketEvent& event);

    const std::vector<ProgramHandler>& handlers;
    std::vector<Schedule> schedules;
    std::deque<Pending> queue;
    std::map<std::int32_t, Position> positions;
    std::optional<std::uint64_t> world;
    std::optional<std::uint64_t> block_loss;
    bool temporal = false;
    std::uint64_t epoch = 0;
    Clock::time_point last_receipt{};
    std::string dimension;
    std::uint64_t sequence = 0;
    std::uint64_t block_sequence = 0;
};

}
