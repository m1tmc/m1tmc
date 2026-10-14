#pragma once

#include "control/ExperimentScript.hpp"
#include "control/PacketReplacement.hpp"
#include "events/PlayPacketEvent.hpp"

#include <boost/asio/io_context.hpp>
#include <functional>
#include <memory>
#include <optional>

namespace m1tmc {

class ExperimentRunner {
public:
    using Send = std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection)>;
    using Replace = std::function<std::expected<void, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection, std::uint64_t, ReplacementCompletion)>;
    using CancelReplacement = std::function<void(std::uint64_t)>;
    ExperimentRunner(boost::asio::io_context& context, Send send, std::function<void(std::string)> output, Replace replace = {}, CancelReplacement cancel = {});
    ~ExperimentRunner();
    ExperimentRunner(const ExperimentRunner&) = delete;
    ExperimentRunner& operator=(const ExperimentRunner&) = delete;
    std::string stop();
    std::string status() const;
    std::string run(std::uint64_t session, std::int32_t protocol_version, std::string_view source);
    std::function<void(std::uint64_t, const PlayPacketEvent&)> observer();
    std::function<void(std::uint64_t)> closed_observer();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
