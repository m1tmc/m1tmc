// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ProgramRunner.hpp"

#include <deque>
#include <list>

namespace m1tmc {

struct HistoryLimits {
    std::size_t keys = 2048;
    std::size_t samples = 65536;
    std::size_t bytes = 8 * 1024 * 1024;
};

class TemporalHistory {
public:
    explicit TemporalHistory(HistoryLimits limits = {}) : limits(limits) {}

    void advance(std::int64_t time_us);
    void invalidate(const std::string& identity = {});
    nlohmann::json observe(const std::string& name, const TemporalDefinition& definition, const std::string& identity, const nlohmann::json& key, const nlohmann::json& value, const nlohmann::json& match);
    std::vector<TemporalStatus> snapshot() const;
    TemporalStats stats;

private:
    struct Sample {
        std::int64_t time;
        nlohmann::json value;
    };

    using Key = std::tuple<std::string, std::string, std::string>;

    struct History {
        std::int64_t start;
        std::int64_t expires;
        std::int64_t truncated_until = 0;
        std::deque<Sample> samples;
        nlohmann::json previous;
        std::size_t bytes = 0;
        std::list<Key>::iterator order;
    };

    void discard(const Key& key);
    void aggregate(History& history, const TemporalDefinition& definition, const nlohmann::json& value, bool include, nlohmann::json& result);

    HistoryLimits limits;
    std::map<Key, History> histories;
    std::list<Key> order;
    std::map<std::string, nlohmann::json> summaries;
    std::size_t samples = 0;
    std::size_t bytes = 0;
    std::int64_t now = 0;
};

}
