// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldTargetTestSupport.hpp"

namespace m1tmc::test::region_pick {

class Service : public pick::Service {
public:
    std::uint64_t arm_region() {
        auto request = binding();
        request.region = true;

        return arm(request);
    }

    std::expected<void, std::string> capture(std::uint64_t request, const WorldTargetResult& result, std::size_t expected_corners) {
        auto checked = result;
        const auto issue = world_target_unavailable(result, target::input(*this));

        if (!issue.empty()) {
            checked.selectable = false;
            checked.message = issue;
        }

        return observations->activity().capture_look_corner(request, checked, expected_corners, session->snapshot(2).observation_sequence);
    }

    WorldPickSnapshot wait_corner() const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto current = pick();

            if (current.phase != WorldPickPhase::Waiting || current.corners[0]) {
                return current;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("The decoded block observation must reach the existing staged pick latch");
    }
};

}
