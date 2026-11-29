// SPDX-License-Identifier: MPL-2.0

#include "EntityReferenceTestSupport.hpp"
#include "WorldTargetTestSupport.hpp"
#include "WorldRayTestSupport.hpp"
#include "protocol/BlockGeometry.hpp"
#include "protocol/BlockState.hpp"

#include <cstdio>
#include <cstdlib>

namespace {

using m1tmc::target_observed_world;
using m1tmc::WorldBlockPosition;
using m1tmc::test::require;
using m1tmc::test::pick::Service;
using m1tmc::test::target::air_world;
using m1tmc::test::target::block;
using m1tmc::test::target::input;
using m1tmc::test::target::movement;
using m1tmc::test::target::pose;
using m1tmc::test::target::ray;

void check_client_confirmed_legacy_targets() {
    for (const int protocol : {4, 5, 47, 340, 393, 401, 404, 498, 754, 756, 765, 766, 773, 777}) {
        auto source = air_world(0, 0);
        source->protocol = protocol;
        const auto* definition = m1tmc::get_protocol_definition(protocol);
        source->release = definition->minecraft_releases.back();
        source->world_name = definition->chunks->numeric_dimension ? "Dimension 0" : "minecraft:overworld";
        source->dimension = {source->world_name, 0, 256, true, true};
        auto target = ray(source);
        target.observed.player->reliable_lifetime = true;
        target.client_camera = m1tmc::ClientCamera{{0.5, 70.25, 0.5}, {1, 0, 0}};
        m1tmc::ClientTarget evidence;
        evidence.world_sequence = source->dimension_sequence;
        evidence.player_id = target.observed.player->id;
        evidence.kind = m1tmc::ClientTargetKind::Block;
        evidence.block = {5, 70, 0};
        evidence.point = {5, 70.25, 0.5};
        target.client_target = evidence;
        const auto block = target_observed_world(target);

        require(
            block.selectable &&
            block.client_confirmed &&
            block.intersections.front().block == evidence.block &&
            !block.intersections.front().shape_verified &&
            !block.intersections.front().state,
            "Exact client-confirmed block coordinates must remain selectable without detailed geometry: " + block.message
        );

        auto binding = m1tmc::WorldPickBinding{};
        binding.request = 1;
        binding.session = source->session;
        binding.protocol = protocol;
        binding.protocol_generation = source->protocol_generation;
        binding.dimension = source->world_name;
        binding.world_sequence = source->dimension_sequence;
        binding.region = true;
        binding.persistent_input = true;
        m1tmc::WorldActivity activity;

        require(activity.arm_pick(binding).has_value(), "The existing selection owner must accept the legacy world.");

        activity.set_client_input(1, true, false);

        for (std::uint64_t sequence = 1; sequence <= 4; ++sequence) {
            require(activity.capture_client_target(1, sequence, block), "Client-confirmed corners must use the existing persistent latch.");
        }

        const auto paired = activity.pick_snapshot();

        require(
            paired.completed_regions.size() == 2 &&
            !paired.corners[0] &&
            paired.phase == m1tmc::WorldPickPhase::Waiting,
            "Four client-confirmed corners must produce repeated Region pairs without rearming."
        );

        m1tmc::TargetEntity entity;
        entity.id = 43;
        entity.lifetime = 91;
        entity.world = target.observed.world;
        entity.reliable_lifetime = true;
        m1tmc::EntityPosition position;
        position.x = 5;
        position.y = 70;
        entity.position = position;
        target.observed.entities = {entity};
        target.entities_only = true;
        target.client_target->kind = m1tmc::ClientTargetKind::Entity;
        target.client_target->entity_id = 43;
        target.client_target->entity_lifetime = 91;
        const auto picked = target_observed_world(target);

        require(
            picked.selectable &&
            picked.client_confirmed &&
            picked.intersections.front().entity->lifetime == 91 &&
            !picked.intersections.front().entity->geometry_supported,
            "Client-confirmed numeric entity identity must not depend on detailed geometry or an invented UUID."
        );

        target.observed.entities.front().lifetime = 92;

        require(!target_observed_world(target).selectable, "A reused entity ID must reject the old acknowledged lifetime.");

        target.observed.entities.front().lifetime = 91;
        target.observed.entities.front().reliable_lifetime = false;

        require(!target_observed_world(target).selectable, "Observation loss must not authorize an unreliable entity lifetime.");

        target.observed.entities.front().reliable_lifetime = true;
        ++target.client_target->world_sequence;

        require(!target_observed_world(target).selectable, "A stale world acknowledgement must never update the current selection.");

        --target.client_target->world_sequence;
        target.observed.entities.clear();

        require(!target_observed_world(target).selectable, "An unobserved client entity ID must not fabricate an entity target or lifetime.");

        target.client_target->kind = m1tmc::ClientTargetKind::Block;
        target.client_target->entity_lifetime = 0;
        target.client_target->dimension = -1;

        require(!target_observed_world(target).selectable, "A different vanilla dimension must not reuse the acknowledged world ownership.");
    }
}

void check_actual_client_camera() {
    auto source = air_world(0, 20);
    source->release = "1.21.8";
    block(*source, {301, 1, 0});
    auto input = ray(source);
    input.client_camera = m1tmc::ClientCamera{{0.5, 1.62, 0.5}, {1, 0, 0}};
    input.observed.player.reset();
    input.observed.orientation = {};
    const auto geometry = m1tmc::load_local_block_geometry(source->protocol, source->release);
    auto result = target_observed_world(input);

    require(
        result.client_camera &&
        result.origin == input.client_camera->origin &&
        result.intersections.front().block == WorldBlockPosition{301, 1, 0},
        "A captured rendered camera must target beyond gameplay reach without substituting a stale packet viewpoint."
    );
    require(result.selectable == result.intersections.front().shape_verified, "Captured clicks must distinguish matching verified shapes from unavailable outline geometry.");

    if (geometry) {
        require(result.selectable, "A matching local geometry dataset must enable a 300-block client-camera selection.");

        const auto mapping = m1tmc::builtin_block_states();
        const auto* states = mapping->states(source->protocol, source->release);
        const auto upper = std::find_if(states->begin(), states->end(), [](const auto& value) {
            return value.name == "minecraft:oak_slab" &&
                value.properties.at("type") == "top" &&
                value.properties.at("waterlogged") == "false";
        });

        require(upper != states->end(), "The client-camera shape fixture requires the matching release's slab state.");

        block(*source, {5, 1, 0}, static_cast<std::uint16_t>(upper - states->begin()));
        input.client_camera->origin[1] = 1.25;
        const auto gap = target_observed_world(input);

        require(gap.selectable && gap.intersections.front().block == WorldBlockPosition{301, 1, 0}, "An actual camera ray through a slab's empty half must reach the distant observed block.");

        input.client_camera->origin[1] = 1.75;
        const auto solid = target_observed_world(input);

        require(solid.selectable && solid.intersections.front().block == WorldBlockPosition{5, 1, 0}, "The same captured camera above the slab boundary must select its verified outline.");
    } else {
        require(!result.selectable && result.message.find("geometry") != std::string::npos, "Missing release-specific geometry must withhold actual-camera selection explicitly.");

        std::puts("Matching local client-camera shape checks skipped: optional 1.21.8 geometry is unavailable.");
    }

    input.client_camera->direction = {0, 0, 0};

    require(!target_observed_world(input).selectable, "Invalid captured camera vectors must never fabricate a target.");

    input.client_camera->direction = {1, 0, 0};
    input.observed.session = "stale-client";

    require(!target_observed_world(input).selectable, "The actual camera must still belong to the active observed-world session.");
}

void check_partial_shapes() {
    const auto mapping = m1tmc::builtin_block_states();
    const auto* states = mapping->states(772);
    const auto upper = std::find_if(states->begin(), states->end(), [](const auto& value) {
        return value.name == "minecraft:oak_slab" &&
            value.properties.at("type") == "top" &&
            value.properties.at("waterlogged") == "false";
    });

    require(upper != states->end(), "Slab fixtures need a verified vanilla state.");

    auto source = air_world(0, 2);
    block(*source, {5, 1, 0}, static_cast<std::uint16_t>(upper - states->begin()));
    block(*source, {9, 1, 0});
    const auto through = target_observed_world(ray(source, {0.5, -0.37, 0.5}), 32);

    if (!m1tmc::load_local_block_geometry(772, {})) {
        require(
            through.selectable &&
            through.intersections.front().block == WorldBlockPosition{5, 1, 0} &&
            through.intersections.front().geometry.find("fallback") != std::string::npos,
            "Without local geometry, slab targeting must use an explicitly approximate full-voxel fallback."
        );

        return;
    }

    require(through.selectable && through.intersections.front().block == WorldBlockPosition{9, 1, 0}, "A horizontal ray must pass through a slab's empty half and reach the observed block behind it.");

    const auto slab = target_observed_world(ray(source, {0.5, 0.13, 0.5}), 32);

    require(slab.selectable && slab.intersections.front().block == WorldBlockPosition{5, 1, 0}, "The same ray above the half boundary must hit the slab.");

    const auto grass = std::find_if(states->begin(), states->end(), [](const auto& value) {
        return value.name == "minecraft:short_grass";
    });

    require(grass != states->end(), "Offset fixtures need a verified plant state.");

    auto plants = air_world(-1, 1);
    block(*plants, {0, 1, 0}, static_cast<std::uint16_t>(grass - states->begin()));
    const auto offset = target_observed_world(ray(plants, {-0.05, -0.37, 0.8}, 180), 32);

    require(!offset.selectable && offset.intersections.empty(), "Grass model offsets must not be applied to its fixed vanilla targeting shape.");

    const auto bamboo = std::find_if(states->begin(), states->end(), [](const auto& value) {
        return value.name == "minecraft:bamboo" && value.properties.at("leaves") == "large";
    });

    require(bamboo != states->end(), "Extended targeting needs a verified large-leaf bamboo state.");

    block(*plants, {0, 1, 0}, static_cast<std::uint16_t>(bamboo - states->begin()));
    const auto extended = target_observed_world(ray(plants, {-0.05, -0.37, 0.8}, 180), 32);

    require(extended.selectable && extended.intersections.front().block == WorldBlockPosition{0, 1, 0}, "An offset bamboo outline extending beyond its voxel must remain targetable from the neighboring observed cell.");
}

void check_direction() {
    for (const auto& [angles, expected] : std::vector<std::pair<std::array<double, 2>, std::array<double, 3>>>{
        {{0, 0}, {0, 0, 1}},
        {{90, 0}, {-1, 0, 0}},
        {{-90, 0}, {1, 0, 0}},
        {{180, 0}, {0, 0, -1}},
        {{0, -90}, {0, 1, 0}},
        {{0, 90}, {0, -1, 0}}
    }) {
        const auto actual = m1tmc::player_look_direction(angles[0], angles[1]);

        for (int axis = 0; axis < 3; ++axis) {
            require(std::abs(actual[axis] - expected[axis]) < 1e-10, "Minecraft yaw/pitch must map to the correct signed viewing direction.");
        }
    }
}

void check_voxels() {
    for (const int distance : {151, 301, 1000, 8000}) {
        auto source = air_world(0, distance / 16);
        block(*source, {distance, 1, 0});
        const auto result = target_observed_world(ray(source), std::min(8192, distance + 16));

        if (!result.selectable || result.intersections.empty()) {
            std::fprintf(stderr, "Distance %d: %s; cells %zu; origin %g,%g,%g\n", distance, result.message.c_str(), result.cells, result.origin[0], result.origin[1], result.origin[2]);
        }

        require(result.selectable && !result.intersections.empty(), "A ray through received terrain must produce a selectable distant intersection.");

        const auto& hit = result.intersections.front();

        require(hit.block == WorldBlockPosition{distance, 1, 0}, "DDA must preserve the exact distant block coordinates across chunk boundaries.");
        require(std::abs(hit.distance - (distance - 0.5)) < 1e-9, "DDA distance must be measured from the observed eye origin to the block surface.");
        require(!result.first_unknown, "A fully received ray must not report missing terrain.");
        require(result.cells <= static_cast<std::size_t>(distance + 2), "Axial ray work must scale with crossed voxels, not world volume.");
    }

    auto negative = air_world(-20, -1, -1);
    block(*negative, {-302, 1, -1});
    const auto result = target_observed_world(ray(negative, {-0.5, 0, -0.5}, 90));

    require(result.selectable && result.intersections.front().block == WorldBlockPosition{-302, 1, -1}, "Negative coordinates and chunk boundaries must use floor division.");

    block(*negative, {-17, 1, -1});

    require(target_observed_world(ray(negative, {-0.5, 0, -0.5}, 90)).intersections.front().block == WorldBlockPosition{-17, 1, -1}, "The nearest non-air voxel must stop the ray.");

    auto large = air_world(1874990, 1875000, -1874990);
    block(*large, {29999900, 1, -29999840});

    require(target_observed_world(ray(large, {29999850.5, 0, -29999839.5})).selectable, "Large world coordinates must retain double-precision voxel positions.");

    auto vertical = air_world(0, 0);
    block(*vertical, {0, 8, 0});
    block(*vertical, {0, -8, 0});

    require(target_observed_world(ray(vertical, {0.5, 0, 0.5}, 0, -90)).intersections.front().block == WorldBlockPosition{0, 8, 0}, "Upward rays must cross vertical voxels.");
    require(target_observed_world(ray(vertical, {0.5, 0, 0.5}, 0, 90)).intersections.front().block == WorldBlockPosition{0, -8, 0}, "Downward rays must cross vertical voxels.");
    require(target_observed_world(ray(vertical, {0, 0, 0}, 90, -90)).intersections.front().block == WorldBlockPosition{0, 8, 0}, "Floating-point residues at cardinal angles must not shift a vertical ray into the neighboring negative voxel.");
}

void check_coverage_and_entities(const std::filesystem::path& directory) {
    auto source = air_world(0, 20);
    block(*source, {301, 1, 0});
    {
        auto chunks = source->chunks.values();
        chunks.erase(chunks.begin() + 8);
        source->chunks = std::move(chunks);
    }

    const auto incomplete = target_observed_world(ray(source), 512);

    require(
        !incomplete.selectable &&
        incomplete.first_unknown &&
        !incomplete.intersections.empty() &&
        incomplete.intersections.front().block == WorldBlockPosition{301, 1, 0},
        "Missing chunks must remain uncertainty even when a farther known candidate exists."
    );

    auto known_air = target_observed_world(ray(air_world(0, 2)), 31);

    require(
        !known_air.selectable &&
        !known_air.first_unknown &&
        known_air.intersections.empty(),
        "Known air must be distinguished from missing terrain."
    );

    auto input = ray(air_world(0, 3));
    auto terrain = std::const_pointer_cast<m1tmc::WorldSnapshot>(input.source);
    block(*terrain, {20, 1, 0});
    auto player = *input.observed.player;
    player.id = 43;
    player.lifetime = 2;
    player.position->x = 10;
    input.observed.entities = {player};
    const auto cold = target_observed_world(input, 32);

    require(
        cold.selectable &&
        cold.intersections.size() == 1 &&
        cold.intersections.front().block == WorldBlockPosition{20, 1, 0} &&
        cold.entities_unavailable == 1,
        "Observed terrain must remain targetable while entity bounds are unavailable."
    );

    require(m1tmc::test::publish_entity_reference_fixture(directory, {772, "1.21.8"}).has_value(), "Publish synthetic exact-release entity bounds.");

    terrain->release = "1.21.8";
    input.observed.reference_release = terrain->release;
    player.dimensions = m1tmc::get_entity_type_dimensions(772, "player", terrain->release);
    player.geometry = "Verified reference dimensions for this fixture";
    player.geometry_supported = true;
    input.observed.entities = {player};
    const auto front = target_observed_world(input, 32);

    require(
        front.selectable &&
        front.intersections.size() == 2 &&
        front.intersections.front().entity->lifetime == 2 &&
        front.intersections.front().geometry == player.geometry,
        "Published bounds must enable targeting for the retained entity lifetime."
    );

    player.position->x = 30;
    input.observed.entities = {player};

    require(target_observed_world(input, 32).intersections.front().block.has_value(), "Entities behind known non-air terrain must not be selected.");

    player.position->x = 10;
    input.observed.entities = {player};
    terrain->release = "1.21.7";
    const auto mismatch = target_observed_world(input, 32);

    require(mismatch.intersections.front().block.has_value() && mismatch.entities_unavailable == 1, "A different release sharing the protocol must reject incompatible entity bounds.");

    terrain->release = "1.21.8";
    input.observed.entities.front().geometry_supported = false;

    require(target_observed_world(input, 32).intersections.front().block.has_value(), "Incomplete observation evidence must withhold entity targeting even with matching reference dimensions.");

    input.observed.entities = {player};
    auto duplicate = player;
    duplicate.id = 44;
    duplicate.lifetime = 3;
    input.observed.entities.push_back(duplicate);

    require(!target_observed_world(input, 32).selectable, "Ambiguous nearby verified entity bounds must withhold selection.");

    input.observed.entities = {player};
    const auto selected = target_observed_world(input, 32);
    input.observed.entities[0].lifetime = 4;

    require(!m1tmc::world_target_unavailable(selected, input).empty(), "Entity ID reuse must invalidate a pending result.");
}

void check_native(int protocol) {
    Service service;
    service.prepare(protocol);

    require(!target_observed_world(input(service)).selectable, "No client viewpoint must produce an explicit unavailable result.");

    const auto expected = m1tmc::test::target::look_down(service);
    const auto observed = input(service);
    const auto result = target_observed_world(observed);

    require(
        result.selectable &&
        result.intersections.front().block == expected &&
        result.source->session == service.session->snapshot(2).identity &&
        result.orientation.angles.packet_name == "position_look" &&
        result.orientation.angles.packet_id == m1tmc::test::play_packet_identifier(protocol, m1tmc::PacketDirection::ClientToServer, "position_look"),
        "Actual framed packet decoding must retain the viewpoint provenance and select a block from the native terrain tracker."
    );
    require(result.eye_evidence.find("unobserved") != std::string::npos, "An unknown player pose must explicitly approximate the eye origin.");

    const int id = observed.observed.player->id;

    service.send(pose(protocol, id, 5));

    const auto crouch = target_observed_world(input(service));

    require(crouch.eye_height == 1.27 && crouch.eye_evidence.find("Observed crouching") != std::string::npos, "Typed pose metadata must change the estimated crouching eye origin.");

    service.send(pose(protocol, id, 3));

    require(target_observed_world(input(service)).eye_height == 0.4, "Observed swimming pose must not use standing eye height.");

    service.send(m1tmc::test::target::client(protocol, "player_input", {std::byte{32}}));

    const auto intent = target_observed_world(input(service));

    require(intent.eye_height == 1.27 && intent.eye_evidence.find("unconfirmed") != std::string::npos, "Client crouch input must be labelled as intent rather than silently retaining a conflicting swimming pose.");

    service.send(pose(protocol, id, 0));
    service.send(m1tmc::test::target::client(protocol, "player_input", {std::byte{0}}));
    std::vector<std::byte> action;
    m1tmc::test::world::integer(action, id);
    m1tmc::test::world::integer(action, 0);
    m1tmc::test::world::integer(action, 0);

    service.send(m1tmc::test::target::client(protocol, "entity_action", action));

    require(input(service).observed.orientation.crouch_intent == (protocol <= 770), "Entity action mappings must distinguish legacy sneak intent from modern stop-sleeping action zero.");

    service.send(pose(protocol, id, 0));
    std::vector<std::byte> camera;
    m1tmc::test::world::integer(camera, id + 1);

    service.send(m1tmc::test::world::event(protocol, "camera", 0, camera));

    require(!target_observed_world(input(service)).selectable, "An observed alternate camera must not use the local-player eye origin.");

    camera.clear();
    m1tmc::test::world::integer(camera, id);

    service.send(m1tmc::test::world::event(protocol, "camera", 0, camera));
    std::vector<std::byte> passengers;
    m1tmc::test::world::integer(passengers, 90);
    m1tmc::test::world::integer(passengers, 1);
    m1tmc::test::world::integer(passengers, id);

    service.send(m1tmc::test::world::event(protocol, "set_passengers", 0, passengers));

    require(!target_observed_world(input(service)).selectable, "Mounted eye offsets must remain unavailable without reliable vehicle geometry.");

    passengers.clear();
    m1tmc::test::world::integer(passengers, 90);
    m1tmc::test::world::integer(passengers, 0);

    service.send(m1tmc::test::world::event(protocol, "set_passengers", 0, passengers));

    for (int angle = 0; angle < 100; ++angle) {
        service.send(movement(protocol, "look", {}, static_cast<float>(angle), -20));
    }

    service.send(movement(protocol, "look", {}, 90, -20));

    const auto rotated = input(service);

    require(
        rotated.observed.orientation.yaw == 90 &&
        rotated.observed.orientation.pitch == -20 &&
        !m1tmc::world_target_unavailable(result, rotated).empty(),
        "Look-only rotation must update typed angles and invalidate a pending older ray."
    );

    service.send(movement(protocol, "flying"));

    require(input(service).observed.orientation.yaw == 90, "Movement heartbeat must preserve unchanged known orientation.");

    const auto stale = target_observed_world(input(service), 1024, {}, std::chrono::steady_clock::now() + std::chrono::seconds(6));

    require(!stale.selectable && stale.message.find("stale") != std::string::npos, "Stale movement continuity must withhold targeting.");

    service.send(m1tmc::test::target::correction(protocol, 24));

    auto correction = input(service);

    require(
        correction.observed.orientation.yaw == 120 &&
        correction.observed.orientation.pitch == -5 &&
        !target_observed_world(correction).selectable,
        "Server correction must apply relative angle flags and require fresh confirmed client evidence."
    );

    service.send(movement(protocol, "position_look"));

    require(!target_observed_world(input(service)).selectable, "A pre-confirmation client packet must not clear the correction barrier.");

    service.send(m1tmc::test::target::teleport_confirmation(protocol));
    m1tmc::test::target::look_down(service);

    require(target_observed_world(input(service)).selectable, "Confirmed teleport followed by fresh position/look must restore targeting.");

    auto malformed = movement(protocol, "look");
    malformed.original.payload.pop_back();

    service.send(malformed);

    require(!target_observed_world(input(service)).selectable, "Malformed look packets must invalidate viewpoint continuity.");

    m1tmc::test::target::look_down(service);
    service.change_dimension("minecraft:the_nether");

    require(!target_observed_world(input(service)).selectable, "Dimension transitions must discard the old player viewpoint.");

    service.finish();
}

void check_native_distance(int protocol) {
    require(m1tmc::builtin_block_states() != nullptr, "Block-change fixtures must prepare the shared catalog before testing asynchronous observation delivery.");

    Service service;
    service.prepare(protocol);
    m1tmc::test::target::load_corridor(service);

    service.send(movement(protocol, "position_look", {-47.5, 130, 80.5}, -90, 0));

    for (const int x : {103, 253}) {
        const WorldBlockPosition point{x, 131, 80};
        m1tmc::test::target::change_block(service, point, 1);
        const auto result = target_observed_world(input(service));

        require(
            result.selectable &&
            result.intersections.front().block == point &&
            result.intersections.front().distance > 150,
            "Native framed chunk and block-update decoding must support targets beyond 150 and 300 blocks, independently of renderer visibility."
        );

        m1tmc::test::target::change_block(service, point, 0);
    }
}

void check_reconnect() {
    Service first;
    first.prepare(772);
    m1tmc::test::target::look_down(first);
    const auto result = target_observed_world(input(first));
    Service second;
    second.prepare(772);
    m1tmc::test::target::look_down(second);

    require(result.player->id == input(second).observed.player->id && !m1tmc::world_target_unavailable(result, input(second)).empty(), "A reconnect reusing numeric player and protocol identifiers must not accept the old connection's calculation.");

    auto replacement = input(first);
    ++replacement.observed.protocol_generation;

    require(!target_observed_world(replacement).selectable, "Mixed protocol generations must reject a viewpoint/terrain pairing.");

    replacement = input(first);
    replacement.observed.protocol = -1;
    const auto unsupported = target_observed_world(replacement);

    require(!unsupported.selectable && unsupported.message.find("viewpoint decoding is unavailable") != std::string::npos, "Unverified viewpoint layouts must report that viewpoint decoding is unavailable.");
}

void check_performance() {
    auto source = air_world(0, 511);
    auto chunks = source->chunks.values();

    for (int z = 1; z <= 7; ++z) {
        auto extra = air_world(0, 511, z);
        chunks.insert(chunks.end(), extra->chunks.begin(), extra->chunks.end());
    }

    source->chunks = std::move(chunks);
    block(*source, {8000, 1, 0});
    source->release = "1.21.8";
    auto input = ray(source);
    input.observed.reference_release = source->release;
    const auto bounds = m1tmc::get_entity_type_dimensions(772, "player", source->release);

    require(bounds.has_value(), "Performance fixture must have synthetic reference bounds.");

    for (int id = 0; id < 4095; ++id) {
        auto entity = *input.observed.player;
        entity.id = 100 + id;
        entity.lifetime = 100 + id;
        entity.position->x = id;
        entity.position->z = 50;
        entity.dimensions = bounds;
        entity.geometry_supported = true;
        input.observed.entities.push_back(std::move(entity));
    }

    std::uint64_t maximum = 0;

    for (int run = 0; run < 10; ++run) {
        const auto result = target_observed_world(input, 8192);

        require(
            result.selectable &&
            result.cells < 8194 &&
            result.entities_tested == 4095,
            "Large retained worlds must use a bounded ray and one on-demand bounded entity pass."
        );

        maximum = std::max(maximum, result.microseconds);
    }

    std::printf("Ray performance: 4096 chunks, 4095 entities, 8000-block ray; maximum %llu us (10 Debug runs)\n", static_cast<unsigned long long>(maximum));
    std::stop_source cancelled;
    cancelled.request_stop();

    require(target_observed_world(input, 8192, cancelled.get_token()).cancelled, "Cancelled work must stop without delivering a selection.");
}

}

int main() {
    const auto temporary = m1tmc::test::temporary_directory("m1tmc-world-target-");
#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", temporary.string().c_str());
#else
    setenv("XDG_DATA_HOME", temporary.c_str(), 1);
#endif
    try {
        check_client_confirmed_legacy_targets();
        check_actual_client_camera();
        check_partial_shapes();
        check_direction();
        check_voxels();
        check_coverage_and_entities(temporary);

        for (const int protocol : {769, 770, 771, 772}) {
            check_native(protocol);
        }

        check_native_distance(769);
        check_native_distance(772);
        check_reconnect();
        check_performance();

        std::filesystem::remove_all(temporary);

        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove_all(temporary);
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
