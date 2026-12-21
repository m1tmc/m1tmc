// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramEvents.hpp"
#include "control/ProgramFlow.hpp"

#include <algorithm>

namespace m1tmc {

using std::chrono::milliseconds;
using std::size_t;

namespace {

constexpr size_t maximum_pending = 64;
constexpr size_t maximum_positions = 4096;
constexpr milliseconds connection_check_interval{100};

std::vector<std::string> required_packet_names(const ProgramHandler& handler) {
    using nlohmann::json;
    if (handler.kind != ProgramEventKind::Packet || handler.policy != ProgramScheduling::Queue ||
        !handler.filter || !handler.field.empty() || handler.cooldown_ms) {
        return {};
    }

    const auto& predicate = *handler.filter;
    if (!predicate.contains("operation") || predicate.at("operation") != "greater_equal") {
        return {};
    }
    const auto& comparison = predicate.at("inputs");
    const auto& search = comparison.at(0);
    if (comparison.at(1) != 0 || !search.contains("operation") || search.at("operation") != "index_of") {
        return {};
    }

    const auto& arguments = search.at("inputs");
    const auto& names = arguments.at(0);
    const json field{{"access", "name"}, {"input", {{"packet", handler.name}}}};
    if (!names.is_array() || names.size() > 64 || arguments.at(1) != field ||
        !std::ranges::all_of(names, [](const json& value) { return value.is_string(); })) {
        return {};
    }
    return names.get<std::vector<std::string>>();
}

}

bool program_accepts_observation_session(const Program& script) {
    if (script.handlers.empty() || script.sends) {
        return false;
    }

    return script.handlers.front().state == ProtocolState::Play && !find_program_step(script, [](const auto& step) {
        return step.action == ProgramAction::NetworkDelay || step.action == ProgramAction::Await;
    });
}

ProgramEvents::ProgramEvents(const Program& script)
    : stats(script.handlers.size()), handlers(script.handlers), schedules(handlers.size()), temporal(!script.temporal.empty()) {
    for (size_t i = 0; i < handlers.size(); ++i) {
        schedules[i].packet_names = required_packet_names(handlers[i]);
    }
    start_timers();
}

void ProgramEvents::start_timers() {
    const auto now = Clock::now();

    for (size_t i = 0; i < handlers.size(); ++i) {
        schedules[i].due = now + milliseconds(handlers[i].interval_ms);
    }
}

void ProgramEvents::menu_opened(const std::weak_ptr<const std::string>& opening) {
    const auto id = opening.lock();
    if (!id) {
        return;
    }

    const auto now = Clock::now();
    for (size_t i = 0; i < handlers.size(); ++i) {
        if (handlers[i].menu == *id) {
            auto& schedule = schedules[i];
            schedule.opening = opening;
            schedule.due = now + milliseconds(handlers[i].interval_ms);
            schedule.eligible = {};
            schedule.ticks = 0;
        }
    }
}

ProgramEvents::Pending* ProgramEvents::reserve(size_t index, Clock::time_point arrival) {
    const auto& handler = handlers[index];
    auto& count = stats[index];

    if (handler.limit && count.invoked >= handler.limit) {
        return nullptr;
    }

    if (arrival < schedules[index].eligible) {
        ++count.cooldown;
        return nullptr;
    }

    if (handler.policy == ProgramScheduling::Skip && (busy || !queue.empty())) {
        ++count.skipped;
        ++epoch;
        return nullptr;
    }

    if (handler.policy == ProgramScheduling::Latest && count.pending) {
        queue.erase(std::ranges::find(queue, index, &Pending::index));
        --count.pending;
        ++count.dropped;
        ++epoch;
    }

    if (queue.size() == maximum_pending) {
        ++count.dropped;
        ++epoch;
        return nullptr;
    }

    ++count.pending;
    return &queue.emplace_back(Pending{index, arrival, {}, {}, 0, epoch, arrival, {}, 0});
}

bool program_packet_matches(const ProgramHandler& handler, const PacketContext& context, std::int32_t identifier) {
    return handler.kind == ProgramEventKind::Packet &&
        handler.state == context.state &&
        (!handler.direction || handler.direction == context.direction) &&
        (!handler.identifier || *handler.identifier == identifier);
}

void ProgramEvents::observe(const PlayPacketEvent& event, bool recovering_wait) {
    if (event.dropped_events_before && (temporal || recovering_wait)) {
        ++epoch;
        positions.clear();

        if (recovering_wait) {
            return;
        }
    } else if (event.dropped_events_before) {
        loss = std::to_string(event.dropped_events_before) + " packet observations were lost.";
        return;
    }

    if (event.origin != PlayPacketOrigin::Received || event.injected || event.delivery || event.interception ||
        event.replay_of || event.draft_id) {
        return;
    }

    if (event.sequence <= sequence || (temporal && (event.received_at == Clock::time_point{} || event.received_at < last_receipt))) {
        ++epoch;
        positions.clear();
        ++ordering;
        return;
    }

    sequence = event.sequence;
    last_receipt = event.received_at;

    if (event.decode_error) {
        ++epoch;
        ++malformed;
        return;
    }

    if (temporal && event.entities) {
        if (world && (*world != event.entities->world || dimension != event.entities->dimension)) {
            ++epoch;
            positions.clear();
        }

        world = event.entities->world;
        dimension = event.entities->dimension;
    }
    const auto& packet = event.original;
    const auto now = Clock::now();

    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& handler = handlers[i];

        if (!program_packet_matches(handler, packet.context, packet.identifier)) {
            continue;
        }

        const auto& names = schedules[i].packet_names;
        if (!names.empty() && (!packet.name || std::ranges::find(names, *packet.name) == names.end())) {
            ++stats[i].filtered;
            continue;
        }

        if (packet.payload.size() > MAXIMUM_SCRIPT_BYTES || event.session_id.size() > 512 || (packet.name && packet.name->size() > 256)) {
            ++stats[i].dropped;
            ++epoch;
            continue;
        }

        if (auto* item = reserve(i, now)) {
            item->observed = event.received_at;
            item->event.packet = event;
            item->event.packet.entities.reset();
            item->event.packet.original.name.reset();

            if (packet.name) {
                item->packet_name = *packet.name;
            }
        }
    }

