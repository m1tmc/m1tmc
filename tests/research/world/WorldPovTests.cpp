// SPDX-License-Identifier: MPL-2.0

#include "WorldPovTestSupport.hpp"

#include <cmath>
#include <cstdio>

namespace {

using m1tmc::observed_entity_viewpoint;
using m1tmc::observed_player_viewpoint;
using m1tmc::test::require;
using m1tmc::test::pick::Service;
using m1tmc::test::pov::entity;

void check_legacy_mounts(int protocol) {
    Service service;
    service.prepare(protocol);

    service.send(m1tmc::test::target::movement(protocol, "position_look"));

    auto source = m1tmc::test::target::input(service);
    const auto id = source.observed.player->id;
    const auto attach = [&](int vehicle, bool leash) {
        std::vector<std::byte> bytes;
        m1tmc::test::world::fixed(bytes, id, 4);
        m1tmc::test::world::fixed(bytes, static_cast<std::uint32_t>(vehicle), 4);
        bytes.push_back(leash ? std::byte{1} : std::byte{0});

        service.send(m1tmc::test::world::event(protocol, "attach_entity", 0, bytes));
    };
    attach(99, false);
    source = m1tmc::test::target::input(service);

    require(
        source.observed.orientation.vehicle == 99 &&
        !observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available,
        "Legacy vehicle attachments must withhold an unverified mounted eye origin."
    );

    attach(-1, true);

    require(m1tmc::test::target::input(service).observed.orientation.vehicle == 99, "A leash detachment must not detach the local player's vehicle.");

    auto steering = m1tmc::test::target::movement(protocol, "position_look", {0.125, -999, -0.25});

    if (protocol <= 5) {
        std::vector<std::byte> sentinel;
        m1tmc::test::world::fixed(sentinel, std::bit_cast<std::uint64_t>(-999.0), 8);
        std::copy(sentinel.begin(), sentinel.end(), steering.original.payload.begin() + 16);
    }

    service.send(steering);

    const auto player = service.session->entity_snapshot().local_player;

    require(
        player &&
        player->position->x == -47.5 &&
        player->position->y == 70 &&
        !player->position_issue.empty(),
        "Mounted steering sentinels must not replace a valid retained world position."
    );

    attach(-1, false);

    service.send(m1tmc::test::target::movement(protocol, "position_look", {-47.5, 70, 80.5}, 10, 5));

    source = m1tmc::test::target::input(service);

    require(
        !source.observed.orientation.vehicle &&
        observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available,
        "Observed dismount and fresh movement may restore an unmounted viewpoint."
    );

    if (protocol <= 5) {
        for (int action : {1, 2}) {
            std::vector<std::byte> bytes;
            m1tmc::test::world::fixed(bytes, id, 4);
            bytes.push_back(static_cast<std::byte>(action));
            m1tmc::test::world::fixed(bytes, 0, 4);

            service.send(m1tmc::test::target::client(protocol, "entity_action", bytes));

            source = m1tmc::test::target::input(service);
            const auto frame = observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation);

            require(frame.available == (action == 2) && (action == 2 || frame.issue.find("crouching eye") != std::string::npos), "Unverified 1.7 crouching camera offsets must remain unavailable without borrowing 1.8 eye-height rules.");
        }
    }

    service.send(m1tmc::test::target::correction(protocol, protocol == 47 ? 24 : 0, 30, 15));

    source = m1tmc::test::target::input(service);
    const auto expected_y = protocol <= 5 ? 72.0 - static_cast<double>(1.62f) : 72.0;

    require(
        source.observed.player->position->y == expected_y &&
        !source.observed.orientation.pending_teleport &&
        source.observed.orientation.yaw == (protocol == 47 ? 40 : 30) &&
        source.observed.orientation.pitch == (protocol == 47 ? 20 : 15) &&
        !observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available,
        "Legacy correction heights and relative angles must not invent modern teleport acknowledgements."
    );

    service.send(m1tmc::test::target::movement(protocol, "position_look"));

    if (protocol == 47) {
        service.send(m1tmc::test::world::event(protocol, "camera", 0, {std::byte{43}}));

        source = m1tmc::test::target::input(service);

        require(!observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available, "The 1.8 alternate camera must not inherit local-player eye origin or angles.");
    }
}

