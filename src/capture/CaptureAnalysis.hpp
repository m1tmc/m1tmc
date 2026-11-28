// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CapturePayload.hpp"

#include <array>
#include <map>
#include <tuple>

namespace m1tmc {

enum class CaptureOutcome { None, Pass, Modify, Drop, Error };

struct CaptureObservation {
    PacketContext context;
    std::int32_t identifier = 0;
    std::uint64_t payload_size = 0;
    unsigned int event = 0;
    bool has_payload = false;
    CaptureOutcome outcome = CaptureOutcome::None;
    bool written = false;
};

struct CapturePacketTotals {
    std::uint64_t received = 0;
    std::uint64_t injected = 0;
    std::uint64_t bytes = 0;
    std::uint64_t metadata = 0;
    std::uint64_t modified = 0;
    std::uint64_t dropped = 0;
    std::uint64_t errors = 0;
};

struct CapturePacketGroup {
    std::int32_t protocol;
    PacketDirection direction;
    std::int32_t identifier;
    CapturePacketTotals totals;
};

class CaptureAnalysis {
public:
    void add(const CaptureObservation& record);
    std::vector<CapturePacketGroup> packet_groups(std::uint64_t offset = 0, std::uint64_t limit = 20) const;
    std::vector<std::string> lines(std::uint64_t offset = 0, std::uint64_t limit = 20) const;

    bool incomplete() const { return group_limit || overflow; }
    const CapturePacketTotals& totals() const { return total; }
    std::size_t group_count() const { return groups.size(); }

private:
    using Key = std::tuple<std::int32_t, PacketDirection, std::int32_t>;

    void accumulate(CapturePacketTotals& target, const CaptureObservation& record);
    void increase(std::uint64_t& target, std::uint64_t amount = 1);

    std::map<Key, CapturePacketTotals> groups;
    CapturePacketTotals total;
    std::array<std::uint64_t, 5> events{};
    std::uint64_t written = 0;
    std::uint64_t failed = 0;
    bool group_limit = false;
    bool overflow = false;
};

CaptureObservation capture_observation(const CaptureRecord& record);

}