    if (event.entities && std::ranges::any_of(handlers, [](const auto& handler) {
            return handler.kind == ProgramEventKind::Entity || (handler.region && !handler.region->block_event());
        })) {
        observe_positions(event);
    }
}

void ProgramEvents::observe(const MenuClick& click) {
    const auto now = Clock::now();
    for (size_t i = 0; i < handlers.size(); ++i) {
        if (handlers[i].kind == ProgramEventKind::MenuClick) {
            if (auto* item = reserve(i, now)) {
                item->click = click;
            }
        }
    }
}

void ProgramEvents::observe_positions(const PlayPacketEvent& event) {
    const auto& batch = *event.entities;

    if (world && world != batch.world) {
        loss = "The observed world changed.";
        return;
    }

    world = batch.world;

    if (batch.changes.size() > 256 || batch.dimension.size() > 256) {
        positions.clear();
        ++epoch;
        return;
    }

    for (std::size_t index = 0; index < batch.changes.size(); ++index) {
        const auto& entity = batch.changes[index];
        const auto& point = entity.position;
        const bool lifetime = entity.reliable_lifetime && entity.lifetime && batch.world;
        const bool anchored = lifetime && point && point->anchor_sequence && point->sequence == event.sequence &&
            std::isfinite(point->x) && std::isfinite(point->y) && std::isfinite(point->z);

        for (size_t i = 0; i < handlers.size(); ++i) {
            if (!handlers[i].snapshot || event.original.payload.size() > MAXIMUM_SCRIPT_BYTES) {
                continue;
            }

            auto* item = reserve(i, Clock::now());

            if (!item) {
                continue;
            }

            item->observed = event.received_at;
            item->event.packet = event;
            item->event.packet.entities.reset();
            item->event.packet.original.name.reset();

            if (event.original.name) {
                item->packet_name = *event.original.name;
            }

            item->sub_index = index;
            item->snapshot = {
                {"id", entity.id},
                {"lifetime", std::to_string(entity.lifetime)},
                {"world", std::to_string(batch.world)},
                {"dimension", batch.dimension},
                {"localPlayer", entity.local_player},
                {"lifetimeKnown", lifetime},
                {"positionKnown", anchored},
                {"trackingEnded", entity.tracking_ended}
            };

            if (entity.type_name && !entity.type_name->empty()) {
                item->snapshot["typeName"] = *entity.type_name;
            }

            if (anchored) {
                item->snapshot["x"] = point->x;
                item->snapshot["y"] = point->y;
                item->snapshot["z"] = point->z;
                item->snapshot["anchorSequence"] = std::to_string(point->anchor_sequence);
                item->snapshot["positionProvenance"] = point->relative ? "anchored_relative" : "absolute";
            }
        }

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
            } else if (handler.kind != ProgramEventKind::Entity || handler.snapshot) {
                continue;
            }

            if (auto* item = reserve(i, Clock::now())) {
                item->observed = event.received_at;
                item->event.spatial = ProgramSpatialInvocation{
                    event.session_id,
                    *event.protocol_generation,
                    batch.world,
                    event.sequence,
                    event.elapsed_us,
                    event.timestamp_unix_us,
                    entity,
                    previous,
                    region.value_or(ProgramRegion{})
                };
            }
        }
    }
}

