// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "scripting/JavaScriptRuntime.hpp"

#include <atomic>
#include <future>
#include <iostream>

namespace m1tmc::test::javascript {

struct ManualClock {
    std::atomic<std::int64_t> elapsed{0};

    auto now() const {
        return std::chrono::steady_clock::time_point(std::chrono::milliseconds(elapsed.load()));
    }
};

template <class Result>
Result finish_with_deadline(std::future<Result> future, std::string_view message) {
    require(future.wait_for(std::chrono::seconds(3)) == std::future_status::ready, message);

    return future.get();
}

inline void succeeded(JavaScriptRuntime::Result result) {
    if (!result) {
        throw std::runtime_error(result.error());
    }
}

inline PlayPacketEvent received_slot_packet(PlayPacketEventSource& source, unsigned slot = 5, std::uint64_t generation = 1) {
    auto event = source.make_received_event({52, {std::byte{0}, static_cast<std::byte>(slot)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    event.protocol_generation = generation;

    return event;
}

inline void settle(JavaScriptRuntime& runtime, unsigned turns, std::string_view deadline_message) {
    for (unsigned turn = 0; turn < turns; ++turn) {
        const auto result = finish_with_deadline(runtime.synchronize(), deadline_message);

        if (!result) {
            for (const auto& message : runtime.take_messages()) {
                std::cerr << message.text << '\n';
            }
        }

        succeeded(result);
    }
}

inline std::vector<std::string> messages(JavaScriptRuntime& runtime) {
    std::vector<std::string> result;

    for (const auto& message : runtime.take_messages()) {
        require(!message.error, message.text);

        result.push_back(message.text);
    }

    return result;
}

}
