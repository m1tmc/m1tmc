// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTarget.hpp"
#include "WorldCoordinates.hpp"
#include "protocol/BlockGeometry.hpp"
#include "protocol/LocalEntityReference.hpp"
#include "protocol/LocalGeometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace m1tmc {

namespace {

using Point = std::array<double, 3>;

std::uint64_t chunk_key(std::int32_t x, std::int32_t z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(z);
}

Point position(const EntityPosition& value) {
    return {value.x, value.y, value.z};
}

bool valid_position(const EntityPosition& value) {
    return std::isfinite(value.x) &&
        std::isfinite(value.y) &&
        std::isfinite(value.z) &&
        std::abs(value.x) <= 30000000 &&
        std::abs(value.z) <= 30000000 &&
        std::abs(value.y) <= 20000000;
}

std::string viewpoint_issue(const WorldTargetInput& input, std::chrono::steady_clock::time_point now) {
    const auto& observed = input.observed;

    if (!input.client_camera) {
        const auto viewpoint = observed_player_viewpoint(observed.protocol, observed.player, observed.orientation, now);

        if (!viewpoint.available) {
            return viewpoint.issue;
        }
    } else {
        const auto& camera = *input.client_camera;
        double length = 0;

        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(camera.origin[axis]) || std::abs(camera.origin[axis]) > 30000000 || !std::isfinite(camera.direction[axis])) {
                return "Client camera contains invalid coordinates";
            }

            length += camera.direction[axis] * camera.direction[axis];
        }

        if (std::abs(length - 1) > 0.001) {
            return "Client camera direction is not a unit vector";
        }
    }

    if (
        !input.source ||
        !input.source->dimension.available ||
        !observed.world_sequence ||
        observed.dimension.empty()
    ) {
        return "Observed world/dimension data is unavailable";
    }

    const auto& source = *input.source;

    if (
        source.session != observed.session ||
        source.protocol != observed.protocol ||
        source.protocol_generation != observed.protocol_generation ||
        source.dimension_sequence != observed.world_sequence ||
        source.world_name != observed.dimension ||
        (!input.client_camera && observed.player->world != observed.world)
    ) {
        return "Player and terrain belong to different connection, protocol or dimension observations";
    }

    return {};
}

std::optional<double> box_intersection(const Point& origin, const Point& direction, const Point& minimum, const Point& maximum, double limit) {
    double enter = 0;
    double leave = limit;

    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (std::abs(direction[axis]) < 1e-12) {
            if (origin[axis] < minimum[axis] || origin[axis] > maximum[axis]) {
                return {};
            }
        } else {
            auto first = (minimum[axis] - origin[axis]) / direction[axis];
            auto last = (maximum[axis] - origin[axis]) / direction[axis];

            if (first > last) {
                std::swap(first, last);
            }

            enter = std::max(enter, first);
            leave = std::min(leave, last);

            if (enter > leave) {
                return {};
            }
        }
    }

    return enter;
}

Point ray_point(const Point& origin, const Point& direction, double distance) {
    return {origin[0] + direction[0] * distance, origin[1] + direction[1] * distance, origin[2] + direction[2] * distance};
}

}

bool client_target_dimension_matches(const ClientTarget& target, const WorldSnapshot& source) {
    const auto* definition = get_protocol_definition(source.protocol);

    if (
        !definition ||
        !definition->chunks ||
        target.dimension < -1 ||
        target.dimension > 1
    ) {
        return false;
    }

    if (definition->chunks->numeric_dimension) {
        return source.world_name == "Dimension " + std::to_string(target.dimension);
    }

    const std::string_view name = target.dimension == -1 ? "minecraft:the_nether" : target.dimension == 1 ? "minecraft:the_end" : "minecraft:overworld";

    return source.world_name == name;
}

