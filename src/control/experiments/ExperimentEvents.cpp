#include "control/ExperimentEvents.hpp"

#include <algorithm>

namespace m1tmc {

using std::chrono::milliseconds;
using std::size_t;

namespace {

constexpr size_t maximum_pending = 64;
constexpr size_t maximum_positions = 4096;
constexpr milliseconds connection_check_interval{100};

}

bool experiment_observes_spatial_events_only(const ExperimentScript& script) {
    if (script.handlers.empty() || script.sends) {
        return false;
    }

    const bool spatial = std::ranges::all_of(script.handlers, [](const auto& handler) {
        return handler.kind == ExperimentEventKind::Region || handler.kind == ExperimentEventKind::Entity;
    });

    return spatial && std::ranges::none_of(script.steps, [](const auto& step) {
        return step.action == ExperimentAction::NetworkDelay || step.action == ExperimentAction::Await;
    });
}

ExperimentEvents::ExperimentEvents(const ExperimentScript& script)
    : stats(script.handlers.size()), handlers(script.handlers), schedules(handlers.size()) {
    const auto now = Clock::now();

    for (size_t i = 0; i < handlers.size(); ++i) {
        schedules[i].due = now + milliseconds(handlers[i].interval_ms);
    }
}

ExperimentEvents::Pending* ExperimentEvents::reserve(size_t index, Clock::time_point arrival) {
    const auto& handler = handlers[index];
    auto& count = stats[index];

    if (handler.limit && count.invoked >= handler.limit) {
        return nullptr;
    }

    if (arrival < schedules[index].eligible) {
        ++count.cooldown;
        return nullptr;
    }

    if (handler.policy == ExperimentScheduling::Skip && (busy || !queue.empty())) {
        ++count.skipped;
        return nullptr;
    }

    if (handler.policy == ExperimentScheduling::Latest && count.pending) {
        queue.erase(std::ranges::find(queue, index, &Pending::index));
        --count.pending;
        ++count.dropped;
    }

    if (queue.size() == maximum_pending) {
        ++count.dropped;
        return nullptr;
    }

    ++count.pending;
    return &queue.emplace_back(Pending{index, arrival, {}, {}, 0});
}

void ExperimentEvents::observe(const PlayPacketEvent& event) {
    if (event.dropped_events_before) {
        loss = std::to_string(event.dropped_events_before) + " packet observations were lost.";
        return;
    }

    if (event.origin != PlayPacketOrigin::Received || event.injected || event.delivery || event.interception ||
        event.replay_of || event.draft_id || event.decode_error || event.sequence <= sequence) {
        return;
    }

    sequence = event.sequence;
    const auto& packet = event.original;
    const auto now = Clock::now();

    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& handler = handlers[i];

        if (handler.kind != ExperimentEventKind::Packet || handler.state != packet.context.state ||
            (handler.direction && handler.direction != packet.context.direction) ||
            (handler.identifier && handler.identifier != packet.identifier)) {
            continue;
        }

        if (packet.payload.size() > MAXIMUM_SCRIPT_BYTES || event.session_id.size() > 512 || (packet.name && packet.name->size() > 256)) {
            ++stats[i].dropped;
            continue;
        }

        if (auto* item = reserve(i, now)) {
            item->event.packet = event;
            item->event.packet.entities.reset();
            item->event.packet.original.name.reset();

            if (packet.name) {
                item->packet_name = *packet.name;
            }
        }
    }

    if (event.entities && std::ranges::any_of(handlers, [](const auto& handler) {
            return handler.kind == ExperimentEventKind::Entity || (handler.region && !handler.region->block_event());
        })) {
        observe_positions(event);
    }
}

