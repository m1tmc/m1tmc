// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace m1tmc {

struct ProgramTraceEntry {
    std::size_t line = 0;
    std::size_t step = 0;
    std::string kind;
    std::string path;
    std::string type;
    nlohmann::json value;
    nlohmann::json loops;
    bool truncated = false;
    std::string error;
    std::size_t value_size = 0;

    std::string display() const {
        return (truncated ? "[truncated] " : "") + (error.empty() ? value.dump() : error);
    }

    static ProgramTraceEntry preview(const nlohmann::json& value, const std::string& type, const std::string& error = {});
};

using ProgramShownValues = std::map<std::size_t, std::shared_ptr<const ProgramTraceEntry>>;

struct ProgramOutput {
    std::vector<std::shared_ptr<const ProgramTraceEntry>> entries;
    std::size_t omitted = 0;
};

struct ProgramVisit {
    enum class Outcome { Entered, Completed, Suspended, Failed, TimedOut, Stopped };
    enum class Route { None, True, False, Body, Done };

    std::size_t line = 0;
    std::size_t step = 0;
    std::size_t caller = 0;
    std::size_t iteration = 0;
    std::size_t first_value = 0;
    std::size_t skip_begin = 0;
    std::size_t skip_end = 0;
    std::size_t queued = 0;
    Outcome outcome = Outcome::Entered;
    Route route = Route::None;
    bool resumed = false;
};

struct ProgramTrace {
    std::vector<ProgramTraceEntry> entries;
    std::size_t bytes = 0;
    std::size_t omitted = 0;
    std::size_t failure_line = 0;
    std::string failure_path;
    std::uint64_t invocation = 0;
    std::int64_t elapsed_us = 0;
    std::size_t handler = 0;
    std::vector<ProgramVisit> visits;
    std::size_t omitted_visits = 0;
    bool finished = false;

    static constexpr std::size_t maximum_visits = 512;
    static constexpr std::size_t maximum_previous = 31;

    static std::string bounded_line(const std::string& line, std::size_t maximum = 1024);
    void append(ProgramTraceEntry entry);
};

}