WorldTargetResult target_observed_world(const WorldTargetInput& input, double maximum_distance, std::stop_token stop, std::chrono::steady_clock::time_point now) {
    const auto started = std::chrono::steady_clock::now();

    if (now == std::chrono::steady_clock::time_point{}) {
        now = started;
    }

    WorldTargetResult result;
    result.source = input.source;
    result.reference_release = input.observed.reference_release;
    result.client_camera = input.client_camera.has_value();
    result.player = input.observed.player;
    result.orientation = input.observed.orientation;
    result.maximum_distance = maximum_distance;

    const auto finish = [&] {
        result.microseconds = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();

        return result;
    };

    result.message = viewpoint_issue(input, now);

    if (!result.message.empty()) {
        return finish();
    }

    if (!std::isfinite(maximum_distance) || maximum_distance < 16 || maximum_distance > 8192) {
        result.message = "Choose a ray distance from 16 to 8192 blocks";

        return finish();
    }

    const auto* definition = get_protocol_definition(input.observed.protocol);

    if (!definition || !definition->chunks) {
        result.message = "Observed-world targeting is unsupported for this protocol";

        return finish();
    }

    const auto viewpoint = observed_player_viewpoint(input.observed.protocol, result.player, result.orientation, now);
    result.eye_height = viewpoint.eye_height;
    result.eye_evidence = viewpoint.eye_evidence;
    result.origin = viewpoint.origin;
    result.direction = viewpoint.direction;

    if (input.client_camera) {
        result.orientation = {};
        result.origin = input.client_camera->origin;
        result.direction = input.client_camera->direction;
        result.eye_height = 0;
        result.eye_evidence = "Actual Minecraft rendered camera at the consumed mouse press";
    }

    if (input.client_target) {
        const auto& target = *input.client_target;
        result.eye_evidence = "Minecraft client ray captured on the client thread";

        if (
            !input.client_camera ||
            target.world_sequence != input.source->dimension_sequence ||
            !client_target_dimension_matches(target, *input.source) ||
            !input.observed.player ||
            !input.observed.player->reliable_lifetime ||
            (input.require_client_hit && input.observed.player->world != input.observed.world) ||
            input.observed.player->id != target.player_id
        ) {
            result.message = "Client target belongs to an unconfirmed world or player lifetime";

            return finish();
        }

        const bool block = target.kind == ClientTargetKind::Block;
        const bool entity = target.kind == ClientTargetKind::Entity;

        if (block || (entity && (input.entities_only || input.require_client_hit))) {
            if (block && input.entities_only) {
                result.message = "The client crosshair targets a block, not an entity";

                return finish();
            }

            WorldRayHit hit;
            hit.point = target.point;
            double squared_distance = 0;

            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double difference = hit.point[axis] - result.origin[axis];
                squared_distance += difference * difference;
            }

            hit.distance = std::sqrt(squared_distance);

            if (!std::isfinite(hit.distance) || hit.distance > maximum_distance) {
                result.message = "Client target lies outside the supported targeting distance";

                return finish();
            }

            if (block) {
                if (
                    std::abs(static_cast<std::int64_t>(target.block[0])) > 30000000 ||
                    std::abs(static_cast<std::int64_t>(target.block[2])) > 30000000 ||
                    target.block[1] < input.source->dimension.min_y ||
                    static_cast<std::int64_t>(target.block[1]) >= input.source->dimension.min_y + input.source->dimension.height
                ) {
                    result.message = "Client block coordinates lie outside the observed dimension";

                    return finish();
                }

                hit.block = target.block;
                hit.state = input.source->block(target.block[0], target.block[1], target.block[2]);

                const auto* chunk = input.source->chunk(world_detail::chunk_coordinate(target.block[0]), world_detail::chunk_coordinate(target.block[2]));

                if (chunk && chunk->status == WorldChunkStatus::Decoded && hit.state) {
                    hit.chunk_lifetime = chunk->loaded_sequence;
                }

                hit.geometry = "Client-confirmed block coordinates and hit vector; detailed geometry is optional";
            } else {
                const auto found = std::find_if(input.observed.entities.begin(), input.observed.entities.end(), [&](const auto& candidate) {
                    return candidate.id == target.entity_id &&
                        candidate.world == input.observed.world &&
                        candidate.reliable_lifetime &&
                        target.entity_lifetime != 0 &&
                        candidate.lifetime == target.entity_lifetime;
                });

                if (found == input.observed.entities.end() || !found->position) {
                    result.message = "Client entity ID has no matching acknowledged observed lifetime";

                    return finish();
                }

                hit.entity = *found;
                hit.geometry = "Client-confirmed entity ID and hit vector; bound to its observed lifetime";
            }

            result.intersections.push_back(std::move(hit));
            result.client_confirmed = true;
            result.selectable = true;
            result.message = block ? "Block selected from the vanilla client crosshair" : "Entity selected from the vanilla client crosshair and observed lifetime";

            return finish();
        }
    }

    if (input.require_client_hit) {
        result.message = input.client_target ? "No block or entity under the crosshair" : "Minecraft did not report a crosshair target";

        return finish();
    }

    std::unordered_map<std::uint64_t, const WorldChunk*> chunks;
    chunks.reserve(input.source->chunks.size());

    for (const auto& chunk : input.source->chunks) {
        if (stop.stop_requested()) {
            result.cancelled = true;

            return finish();
        }

        chunks.emplace(chunk_key(chunk->x, chunk->z), chunk.get());
    }

    WorldBlockPosition cell;
    Point next;
    Point delta;
    std::array<std::int32_t, 3> step;

    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double base = std::floor(result.origin[axis]);
        cell[axis] = static_cast<std::int32_t>(base);
        step[axis] = result.direction[axis] < 0 ? -1 : 1;

        if (result.direction[axis] < 0 && result.origin[axis] == base) {
            --cell[axis];
        }

        if (std::abs(result.direction[axis]) < 1e-12) {
            next[axis] = std::numeric_limits<double>::infinity();
            delta[axis] = std::numeric_limits<double>::infinity();
        } else {
            delta[axis] = std::abs(1 / result.direction[axis]);
            next[axis] = ((step[axis] > 0 ? cell[axis] + 1.0 : cell[axis]) - result.origin[axis]) / result.direction[axis];
        }
    }

    const auto geometry = available_block_geometry(input.source->protocol, input.source->release);
    double distance = 0;
    std::optional<WorldRayHit> block_hit;
    const std::size_t maximum_cells = static_cast<std::size_t>(std::ceil(maximum_distance * 3)) + 4;

    while (distance <= maximum_distance && result.cells < maximum_cells) {
        if (stop.stop_requested()) {
            result.cancelled = true;

            return finish();
        }

        ++result.cells;
        const auto chunk_x = world_detail::chunk_coordinate(cell[0]);
        const auto chunk_z = world_detail::chunk_coordinate(cell[2]);
        const auto found = chunks.find(chunk_key(chunk_x, chunk_z));
        const auto* chunk = found == chunks.end() ? nullptr : found->second;
        bool known = chunk &&
            chunk->status == WorldChunkStatus::Decoded &&
            cell[1] >= chunk->min_y &&
            static_cast<std::int64_t>(cell[1]) < static_cast<std::int64_t>(chunk->min_y) + chunk->height;
        std::uint16_t state = 0;

        if (known) {
            const auto index = static_cast<std::size_t>(cell[1] - chunk->min_y) * 256 + static_cast<std::size_t>(cell[2] - chunk_z * 16) * 16 + cell[0] - chunk_x * 16;
            known = index < chunk->blocks.size();

            if (known) {
                state = chunk->blocks[index];
                known = state <= definition->chunks->maximum_state;
            }
        }

        if (!known) {
            if (!result.first_unknown) {
                result.first_unknown = distance;
            }
        } else if (!world_air(state, *definition->chunks)) {
            const auto hit = intersect_block_outline(geometry.get(), state, cell, result.origin, result.direction, maximum_distance);

            if (hit && (!block_hit || hit->distance < block_hit->distance)) {
                std::string provenance;

                if (hit->verified) {
                    provenance = "Vanilla " + geometry->version.release + " outline shape at the observed block state; empty targeting context. Visual and collision shapes are separate.";
                } else if (hit->fluid) {
                    provenance = "Observed fluid-level volume approximation; neighbor-dependent fluid surface interpolation unavailable.";
                } else {
                    provenance = "Full-voxel fallback: version-specific or context-dependent outline unavailable.";
                }

                block_hit = WorldRayHit{
                    hit->distance,
                    ray_point(result.origin, result.direction, hit->distance),
                    cell,
                    state,
                    chunk->loaded_sequence,
                    {},
                    std::move(provenance),
                    hit->verified
                };
            }
        }

        if (geometry) {
            for (int y = -1; y <= 1; ++y) {
                for (int z = -1; z <= 1; ++z) {
                    for (int x = -1; x <= 1; ++x) {
                        if (x == 0 && y == 0 && z == 0) {
                            continue;
                        }

                        const WorldBlockPosition position{cell[0] + x, cell[1] + y, cell[2] + z};
                        const auto cx = world_detail::chunk_coordinate(position[0]);
                        const auto cz = world_detail::chunk_coordinate(position[2]);
                        const auto entry = chunks.find(chunk_key(cx, cz));
                        const auto* neighbor = entry == chunks.end() ? nullptr : entry->second;

                        if (
                            !neighbor ||
                            neighbor->status != WorldChunkStatus::Decoded ||
                            position[1] < neighbor->min_y ||
                            static_cast<std::int64_t>(position[1]) >= static_cast<std::int64_t>(neighbor->min_y) + neighbor->height
                        ) {
                            continue;
                        }

                        const auto index = static_cast<std::size_t>(position[1] - neighbor->min_y) * 256 + (position[2] - cz * 16) * 16 + position[0] - cx * 16;

                        if (index >= neighbor->blocks.size()) {
                            continue;
                        }

                        const auto adjacent_state = neighbor->blocks[index];

                        if (adjacent_state >= geometry->states.size() || !geometry->states[adjacent_state].extended) {
                            continue;
                        }

                        const auto hit = intersect_block_outline(geometry.get(), adjacent_state, position, result.origin, result.direction, block_hit ? block_hit->distance : maximum_distance);

                        if (
                            hit &&
                            hit->verified &&
                            (!block_hit || hit->distance < block_hit->distance)
                        ) {
                            block_hit = WorldRayHit{
                                hit->distance,
                                ray_point(result.origin, result.direction, hit->distance),
                                position,
                                adjacent_state,
                                neighbor->loaded_sequence,
                                {},
                                "Vanilla " + geometry->version.release + " outline with position offset or extended bounds; empty targeting context.",
                                true
                            };
                        }
                    }
                }
            }
        }

        const double boundary = std::min({next[0], next[1], next[2]});

        if (block_hit && block_hit->distance <= boundary + 1e-10) {
            break;
        }

        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (next[axis] <= boundary + 1e-10) {
                cell[axis] += step[axis];
                next[axis] += delta[axis];
            }
        }

        distance = boundary;
    }

    std::optional<WorldRayHit> entity_hit;
    bool ambiguous = false;
    const double entity_limit = block_hit ? block_hit->distance : maximum_distance;
    const auto& release = input.observed.reference_release.empty() ? input.source->release : input.observed.reference_release;
    const bool compatible_release = !release.empty() && (input.source->release.empty() || release == input.source->release);
    const bool verified_bounds = compatible_release && (available_local_geometry(input.source->protocol, release) || local_entity_reference(input.source->protocol, release));

    for (const auto& entity : input.observed.entities) {
        if (input.client_camera && !input.entities_only) {
            break;
        }

        if (stop.stop_requested()) {
            result.cancelled = true;

            return finish();
        }

        if (entity.world != input.observed.world || !entity.position || !valid_position(*entity.position)) {
            ++result.entities_unavailable;
            continue;
        }

        if (
            !verified_bounds ||
            !entity.geometry_supported ||
            !entity.dimensions ||
            !entity.lifetime
        ) {
            ++result.entities_unavailable;
            continue;
        }

        const auto [width, height] = *entity.dimensions;

        if (
            !std::isfinite(width) ||
            !std::isfinite(height) ||
            width <= 0 ||
            height <= 0 ||
            width > 512 ||
            height > 512
        ) {
            ++result.entities_unavailable;
            continue;
        }

        const auto feet = position(*entity.position);
        const Point minimum{feet[0] - width / 2, feet[1], feet[2] - width / 2};
        const Point maximum{feet[0] + width / 2, feet[1] + height, feet[2] + width / 2};
        ++result.entities_tested;

        const auto intersection = box_intersection(result.origin, result.direction, minimum, maximum, entity_limit);

        if (!intersection || (block_hit && *intersection >= block_hit->distance - 1e-6)) {
            continue;
        }

        if (entity_hit && std::abs(*intersection - entity_hit->distance) < (input.client_camera ? 1e-6 : 0.1)) {
            ambiguous = true;
        } else if (!entity_hit || *intersection < entity_hit->distance) {
            ambiguous = false;
        }

        if (!entity_hit || *intersection < entity_hit->distance) {
            entity_hit = WorldRayHit{
                *intersection,
                ray_point(result.origin, result.direction, *intersection),
                {},
                {},
                0,
                entity,
                entity.geometry.empty() ? "Reference dimensions; last observed position" : entity.geometry,
                true
            };
        }
    }

    if (entity_hit) {
        result.intersections.push_back(*entity_hit);
    }

    if (block_hit) {
        result.intersections.push_back(*block_hit);
    }

    if (result.intersections.empty()) {
        if (result.first_unknown) {
            result.message = "No reliable target: the ray crosses unavailable terrain";
        } else if (result.entities_unavailable && input.entities_only) {
            result.message = "Entity target unavailable: matching entity bounds are unavailable";
        } else {
            result.message = "No intersection within the configured distance";
        }
    } else if (result.first_unknown && *result.first_unknown <= result.intersections.front().distance) {
        result.message = "Candidate beyond unavailable terrain: a nearer obstruction cannot be excluded; selection withheld";
    } else if (
        input.client_camera &&
        block_hit &&
        !block_hit->shape_verified &&
        (!entity_hit || block_hit->distance <= entity_hit->distance)
    ) {
        result.message = "No reliable block target: matching outline geometry is unavailable or context-dependent";
    } else if (input.entities_only && !entity_hit) {
        result.message = "Entity target unavailable: no supported observed hitbox before terrain occlusion";
    } else if (entity_hit && ambiguous) {
        result.message = input.client_camera ? "Entity target unavailable: overlapping hitboxes meet the ray at the same distance" : "Ambiguous approximate entity target: multiple entity bounds meet the ray at nearly the same distance";
    } else {
        result.selectable = true;

        if (input.client_camera && entity_hit) {
            result.message = "Entity selected using Minecraft mouse input and camera. Observed dimensions and last received position.";
        } else if (input.client_camera) {
            result.message = "Block selected using Minecraft mouse input and camera. Observed outline geometry.";
        } else if (entity_hit) {
            result.message = "Looked-at entity candidate with approximate box and eye origin";
        } else {
            result.message = "Looked-at block candidate with full voxel geometry and approximate eye origin";
        }
    }

    if (result.entities_unavailable) {
        result.message += "; " + std::to_string(result.entities_unavailable) + " entities lack supported geometry/position";
    }

    return finish();
}

