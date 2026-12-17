// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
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

struct ProgramTrace {
    std::vector<ProgramTraceEntry> entries;
    std::size_t bytes = 0;
    std::size_t omitted = 0;
    std::size_t failure_line = 0;
    std::string failure_path;

    static std::string bounded_line(const std::string& line, std::size_t maximum = 1024);
    void append(ProgramTraceEntry entry);
};

}