void ProgramEvents::observe(const WorldBlockObservation& event) {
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

ProgramEvents::Clock::time_point ProgramEvents::poll(Clock::time_point now) {
    auto wake = now + connection_check_interval;

    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& handler = handlers[i];

        if (!handler.interval_ms || (handler.limit && stats[i].invoked >= handler.limit)) {
            continue;
        }

        auto& schedule = schedules[i];
        if (!handler.menu.empty() && schedule.opening.expired()) {
            continue;
        }
        const milliseconds interval(handler.interval_ms);

        if (now >= schedule.due) {
            const auto missed = (now - schedule.due) / interval;
            schedule.due += interval * (missed + 1);
            schedule.ticks += missed + 1;
            stats[i].dropped += missed;
            epoch += missed;

            if (auto* item = reserve(i, now)) {
                item->tick = schedule.ticks;
                item->opening = schedule.opening;
            }
        }

        wake = std::min(wake, schedule.due);
    }

    return wake;
}

std::optional<ProgramEvents::Pending> ProgramEvents::next() {
    while (!queue.empty()) {
        auto item = std::move(queue.front());
        queue.pop_front();
        const auto i = item.index;
        auto& count = stats[i];
        --count.pending;

        if ((item.click && item.click->revision.expired()) || (!handlers[i].menu.empty() && item.opening.expired())) {
            ++count.dropped;
        } else if (handlers[i].limit && count.invoked >= handlers[i].limit) {
            ++count.skipped;
        } else if (item.arrival < schedules[i].eligible) {
            ++count.cooldown;
        } else {
            return item;
        }
    }

    return {};
}

void ProgramEvents::started(const Pending& pending) {
    const auto i = pending.index;
    ++stats[i].invoked;
    schedules[i].eligible = pending.arrival + milliseconds(handlers[i].cooldown_ms);
    busy = true;
}

bool ProgramEvents::finished() const {
    for (size_t i = 0; i < handlers.size(); ++i) {
        if (!handlers[i].limit || stats[i].invoked < handlers[i].limit) {
            return false;
        }
    }

    return true;
}

void ProgramEvents::clear() {
    for (auto& count : stats) {
        count.dropped += count.pending;
        count.pending = 0;
    }

    queue.clear();
    positions.clear();
}

}