void check_narrow_viewpoint(int protocol) {
    Service service;
    service.prepare(protocol);
    const auto before = std::chrono::steady_clock::now();

    service.send(m1tmc::test::target::movement(protocol, "position_look", {-47.5, 70, 80.5}, 90, -30));

    const auto player = service.session->entity_snapshot().local_player;

    require(player.has_value(), "A decoded local-player movement must retain its exact lifetime.");

    auto view = service.session->viewpoint_snapshot(player->id, player->generation);

    require(
        view.sample.available &&
        view.session == service.session->snapshot(2).identity &&
        view.protocol == protocol &&
        view.protocol_generation == 5,
        "A narrow viewpoint must retain the native connection and protocol identity without an entity listing."
    );
    require(
        view.world_sequence &&
        view.dimension == (protocol <= 578 ? "Dimension 0" : "minecraft:overworld") &&
        view.sample.lifetime == player->generation &&
        view.sample.origin[0] == -47.5 &&
        std::abs(view.sample.origin[1] - 71.62) < 1e-8 &&
        view.sample.origin[2] == 80.5 &&
        view.sample.yaw == 90 &&
        view.sample.pitch == -30,
        "The narrow view must use the same authoritative position, eye origin and angles as normal World inspection."
    );
    require(
        view.sample.received_at >= before &&
        view.sample.observed_at >= view.sample.received_at &&
        view.sample.observed_at <= std::chrono::steady_clock::now(),
        "Live viewpoint timing must preserve monotonic decoded-receive and tracked-field boundaries."
    );

    const auto sequence = view.sequence;

    for (int index = 0; index < 64; ++index) {
        service.send(m1tmc::test::target::movement(protocol, "look", {}, static_cast<float>(index), 0));
    }

    view = service.session->viewpoint_snapshot(player->id, player->generation);

    require(
        view.sample.available &&
        view.sequence > sequence &&
        view.sample.yaw == 63,
        "Rapid observations must expose the latest exact viewpoint without coalescing authoritative history."
    );
    require(!service.session->viewpoint_snapshot(player->id, player->generation + 1).sample.available, "A narrow query must never substitute a different lifetime for the requested entity.");

    m1tmc::ProxySessionTestAccess::context(*service.session, protocol, m1tmc::ProtocolState::Play, 6);

    require(!service.session->viewpoint_snapshot(player->id, player->generation).sample.available, "A protocol transition must reject old tracked state even before a replacement packet is decoded.");

    m1tmc::ProxySessionTestAccess::context(*service.session, protocol, m1tmc::ProtocolState::Play, 5);
    service.change_dimension("minecraft:the_nether");

    require(!service.session->viewpoint_snapshot(player->id, player->generation).sample.available, "A dimension boundary must invalidate the original local-player lifetime.");

    service.session->stop();

    require(!service.session->viewpoint_snapshot(player->id, player->generation).sample.available, "Closing the native session must make its narrow viewpoint unavailable.");
}

