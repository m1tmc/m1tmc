// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTracker.hpp"
#include "research/WorldGeometry.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace m1tmc {

using std::int64_t;
using std::make_shared;
using std::size_t;
using std::uint64_t;

void WorldTracker::poll() {
    if (cancellation.stop_requested() || applied_loss != loss_epoch.load()) {
        return;
    }

    const auto started = std::chrono::steady_clock::now();
    int completed = 0;
    auto selected = states.upper_bound(mesh_session);

    for (size_t visited = 0; visited < states.size(); ++visited) {
        if (selected == states.end()) {
            selected = states.begin();
        }

        auto& state = selected->second;
        mesh_session = selected->first;
        ++selected;

        const auto protocol = get_protocol_definition(state.view.protocol);

        if (!protocol || !protocol->chunks || state.dirty.size() == state.deferred.size()) {
            continue;
        }

        const auto candidates = mesh_candidates(state);
        bool changed = false;

        for (const auto& coordinate : candidates) {
            if (completed == 4 || cancellation.stop_requested()) {
                break;
            }

            if (!state.dirty.erase(coordinate)) {
                continue;
            }

            remesh(state, coordinate, *protocol->chunks);
            changed = true;
            ++completed;

            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) {
                break;
            }
        }

        if (changed) {
            publish(state);
        }

        if (completed == 4 || std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) {
            break;
        }
    }
}

std::vector<WorldTracker::Coordinate> WorldTracker::mesh_candidates(State& state) {
    std::vector<Coordinate> candidates;

    for (const auto& [coordinate, ticket] : state.dirty) {
        if (!state.deferred.contains(coordinate)) {
            candidates.push_back(coordinate);
        }
    }

    std::sort(candidates.begin(), candidates.end(), [&](auto left, auto right) { return nearer(state, left, right); });

    if (!candidates.empty() && ++state.mesh_pass % 4 == 0) {
        const auto oldest = std::min_element(candidates.begin(), candidates.end(), [&](auto left, auto right) { return state.dirty.at(left) < state.dirty.at(right); });
        std::rotate(candidates.begin(), oldest, oldest + 1);
    }

    return candidates;
}

bool WorldTracker::nearer(const State& state, Coordinate left, Coordinate right) const {
    if (state.center) {
        const auto distance = [&](Coordinate point) {
            const auto x = std::abs(static_cast<int64_t>(point.first) - state.center->first);
            const auto z = std::abs(static_cast<int64_t>(point.second) - state.center->second);

            return std::pair{std::max(x, z), x + z};
        };

        if (distance(left) != distance(right)) {
            return distance(left) < distance(right);
        }
    } else if (state.chunks.at(left)->sequence != state.chunks.at(right)->sequence) {
        return state.chunks.at(left)->sequence > state.chunks.at(right)->sequence;
    }

    return left < right;
}

