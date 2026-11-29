// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "transport/ProxySession.hpp"

#include <boost/asio/error.hpp>

namespace m1tmc {

struct ProxySessionTestAccess {
    static void complete_write(ProxySession& session, PacketDirection direction, const std::shared_ptr<PendingPacketWrite>& write, const boost::system::error_code& error, std::size_t bytes) {
        auto& queue = session.outbound(direction).queue;

        test::require(queue.push(write) && queue.begin_write() == write, "The statistics fixture must establish an in-progress write.");

        const auto queued = session.snapshot(1);

        test::require(
            queued.client_bytes == 0 &&
            queued.server_bytes == 0 &&
            queued.delayed_writes == 1,
            "Preparing and queuing bytes must not count as transmission."
        );

        session.handle_write_completion(direction, write, error, bytes);
    }
};

}

int main() {
    using namespace m1tmc;

    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        for (const bool partial_failure : {false, true}) {
            boost::asio::io_context context;
            auto session = std::make_shared<ProxySession>(boost::asio::ip::tcp::socket(context), context, UpstreamTarget{}, ProxyMode::Relay, nullptr, nullptr);
            auto write = std::make_shared<PendingPacketWrite>();
            write->data.resize(100);
            const std::size_t written = partial_failure ? 40 : write->data.size();
            unsigned completions = 0;
            write->completion = [&](const boost::system::error_code& error, std::size_t bytes) {
                ++completions;
                const auto current = session->snapshot(1);

                test::require(
                    bytes == written &&
                    static_cast<bool>(error) == partial_failure &&
                    (direction == PacketDirection::ClientToServer ? current.client_bytes : current.server_bytes) == written,
                    "Completion observers must see exactly the bytes actually written, including partial failures."
                );
            };
            const boost::system::error_code error = partial_failure ? boost::asio::error::connection_reset : boost::system::error_code{};
            ProxySessionTestAccess::complete_write(*session, direction, write, error, written);
            const auto completed = session->snapshot(1);

            test::require(
                completed.client_bytes + completed.server_bytes == written &&
                completed.delayed_writes == 0 &&
                completed.delayed_write_bytes == 0 &&
                session->is_closed() == partial_failure &&
                completions == 1,
                "Successful and partial socket writes must share one counter owner and release their queue exactly once."
            );

            session->stop();

            test::require(completions == 1, "Closing after completion must not count or complete the same write again.");
        }
    }
}
