// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace m1tmc {

struct ExperimentTraceEntry {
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

    static ExperimentTraceEntry preview(const nlohmann::json& value, const std::string& type, const std::string& error = {});
};

using ExperimentShownValues = std::map<std::size_t, std::shared_ptr<const ExperimentTraceEntry>>;

struct ExperimentTrace {
    std::vector<ExperimentTraceEntry> entries;
    std::size_t bytes = 0;
    std::size_t omitted = 0;
    std::size_t failure_line = 0;
    std::string failure_path;

    void append(ExperimentTraceEntry entry);
};

}