bool same_client_target_terrain(const WorldTargetResult& result, const WorldSnapshot& current) {
    if (!result.client_confirmed || !result.source || !same_world_source(*result.source, current) || result.intersections.size() != 1) {
        return false;
    }

    const auto& hit = result.intersections.front();

    if (!hit.block) {
        return hit.entity.has_value();
    }

    if (!hit.state) {
        return true;
    }

    const auto& position = *hit.block;
    const auto* chunk = current.chunk(world_detail::chunk_coordinate(position[0]), world_detail::chunk_coordinate(position[2]));

    return chunk && chunk->loaded_sequence == hit.chunk_lifetime && current.block(position[0], position[1], position[2]) == hit.state;
}

std::string world_target_unavailable(const WorldTargetResult& result, const WorldTargetInput& current, std::chrono::steady_clock::time_point now) {
    if (now == std::chrono::steady_clock::time_point{}) {
        now = std::chrono::steady_clock::now();
    }

    const auto issue = viewpoint_issue(current, now);

    if (!issue.empty()) {
        return issue;
    }

    const bool direct_hit = current.require_client_hit && result.client_confirmed;

    if (
        !result.source ||
        !current.source ||
        result.reference_release != current.observed.reference_release ||
        !same_world_source(*result.source, *current.source) ||
        ((!result.client_camera || direct_hit) && (
            !result.player ||
            !current.observed.player ||
            result.player->id != current.observed.player->id ||
            result.player->lifetime != current.observed.player->lifetime ||
            result.player->world != current.observed.player->world ||
            (direct_hit && !current.observed.player->reliable_lifetime)
        ))
    ) {
        return "Target calculation belongs to an earlier connection, world or player lifetime";
    }

    if (direct_hit) {
        if (!same_client_target_terrain(result, *current.source)) {
            return "The selected block changed or its chunk was unloaded";
        }
    } else if (!same_world_blocks(*result.source, *current.source)) {
        return "Observed terrain changed during targeting; select looked-at target again";
    }

    if (!result.client_camera && (
        result.orientation.position.sequence != current.observed.orientation.position.sequence ||
        result.orientation.angles.sequence != current.observed.orientation.angles.sequence ||
        result.player->pose != current.observed.player->pose ||
        result.player->dimensions != current.observed.player->dimensions ||
        result.player->scale != current.observed.player->scale ||
        result.orientation.crouch_intent != current.observed.orientation.crouch_intent ||
        result.orientation.pose_intent_changed != current.observed.orientation.pose_intent_changed
    )) {
        return "Player position, orientation or pose changed during targeting; try again";
    }

    if (!result.intersections.empty() && result.intersections.front().entity) {
        const auto& target = *result.intersections.front().entity;
        const auto found = std::find_if(current.observed.entities.begin(), current.observed.entities.end(), [&](const auto& entity) {
            return entity.id == target.id &&
                entity.lifetime == target.lifetime &&
                entity.world == target.world;
        });

        if (
            found == current.observed.entities.end() ||
            !found->position ||
            !target.position ||
            (!direct_hit && (
                found->position->sequence != target.position->sequence ||
                found->pose != target.pose ||
                found->dimensions != target.dimensions ||
                found->geometry != target.geometry ||
                found->scale != target.scale ||
                found->geometry_supported != target.geometry_supported
            )) ||
            found->reliable_lifetime != target.reliable_lifetime
        ) {
            return "Entity target moved, despawned or changed lifetime during targeting; try again";
        }
    }

    return {};
}

}