void check_local(int protocol) {
    Service service;
    service.prepare(protocol);

    for (const auto yaw : {-180.0f, -90.0f, 0.0f, 90.0f, 179.0f}) {
        for (const auto pitch : {-90.0f, -45.0f, 0.0f, 45.0f, 90.0f}) {
            service.send(m1tmc::test::target::movement(protocol, "position_look", {-47.5, 70, 80.5}, yaw, pitch));

            const auto input = m1tmc::test::target::input(service);
            const auto frame = observed_player_viewpoint(protocol, input.observed.player, input.observed.orientation);
            const auto ray = m1tmc::target_observed_world(input);

            require(
                frame.available &&
                frame.origin == ray.origin &&
                frame.direction == ray.direction &&
                frame.eye_height == ray.eye_height,
                "POV and Look target must share position/angles for protocol " + std::to_string(protocol) + ": viewpoint=" + frame.issue + "; target=" + ray.message
            );
        }
    }

    auto source = m1tmc::test::target::input(service);
    const auto id = source.observed.player->id;
    const auto poses = protocol <= 5 ? std::vector<std::pair<int, double>>{{0, 1.62}} : protocol < 477 ? std::vector<std::pair<int, double>>{{0, 1.62}, {5, 1.54}} : std::vector<std::pair<int, double>>{{0, 1.62}, {5, 1.27}, {3, 0.4}};

    for (const auto& [pose, height] : poses) {
        if (protocol < 477) {
            std::vector<std::byte> action;

            if (protocol <= 5) {
                m1tmc::test::world::fixed(action, id, 4);
                action.push_back(pose == 5 ? std::byte{1} : std::byte{2});
                m1tmc::test::world::fixed(action, 0, 4);
            } else {
                m1tmc::test::world::integer(action, id);
                m1tmc::test::world::integer(action, pose == 5 ? 0 : 1);
                m1tmc::test::world::integer(action, 0);
            }

            service.send(m1tmc::test::target::client(protocol, "entity_action", action));
        } else {
            service.send(m1tmc::test::target::pose(protocol, id, pose));
        }

        source = m1tmc::test::target::input(service);
        const auto frame = observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation);

        require(frame.available && frame.eye_height == height, "Observed standing, crouching and swimming poses must share the existing raycaster eye estimate.");
    }

    if (protocol == 772) {
        auto scaled_player = source.observed.player;
        scaled_player->scale = 2;
        const auto frame = observed_player_viewpoint(protocol, scaled_player, source.observed.orientation);

        require(
            frame.available &&
            frame.eye_height == 0.8 &&
            frame.origin[1] == source.observed.player->position->y + 0.8,
            "An observed scale must adjust the existing pose-based eye origin immediately without smoothing or a different camera path."
        );
    }

    const auto stale = observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation, std::chrono::steady_clock::now() + std::chrono::seconds(6));

    require(!stale.available && stale.issue.find("stale") != std::string::npos, "An aged local viewpoint must not be presented as live.");

    service.send(m1tmc::test::target::correction(protocol));

    source = m1tmc::test::target::input(service);

    require(!observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available, "Unconfirmed server corrections must invalidate the old POV orientation.");

    if (protocol >= 107) {
        service.send(m1tmc::test::target::teleport_confirmation(protocol, 8));

        source = m1tmc::test::target::input(service);

        require(source.observed.orientation.pending_teleport == 7, "A confirmation for another teleport must not release a pending correction.");

        if (protocol == 777) {
            service.send(m1tmc::test::target::client(protocol, "teleport_confirm", {std::byte{7}}));

            source = m1tmc::test::target::input(service);

            require(source.observed.orientation.pending_teleport == 7 && !source.observed.orientation.issue.empty(), "A 777 acknowledgement truncated before position/rotation must not confirm the correction.");
        }
    }

    if (protocol >= 107) {
        service.send(m1tmc::test::target::teleport_confirmation(protocol));
    }

    service.send(m1tmc::test::target::movement(protocol, "position_look", {29999900.25, 80, -29999900.25}, 0, 0));

    source = m1tmc::test::target::input(service);
    const auto corrected = observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation);

    require(
        corrected.available &&
        corrected.origin[0] == 29999900.25 &&
        corrected.origin[2] == -29999900.25 &&
        corrected.discontinuity,
        "Fresh confirmed corrections must retain double precision and a presentation discontinuity marker."
    );

    if (protocol >= 107) {
        service.send(m1tmc::test::world::event(protocol, "camera", 0, {std::byte{43}}));

        source = m1tmc::test::target::input(service);

        require(!observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available, "An alternate camera must not inherit local-player orientation as an observed camera viewpoint.");

        std::vector<std::byte> camera;
        m1tmc::test::world::integer(camera, id);

        service.send(m1tmc::test::world::event(protocol, "camera", 0, camera));
        std::vector<std::byte> passengers{std::byte{99}, std::byte{1}};
        m1tmc::test::world::integer(passengers, id);

        service.send(m1tmc::test::world::event(protocol, "set_passengers", 0, passengers));

        source = m1tmc::test::target::input(service);

        require(
            source.observed.orientation.vehicle == 99 &&
            !observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available,
            "A known local passenger must retain its vehicle relationship while withholding an unverified mounted eye origin."
        );

        if (protocol >= 755 && protocol <= 761) {
            auto dismount = m1tmc::test::target::correction(protocol);
            dismount.original.payload.back() = std::byte{1};

            service.send(dismount);

            source = m1tmc::test::target::input(service);

            require(
                !source.observed.orientation.vehicle &&
                !source.observed.orientation.riding &&
                source.observed.orientation.pending_teleport,
                "Historical correction dismount flags must clear the vehicle while retaining correction acknowledgement requirements."
            );

            service.send(m1tmc::test::target::teleport_confirmation(protocol));
            service.send(m1tmc::test::target::movement(protocol, "position_look", {-47.5, 70, 80.5}, 0, 0));
        }

        service.send(m1tmc::test::world::event(protocol, "set_passengers", 0, {std::byte{99}, std::byte{0}}));

        source = m1tmc::test::target::input(service);

        require(
            !source.observed.orientation.vehicle &&
            observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available,
            "An explicit dismount from the observed vehicle may restore the local-player viewpoint."
        );
    }

    service.change_dimension("minecraft:the_nether");
    source = m1tmc::test::target::input(service);

    require(!observed_player_viewpoint(protocol, source.observed.player, source.observed.orientation).available, "Dimension boundaries must discard the previous local camera state.");
}