void WorldTracker::remesh(State& state, Coordinate coordinate, const ChunkPacketLayout& layout) {
    const auto found = state.chunks.find(coordinate);

    if (found == state.chunks.end() || found->second->status != WorldChunkStatus::Decoded) {
        return;
    }

    const auto started = std::chrono::steady_clock::now();
    const auto& chunk = *found->second;
    const auto adjacent = [&](int x, int z) -> const WorldChunk* {
        const auto item = state.chunks.find({coordinate.first + x, coordinate.second + z});

        return item != state.chunks.end() && item->second->status == WorldChunkStatus::Decoded ? item->second.get() : nullptr;
    };

    const WorldMeshNeighbors neighbors{
        adjacent(-1, 0),
        adjacent(1, 0),
        adjacent(0, -1),
        adjacent(0, 1)
    };
    auto mesh = build_world_mesh(chunk, neighbors, layout, limits.faces_per_chunk, cancellation.get_token());

    if (!mesh) {
        return;
    }

    ++state.view.mesh_rebuilds;
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    state.view.mesh_microseconds += elapsed;
    state.view.maximum_mesh_microseconds = std::max(state.view.maximum_mesh_microseconds, static_cast<uint64_t>(elapsed));

    size_t bytes = 0;

    for (const auto& [key, item] : state.chunks) {
        if (key != coordinate && item->mesh) {
            bytes += item->mesh->bytes();
        }
    }

    if (bytes + mesh->bytes() > limits.mesh_bytes) {
        std::vector<Coordinate> released;
        size_t recoverable = 0;

        for (const auto& [key, item] : state.chunks) {
            if (key != coordinate && item->mesh && nearer(state, coordinate, key)) {
                released.push_back(key);
                recoverable += item->mesh->bytes();
            }
        }

        if (bytes - recoverable + mesh->bytes() > limits.mesh_bytes) {
            state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
            state.deferred[coordinate] = mesh->bytes();

            return;
        }

        std::sort(released.begin(), released.end(), [&](auto left, auto right) { return nearer(state, right, left); });

        for (const auto& key : released) {
            if (bytes + mesh->bytes() <= limits.mesh_bytes) {
                break;
            }

            auto next = make_shared<WorldChunk>(*state.chunks.at(key));
            const auto cost = next->mesh->bytes();
            bytes -= cost;
            next->mesh.reset();

            state.chunks[key] = std::move(next);
            state.chunks_changed = true;
            state.dirty.try_emplace(key, ++state.mesh_ticket);
            state.deferred[key] = cost;
            ++state.view.mesh_evictions;
        }
    }

    if (bytes + mesh->bytes() > limits.mesh_bytes) {
        state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
        state.deferred[coordinate] = mesh->bytes();

        return;
    }

    const auto next_cost = mesh->bytes();
    auto next = make_shared<WorldChunk>(chunk);
    next->mesh = std::move(mesh);
    found->second = std::move(next);
    state.chunks_changed = true;

    if (!state.deferred.empty()) {
        auto available = limits.mesh_bytes - bytes - next_cost;

        for (auto item = state.deferred.begin(); item != state.deferred.end();) {
            const auto current = state.chunks.find(item->first);
            const auto retained = current != state.chunks.end() && current->second->mesh ? current->second->mesh->bytes() : 0;
            const auto needed = item->second - std::min(item->second, retained);

            if (needed <= available) {
                available -= needed;
                item = state.deferred.erase(item);
            } else {
                ++item;
            }
        }
    }
}

void WorldTracker::replace(State& state, WorldChunk chunk, bool neighbors) {
    const Coordinate coordinate{chunk.x, chunk.z};
    const auto previous = state.chunks.find(coordinate);
    const bool retained = previous != state.chunks.end() && previous->second->status == WorldChunkStatus::Decoded;

    if (previous != state.chunks.end() && chunk.sequence < previous->second->evidence_sequence) {
        ++state.view.ignored_updates;
        return;
    }

    chunk.evidence_sequence = chunk.sequence;
    auto pending = state.pending_light.extract(coordinate);
    if (chunk.status == WorldChunkStatus::Decoded) {
        chunk.loaded_sequence = retained ? previous->second->loaded_sequence : chunk.sequence;
        if (pending && pending.mapped().sequence <= chunk.sequence) {
            chunk.lighting = std::move(pending.mapped().lighting);
        }
        for (auto& [offset, entity] : chunk.block_entities) {
            if (!entity.sequence) {
                entity.sequence = chunk.sequence;
            }
        }
        chunk.mesh.reset();
    }

    if (chunk.status != WorldChunkStatus::Decoded && retained && previous->second->mesh) {
        state.deferred.clear();
    }

    state.chunks[coordinate] = make_shared<const WorldChunk>(std::move(chunk));
    state.chunks_changed = true;
    trim(state, retained ? std::nullopt : std::optional{coordinate});
    queue_mesh(state, coordinate);

    if (neighbors && (retained || (state.chunks.contains(coordinate) && state.chunks.at(coordinate)->status == WorldChunkStatus::Decoded))) {
        for (auto offset : {Coordinate{-1, 0}, Coordinate{1, 0}, Coordinate{0, -1}, Coordinate{0, 1}}) {
            queue_mesh(state, {coordinate.first + offset.first, coordinate.second + offset.second});
        }
    }
}