void ExperimentEvents::observe_positions(const PlayPacketEvent& event) {
    const auto& batch = *event.entities;

    if (world && world != batch.world) {
        loss = "The observed world changed.";
        return;
    }

    world = batch.world;

    for (const auto& entity : batch.changes) {
        const auto found = positions.find(entity.id);
        const bool same_lifetime = found != positions.end() && found->second.lifetime == entity.lifetime;

        if (!entity.position || entity.position->sequence != event.sequence || !entity.lifetime) {
            if (same_lifetime) {
                positions.erase(found);
            }

            continue;
        }

        if (found == positions.end() && positions.size() == maximum_positions) {
            loss = "Entity membership exceeds 4096 positions.";
            return;
        }

        const std::array current{entity.position->x, entity.position->y, entity.position->z};
        const auto previous = same_lifetime ? found->second.coordinates : current;
        positions[entity.id] = {entity.lifetime, current};

        for (size_t i = 0; i < handlers.size(); ++i) {
            const auto& handler = handlers[i];
            const auto& region = handler.region;

            if (region) {
                if (region->block_event() || region->dimension != batch.dimension || (region->local_player && !entity.local_player) ||
                    region->contains(previous) == region->entering || region->contains(current) != region->entering) {
                    continue;
                }
            } else if (handler.kind != ExperimentEventKind::Entity) {
                continue;
            }

            if (auto* item = reserve(i, Clock::now())) {
                item->event.spatial = ExperimentSpatialInvocation{
                    event.session_id,
                    *event.protocol_generation,
                    batch.world,
                    event.sequence,
                    event.elapsed_us,
                    event.timestamp_unix_us,
                    entity,
                    previous,
                    region.value_or(ExperimentRegion{})
                };
            }
        }
    }
}

void ExperimentEvents::observe(const WorldBlockObservation& event) {
    if (event.sequence <= block_sequence) {
        return;
    }

    block_sequence = event.sequence;

    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& region = handlers[i].region;

        if (!region || !region->block_event()) {
            continue;
        }

        if ((world && world != event.world) || (block_loss && block_loss != event.loss_epoch)) {
            loss = "Block observations were lost or the world changed.";
            return;
        }

        world = event.world;
        block_loss = event.loss_epoch;

        if (region->dimension != event.dimension || (event.action ? event.action->kind != region->block_action : !region->block_changes)) {
            continue;
        }

        const auto count = event.action ? 1 : event.changes.size();

        for (size_t j = 0; j < count; ++j) {
            const auto change = event.action ? WorldBlockChange{} : event.changes[j];
            const auto& p = event.action ? event.action->position : change.position;

            if (!region->contains({double(p[0]), double(p[1]), double(p[2])})) {
                continue;
            }

            if (auto* item = reserve(i, Clock::now())) {
                auto& block = item->event.block.emplace();
                block.change = change;
                auto& observation = block.observation;
                observation.session = event.session;
                observation.protocol = event.protocol;
                observation.protocol_generation = event.protocol_generation;
                observation.world = event.world;
                observation.loss_epoch = event.loss_epoch;
                observation.dimension = event.dimension;
                observation.release = event.release;
                observation.sequence = event.sequence;
                observation.elapsed_us = event.elapsed_us;
                observation.timestamp_unix_us = event.timestamp_unix_us;
                observation.packet_id = event.packet_id;
                observation.packet_name = event.packet_name;
                observation.mapping = event.mapping;
                observation.action = event.action;
            }
        }
    }
}

ExperimentEvents::Clock::time_point ExperimentEvents::poll(Clock::time_point now) {
    auto wake = now + connection_check_interval;

    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& handler = handlers[i];

        if (!handler.interval_ms || (handler.limit && stats[i].invoked >= handler.limit)) {
            continue;
        }

        auto& schedule = schedules[i];
        const milliseconds interval(handler.interval_ms);

        if (now >= schedule.due) {
            const auto missed = (now - schedule.due) / interval;
            schedule.due += interval * (missed + 1);
            schedule.ticks += missed + 1;
            stats[i].dropped += missed;

            if (auto* item = reserve(i, now)) {
                item->tick = schedule.ticks;
            }
        }

        wake = std::min(wake, schedule.due);
    }

    return wake;
}

std::optional<ExperimentEvents::Pending> ExperimentEvents::next() {
    while (!queue.empty()) {
        auto item = std::move(queue.front());
        queue.pop_front();
        const auto i = item.index;
        auto& count = stats[i];
        --count.pending;

        if (handlers[i].limit && count.invoked >= handlers[i].limit) {
            ++count.skipped;
        } else if (item.arrival < schedules[i].eligible) {
            ++count.cooldown;
        } else {
            return item;
        }
    }

    return {};
}

void ExperimentEvents::started(const Pending& pending) {
    const auto i = pending.index;
    ++stats[i].invoked;
    schedules[i].eligible = pending.arrival + milliseconds(handlers[i].cooldown_ms);
    busy = true;
}

bool ExperimentEvents::finished() const {
    for (size_t i = 0; i < handlers.size(); ++i) {
        if (!handlers[i].limit || stats[i].invoked < handlers[i].limit) {
            return false;
        }
    }

    return true;
}

void ExperimentEvents::clear() {
    for (auto& count : stats) {
        count.dropped += count.pending;
        count.pending = 0;
    }

    queue.clear();
    positions.clear();
}

}
