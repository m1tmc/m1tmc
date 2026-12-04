// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionObservations.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/post.hpp>

#include <atomic>
#include <iostream>
#include <utility>

namespace m1tmc {

namespace {

constexpr std::size_t MAXIMUM_PENDING_BLOCK_OBSERVATIONS = 32;
constexpr std::size_t MAXIMUM_CHUNKS_FOR_IMMEDIATE_POLL = 2;
constexpr unsigned int MAXIMUM_POLLS_BEFORE_WORLD_POLL = 8;
constexpr auto OBSERVATION_POLL_INTERVAL = std::chrono::milliseconds{16};

}

struct ConnectionObservations::Delivery {
    std::atomic<bool> enabled{false};
    std::atomic<std::uint64_t> observer_revision{0};
    std::atomic<std::size_t> pending{0};
    std::atomic<bool> lost{false};
    std::function<void(const WorldBlockObservation&)> observer;
    std::weak_ptr<WorldTracker> world;
};

ConnectionObservations::ConnectionObservations(boost::asio::io_context& context, Outputs outputs) : delivery(std::make_shared<Delivery>()), retained(std::make_shared<WorldActivity>()) {
    world = std::make_shared<WorldTracker>(WorldTrackerLimits{}, [state = delivery, retained = retained, release = std::move(outputs.entity_release), &context](WorldBlockObservation observed) {
        retained->record(observed);

        if (release && observed.packet_name == "login") {
            boost::asio::post(context, [release, identity = observed] { release(identity); });
        }

        const auto observer_revision = state->observer_revision.load();

        if (!state->enabled) {
            return;
        }

        if (observed.changes.empty() &&
            !observed.action &&
            (observed.packet_name == "map_chunk" || observed.packet_name == "update_view_position")) {
            return;
        }

        if (state->pending.fetch_add(1) >= MAXIMUM_PENDING_BLOCK_OBSERVATIONS) {
            --state->pending;
            state->lost = true;
            return;
        }

        boost::asio::post(context, [state, observer_revision, observed = std::move(observed)] {
            --state->pending;

            if (state->observer_revision != observer_revision) {
                return;
            }

            if (state->lost.exchange(false)) {
                if (const auto world = state->world.lock()) {
                    world->record_loss();
                }
            }

            const auto observer = state->observer;

            if (observer) {
                observer(observed);
            }
        });
    });
    delivery->world = world;

    events = std::make_shared<PlayPacketEventDispatcher>(
        [log = outputs.log, writer = std::move(outputs.capture), packets = std::move(outputs.packets), world = world, retained = retained](const PlayPacketEvent& event) mutable {
            retained->record(event);
            world->record(event);

            if (packets) {
                packets(event);
            }

            if (event.dropped_events_before) {
                m1tmc::SynchronizedOutput(std::cout) << "[WARN] [Output] Event output queue overflow: " << event.dropped_events_before << " packet events were lost.\n";
            }

            log_play_packet_event(event, log);

            if (!writer) {
                return;
            }

            const auto written = writer->write(event);

            if (written) {
                return;
            }

            if (written.error() == PlayPacketCaptureError::SizeLimitReached) {
                m1tmc::SynchronizedOutput(std::cout) << "[WARN] [Capture] Capture size limit reached; file capture stopped. Proxy remains active.\n";
            } else {
                m1tmc::SynchronizedOutput(std::cout) << "[ERROR] [Capture] Play packet capture failed; file capture has been disabled.\n";
            }

            writer.reset();
        },
        [world = world, report = std::move(outputs.poll), delayed = 0u](std::size_t pending_chunks) mutable {
            if (pending_chunks <= MAXIMUM_CHUNKS_FOR_IMMEDIATE_POLL || ++delayed >= MAXIMUM_POLLS_BEFORE_WORLD_POLL) {
                world->poll();
                delayed = 0;
            }

            if (report) {
                report();
            }
        },
        std::move(outputs.sessions),
        [world = world, loss = std::move(outputs.loss)](bool lifecycle) {
            if (!lifecycle) {
                world->record_loss();
            }

            if (loss) {
                loss(lifecycle);
            }
        },
        OBSERVATION_POLL_INTERVAL);
}

ConnectionObservations::~ConnectionObservations() {
    stop();
}

void ConnectionObservations::set_block_observer(std::function<void(const WorldBlockObservation&)> observer) {
    delivery->observer = std::move(observer);
    ++delivery->observer_revision;
    delivery->enabled = static_cast<bool>(delivery->observer);
}

void ConnectionObservations::stop() {
    if (!events) {
        return;
    }

    set_block_observer({});
    events->close();
    world->stop();

    stopped_progress = events->progress();
    stopped_drops = events->dropped_events();
    stopped_failures = events->sink_failures();

    events.reset();
    world.reset();
}

bool ConnectionObservations::running() const {
    return static_cast<bool>(events);
}

std::shared_ptr<const WorldSnapshot> ConnectionObservations::world_snapshot(const std::string& session) const {
    return running() ? world->snapshot(session) : nullptr;
}

std::shared_ptr<const WorldActivitySnapshot> ConnectionObservations::activity_snapshot(const std::string& session, std::uint64_t generation) const {
    return retained->snapshot(session, generation, dropped_events(), sink_failures());
}

std::uint64_t ConnectionObservations::dropped_events() const {
    return events ? events->dropped_events() : stopped_drops;
}

std::uint64_t ConnectionObservations::sink_failures() const {
    return events ? events->sink_failures() : stopped_failures;
}

PlayPacketDispatchProgress ConnectionObservations::progress() const {
    return events ? events->progress() : stopped_progress;
}

std::size_t ConnectionObservations::pending_chunks() const {
    return running() ? events->pending_chunks() : 0;
}

}