void WorldTracker::trim(State& state, std::optional<Coordinate> incoming) {
    size_t bytes = 0;
    size_t decoded = 0;
    size_t unloaded = 0;

    for (const auto& [coordinate, chunk] : state.chunks) {
        bytes += chunk->bytes();
        decoded += chunk->status == WorldChunkStatus::Decoded;
        unloaded += chunk->status == WorldChunkStatus::Unloaded;
    }

    while (!state.chunks.empty() && (
        (limits.chunks && decoded > limits.chunks) ||
        bytes > limits.bytes ||
        unloaded > 128 ||
        state.chunks.size() > 65536
    )) {
        state.chunks_changed = true;
        auto remove = state.chunks.end();

        for (auto item = state.chunks.begin(); item != state.chunks.end(); ++item) {
            if (item->second->status == WorldChunkStatus::Unloaded && (remove == state.chunks.end() || item->second->sequence < remove->second->sequence)) {
                remove = item;
            }
        }

        if (remove != state.chunks.end()) {
            bytes -= remove->second->bytes();
            --unloaded;
            state.chunks.erase(remove);
            continue;
        }

        for (auto item = state.chunks.begin(); item != state.chunks.end(); ++item) {
            if (item->second->status == WorldChunkStatus::Decoded && (remove == state.chunks.end() || nearer(state, remove->first, item->first))) {
                remove = item;
            }
        }

        if (remove == state.chunks.end()) {
            remove = state.chunks.begin();
            bytes -= remove->second->bytes();
            state.chunks.erase(remove);
            ++state.view.metadata_discards;
            continue;
        }

        const auto key = remove->first;

        if (remove->second->mesh) {
            state.deferred.clear();
        }

        if (state.chunks.size() > 65536) {
            bytes -= remove->second->bytes();
            state.chunks.erase(remove);
            ++state.view.metadata_discards;
        } else {
            auto unavailable = make_shared<WorldChunk>();
            unavailable->x = key.first;
            unavailable->z = key.second;
            unavailable->min_y = remove->second->min_y;
            unavailable->height = remove->second->height;
            unavailable->sequence = remove->second->sequence;
            unavailable->evidence_sequence = remove->second->evidence_sequence;
            unavailable->loaded_sequence = remove->second->loaded_sequence;
            unavailable->status = WorldChunkStatus::ResourceLimited;
            bytes -= remove->second->bytes() - unavailable->bytes();
            remove->second = std::move(unavailable);
        }

        --decoded;
        state.dirty.erase(key);
        state.deferred.erase(key);

        if (incoming == key) {
            ++state.view.not_retained;
        } else {
            ++state.view.evicted;

            for (auto offset : {Coordinate{-1, 0}, Coordinate{1, 0}, Coordinate{0, -1}, Coordinate{0, 1}}) {
                queue_mesh(state, {key.first + offset.first, key.second + offset.second});
            }
        }
    }
}

void WorldTracker::queue_mesh(State& state, Coordinate coordinate) {
    const auto found = state.chunks.find(coordinate);

    if (found != state.chunks.end() && found->second->status == WorldChunkStatus::Decoded) {
        if (found->second->mesh) {
            auto next = make_shared<WorldChunk>(*found->second);
            next->mesh.reset();
            found->second = std::move(next);
            state.chunks_changed = true;
        }

        state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
        state.deferred.erase(coordinate);
    } else {
        state.dirty.erase(coordinate);
        state.deferred.erase(coordinate);
    }
}

}