void check_remote(int protocol) {
    Service service;
    service.prepare(protocol);

    service.send(m1tmc::test::pov::spawn(protocol, 43, "player", {-47.5, 64, 80.5}, 64, -32));
    auto record = entity(service);
    auto frame = observed_entity_viewpoint(record);

    require(
        frame.available &&
        frame.yaw == 90 &&
        frame.pitch == -45 &&
        frame.eye_height == 1.62 &&
        !record.rotation.head_yaw &&
        frame.description.find("body-orientation") != std::string::npos,
        "Spawn yaw/pitch must be decoded as quantized body evidence; the ambiguously named spawn head field must not fabricate head yaw."
    );

    service.send(m1tmc::test::pov::rotate(protocol, 43, -64, 0, true));
    record = entity(service);
    frame = observed_entity_viewpoint(record);

    require(
        frame.available &&
        frame.yaw == -90 &&
        frame.pitch == -45 &&
        frame.body_yaw == 90 &&
        frame.head_yaw == -90 &&
        frame.angle_evidence.packet_name == "entity_head_rotation" &&
        frame.pitch_evidence.packet_name == (protocol < 764 ? "named_entity_spawn" : "spawn_entity"),
        "Dedicated head yaw must remain independent from packet body yaw and pitch, with separate provenance."
    );

    service.send(m1tmc::test::pov::move(protocol, 43, protocol <= 47 ? 32 : 4096, 32, 16));
    frame = observed_entity_viewpoint(entity(service));

    require(
        frame.available &&
        frame.origin[0] == -46.5 &&
        frame.yaw == -90 &&
        frame.pitch == 22.5 &&
        frame.body_yaw == 45,
        "Movement/look packets must update position, body yaw and pitch without silently replacing independently observed head yaw."
    );

    if (protocol == 777) {
        std::vector<std::byte> path{std::byte{43}, std::byte{1}, std::byte{2}};

        for (const double x : {-45.5, -44.5}) {
            for (const double value : {x, 64.0, 80.5}) {
                m1tmc::test::world::fixed(path, std::bit_cast<std::uint64_t>(value), 8);
            }

            m1tmc::test::world::integer(path, 1);
        }

        path.insert(path.end(), 9, std::byte{0});

        service.send(m1tmc::test::world::event(protocol, "sync_entity_position", 0, path));
        record = entity(service);

        require(
            record.position_issue.empty() &&
            record.position->x == -44.5 &&
            record.rotation.head_stale,
            "A 777 absolute stepped path must retain the last transmitted endpoint and invalidate pre-sync head evidence."
        );

        std::vector<std::byte> deltas{std::byte{43}, std::byte{5}};

        for (const int dx : {4096, -2048}) {
            m1tmc::test::world::integer(deltas, 1);
            m1tmc::test::world::fixed(deltas, static_cast<std::uint16_t>(dx), 2);
            deltas.insert(deltas.end(), 4, std::byte{0});
        }

        const auto update = m1tmc::test::world::event(protocol, "rel_entity_move", 0, deltas);

        service.send(update);
        record = entity(service);

        require(
            record.position_issue.empty() &&
            record.position->x == -44 &&
            record.position->y == 64 &&
            record.position->z == 80.5 &&
            record.position->relative,
            "Stepped 777 deltas must accumulate sequentially in signed 1/4096 units while zero deltas retain exact axes."
        );

        const auto bounded = m1tmc::decode_packet_structure({update.original.identifier, deltas}, update.original.context, {.entries = 1});

        require(bounded.status == m1tmc::StructuredDecodeStatus::Partial, "Stepped movement must obey the existing inspection entry budget.");

        deltas.pop_back();

        service.send(m1tmc::test::world::event(protocol, "rel_entity_move", 0, deltas));

        require(!entity(service).position_issue.empty(), "Truncated 777 delta paths must invalidate the entire position observation.");

        service.send(m1tmc::test::world::event(protocol, "sync_entity_position", 0, path));

        require(entity(service).position_issue.empty(), "An absolute 777 path must recover position continuity after a lost delta.");

        service.send(m1tmc::test::pov::rotate(protocol, 43, 32, 16));
    }

    if (protocol >= 477) {
        service.send(m1tmc::test::target::pose(protocol, 43, 5));

        require(observed_entity_viewpoint(entity(service)).eye_height == 1.27, "Remote player pose must adjust the estimated eye origin.");
    }

    service.send(m1tmc::test::pov::teleport(protocol, 43, {1000.25, 80, -1000.25}, protocol < 768 ? 90 : 10, protocol < 768 ? 45 : 5, 24));
    record = entity(service);
    frame = observed_entity_viewpoint(record);

    require(
        frame.available &&
        frame.yaw == (protocol < 768 ? 90 : 55) &&
        frame.pitch == (protocol < 768 ? 45 : 27.5) &&
        frame.discontinuity &&
        record.rotation.head_stale &&
        frame.description.find("body-orientation") != std::string::npos,
        "Remote teleport relative-angle flags must use body baselines, mark a discontinuity and withhold stale head orientation."
    );

    auto malformed = m1tmc::test::pov::rotate(protocol, 43, 0);
    malformed.original.payload.pop_back();

    service.send(malformed);
    service.send(m1tmc::test::pov::rotate(protocol, 43, 32, 0, true));

    require(!observed_entity_viewpoint(entity(service)).available, "Head yaw alone must not fabricate missing pitch after a malformed rotation update.");

    service.send(m1tmc::test::pov::rotate(protocol, 43, 0));

    require(observed_entity_viewpoint(entity(service)).available, "A complete later rotation observation may recover a POV.");

    auto unreadable_spawn = m1tmc::test::pov::spawn(protocol, 43);
    unreadable_spawn.original.payload.pop_back();

    service.send(unreadable_spawn);
    service.send(m1tmc::test::pov::teleport(protocol, 43, {-47.5, 64, 80.5}, 0, 0));

    require(!observed_entity_viewpoint(entity(service)).available, "A fresh position must not repair the unknown entity lifetime left by an unreadable spawn.");

    service.send(m1tmc::test::pov::spawn(protocol, 43));
    const auto lifetime = entity(service).generation;

    service.send(m1tmc::test::pov::remove(protocol, 43));

    require(!observed_entity_viewpoint(entity(service)).available, "Removed lifetimes must not retain eligible POV state.");

    service.send(m1tmc::test::pov::spawn(protocol, 43, "zombie"));
    const auto replacement = entity(service);
    frame = observed_entity_viewpoint(replacement);

    require(
        replacement.generation != lifetime &&
        frame.available &&
        frame.eye_height == 0 &&
        frame.eye_evidence.find("base position") != std::string::npos,
        "ID reuse must get a new rotation lifetime; non-player views must explicitly use the observed base when eye geometry is unavailable."
    );

    if (protocol <= 756) {
        require(replacement.rotation.head_yaw == 52.03125 && replacement.rotation.head_evidence.sequence == replacement.first_sequence, "A verified living spawn must establish its own head yaw without retaining the previous lifetime's head evidence.");
    } else {
        require(!replacement.rotation.head_yaw, "Unverified spawn head labels must not inherit a previous lifetime's head yaw.");
    }

    const auto held = observed_entity_viewpoint(replacement, std::chrono::steady_clock::now() + std::chrono::seconds(6));

    require(
        held.available &&
        held.description.find("held / stale") != std::string::npos &&
        held.origin == frame.origin,
        "Held remote packet state must retain its position and explicitly disclaim current freshness rather than extrapolate."
    );
}

}

int main() {
    try {
        for (int protocol : {4, 5, 47}) {
            check_legacy_mounts(protocol);
        }

        for (const auto protocol : {-1, 778, 999999}) {
            require(!observed_player_viewpoint(protocol, {}, {}).available, "Unsupported protocols must not produce a local-player viewpoint.");

            m1tmc::EntityRecord remote;
            remote.protocol = protocol;

            require(!observed_entity_viewpoint(remote).available, "Unsupported protocols must not produce a remote entity viewpoint.");
        }

        for (const int protocol : {
            4,
            5,
            47,
            107,
            108,
            110,
            210,
            315,
            340,
            393,
            404,
            477,
            480,
            498,
            578,
            735,
            751,
            755,
            756,
            757,
            759,
            761,
            764,
            766,
            767,
            768,
            769,
            770,
            771,
            772,
            773,
            774,
            775,
            776,
            777
        }) {
            check_narrow_viewpoint(protocol);
            check_local(protocol);
            check_remote(protocol);
        }

        std::puts("PASS: native player and remote rotation observations, pose-based viewpoint projection, provenance and lifetime boundaries");

        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
