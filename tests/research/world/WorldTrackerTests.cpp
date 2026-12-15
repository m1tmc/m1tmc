// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"
#include "research/EntityTracker.hpp"

#include <algorithm>
#include <iostream>
#include <limits>

namespace m1tmc::test::world_tracker {

void check_world_identity_agreement() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const auto source = fixture(definition.version);
        const auto& layout = *definition.chunks;
        const auto label = std::to_string(definition.version);
        WorldTracker terrain;
        seed(terrain, source);
        m1tmc::EntityTracker entities;
        const auto login = event(definition.version, "login", 2, payload(source, "login"));

        entities.record(login);

        const auto initial = entities.snapshot();
        const auto name = layout.numeric_dimension ? "Dimension 0" : "minecraft:overworld";

        require(
            initial.local_player &&
            initial.dimension == name &&
            terrain.snapshot(login.session_id)->world_name == name,
            "Entity and terrain Join Game identity must agree for protocol " + label
        );

        for (const auto* packet_name : {"respawn_overworld", "respawn_nether"}) {
            const auto packet = event(definition.version, "respawn", 4, payload(source, packet_name));
            const auto decoded = m1tmc::decode_packet_structure({packet.original.identifier, packet.original.payload}, packet.original.context);

            require(decoded.status == m1tmc::StructuredDecodeStatus::Complete, "Generated Respawn must match the complete release-specific schema for protocol " + label);
        }

        const auto same_world = payload(source, "respawn_overworld");
        const auto same = event(definition.version, "respawn", 4, same_world);
        const auto old_terrain = terrain.snapshot(login.session_id);

        terrain.record(same);
        entities.record(same);

        const auto after = entities.snapshot();

        require(
            after.local_player &&
            after.local_player->generation != initial.local_player->generation &&
            after.world_sequence == 4 &&
            after.dimension == name &&
            terrain.snapshot(login.session_id)->world == old_terrain->world &&
            terrain.snapshot(login.session_id)->dimension_sequence == 4,
            "Same-World Respawn must replace entity lifetimes while retaining compatible terrain ownership for protocol " + label
        );

        const auto nether = payload(source, "respawn_nether");

        terrain.record(event(definition.version, "respawn", 5, nether));
        entities.record(event(definition.version, "respawn", 5, nether));
        const auto nether_name = layout.numeric_dimension ? "Dimension -1" : "minecraft:the_nether";

        require(
            entities.snapshot().dimension == nether_name &&
            terrain.snapshot(login.session_id)->world_name == nether_name &&
            terrain.snapshot(login.session_id)->world > old_terrain->world,
            "Dimension travel must establish matching World identities for protocol " + label
        );

        terrain.record(event(definition.version, "respawn", 6, same_world));
        entities.record(event(definition.version, "respawn", 6, same_world));

        require(
            entities.snapshot().dimension == name &&
            terrain.snapshot(login.session_id)->world_name == name &&
            entities.history(initial.local_player->id, initial.local_player->generation).lifetimes.front().state == m1tmc::EntityState::WorldReset,
            "Repeated dimension changes must retain closed entity lifetimes for protocol " + label
        );

        const auto previous = entities.snapshot().local_player;
        auto reconnect = event(definition.version, "login", 1, payload(source, "login"), "replacement-connection");
        entities.record(reconnect);
        const auto joined = entities.snapshot();

        require(
            previous && joined.local_player &&
            previous->id == joined.local_player->id &&
            previous->generation != joined.local_player->generation &&
            joined.session == reconnect.session_id,
            "Rejoining after a server restart must not transfer the previous lifetime to the same numeric ID for protocol " + label
        );
    }
}

void check_interaction_layouts() {
    for (const auto& definition : supported_protocols()) {
        const auto protocol = definition.version;
        const auto label = "Protocol " + std::to_string(protocol);
        const auto source = fixture(protocol);
        std::optional<WorldBlockAction> observed;
        WorldTracker terrain({}, [&](const WorldBlockObservation& observation) {
            observed = observation.action;
        });
        seed(terrain, source);
        const WorldBlockPosition position{-48, 64, 80};

        terrain.record(world::block_action(protocol, "block_place", 3, position));
        require(observed && observed->kind == "interact" && observed->position == position, label + " must decode the observed block interaction.");
        const auto& details = observed->details;
        require(
            details.contains("hand") == (protocol > 47) &&
            details.contains("insideBlock") == (protocol >= 477) &&
            details.contains("worldBorderHit") == (protocol >= 768) &&
            details.contains("actionSequence") == (protocol >= 759) &&
            details.at(protocol <= 210 ? "cursorBytes" : "hitLocation").size() == 3,
            label + " must distinguish absent interaction fields from observed zero values."
        );

        terrain.record(world::block_action(protocol, "block_dig", 4, position));
        require(observed && observed->kind == "dig" && observed->position == position && observed->details.at("status") == 0, label + " must retain the first dig phase.");

        EntityTracker entities;
        entities.record(event(protocol, "login", 2, payload(source, "login")));
        for (const bool attack : {false, true}) {
            const bool separate = protocol >= 775;
            PlayPacketEvent action;
            action.session_id = "world-connection";
            action.protocol_generation = 5;
            action.sequence = attack ? 6 : 5;
            action.origin = PlayPacketOrigin::Received;
            action.original.context = {protocol, ProtocolState::Play, PacketDirection::ClientToServer};
            action.original.identifier = play_packet_identifier(protocol, PacketDirection::ClientToServer, separate && attack ? "attack" : "use_entity");
            auto& data = action.original.payload;
            fixed(data, 43, protocol <= 5 ? 4 : 1);

            if (!separate) {
                integer(data, attack ? 1 : 0);
            }
            if (!attack && protocol > 47) {
                integer(data, 0);
            }
            if (separate && !attack) {
                data.push_back(byte{0});
            }
            if (protocol >= 735 && (!separate || !attack)) {
                data.push_back(byte{0});
            }

            const auto batch = entities.record_spatial(action);
            require(batch && !batch->activity.empty(), label + " must retain the entity interaction.");
            const auto& entry = batch->activity.front();
            require(
                entry.id == 43 &&
                entry.action_details.at("action") == (attack ? "attack" : "interact") &&
                entry.action_details.contains("hand") == (!attack && protocol > 47) &&
                entry.action_details.contains("sneaking") == (protocol >= 735 && (!separate || !attack)) &&
                entry.action_details.contains("hitLocation") == (separate && !attack) &&
                !entry.lifetime,
                label + " must retain the actual entity action without inventing fields or a lifetime."
            );
        }
    }
}

void check_missing_world_identity() {
    for (int protocol : {4, 108, 735, 751, 759, 764, 766, 772, 777}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const auto login = event(protocol, "login", 2, payload(source, "login"));
        auto decoded = m1tmc::decode_packet_structure({login.original.identifier, login.original.payload}, login.original.context, {131072, 32, 65536, 2 * 1024 * 1024});

        require(m1tmc::decode_world_name(decoded, login.original.payload, layout).has_value(), "A complete fixture must expose its World identity.");

        decoded.status = m1tmc::StructuredDecodeStatus::Partial;

        require(!m1tmc::decode_world_name(decoded, login.original.payload, layout), "Partial packet fields must not establish a World identity.");

        decoded.status = m1tmc::StructuredDecodeStatus::Complete;

        if (layout.numeric_dimension) {
            const auto dimension = std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& field) {
                return field.name == "dimension";
            });
            dimension->integer = 2;

            require(!m1tmc::decode_world_name(decoded, login.original.payload, layout), "Unknown historical dimensions must remain unknown rather than borrow a vanilla identity.");
        } else {
            require(!m1tmc::decode_world_name(decoded, {}, layout) && !m1tmc::decode_world_name(decoded, login.original.payload, layout, 1), "World names must require available payload bytes within the caller's observation limit.");
        }

        decoded.fields.clear();

        require(!m1tmc::decode_world_name(decoded, login.original.payload, layout), "Missing dimension data must not invent a World identity.");
    }
}

void check_packet_routing_and_publication() {
    constexpr int protocol = 772;
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto observed) {
        const auto snapshot = tracker.snapshot(observed.session);

        require(
            snapshot &&
            snapshot->observation_sequence == observed.sequence &&
            snapshot->world == observed.world &&
            snapshot->dimension_sequence == observed.dimension_sequence &&
            snapshot->loss_epoch == observed.loss_epoch,
            "Play evidence must reach observers after its World snapshot is published."
        );

        observations.push_back(std::move(observed));
    });

    const auto configuration = registry(protocol, payload(source, "registry"));

    tracker.record(configuration);

    const auto configured = tracker.snapshot(configuration.session_id);

    require(
        configured &&
        configured->observation_sequence == configuration.sequence &&
        !configured->dimension.available &&
        observations.empty(),
        "Configuration registry data must publish a snapshot without emitting Play evidence or selecting a dimension."
    );

    auto unknown = event(protocol, "map_chunk", 2, {});
    unknown.original.identifier = std::numeric_limits<int32_t>::max();

    tracker.record(unknown);

    require(tracker.snapshot(configuration.session_id) == configured && observations.empty(), "Unknown Play packet IDs must leave the current snapshot and evidence alone.");

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

    require(
        observations.size() == 1 &&
        observations.back().packet_name == "map_chunk" &&
        observations.back().changes.empty() &&
        tracker.snapshot(configuration.session_id)->chunks.empty(),
        "A relevant Play packet without an observed dimension must publish its packet evidence without terrain changes."
    );
}

void check_block_observations(int protocol) {
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto value) {
        observations.push_back(std::move(value));
    });
    seed(tracker, source);

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

    require(observations.back().changes.empty(), "Initial chunk loading must only establish a block baseline.");

    auto snapshot = tracker.snapshot("world-connection");
    const auto initial = *snapshot->block(-48, 64, 80);

    tracker.record(event(protocol, "block_change", 4, update(-48, 64, 80, initial)));

    require(observations.back().changes.empty(), "An identical observation must never become a change event.");

    for (const int state : {1, 0, 2, 0}) {
        const auto previous = *tracker.snapshot("world-connection")->block(-48, 64, 80);
        const auto sequence = observations.back().sequence + 1;

        tracker.record(event(protocol, "block_change", sequence, update(-48, 64, 80, state)));

        require(observations.back().changes.size() == (previous == state ? 0 : 1), "Placement and removal must emit only actual observed transitions.");

        if (previous != state) {
            const auto& change = observations.back().changes.front();

            require(
                change.previous == previous &&
                change.current == state &&
                change.position == m1tmc::WorldBlockPosition{-48, 64, 80} &&
                m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), observations.back(), change),
                "Owned transitions must retain exact states, signed coordinates and a current chunk lifetime."
            );
        }
    }

    vector<byte> section;
    fixed(section, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | 4, 8);

    if (m1tmc::get_protocol_definition(protocol)->chunks->section_trust_edges) {
        section.push_back(byte{0});
    }

    integer(section, 3);

    for (int state : {1, 2, 0}) {
        auto value = (static_cast<uint64_t>(state) << 12);
        do {
            auto part = static_cast<unsigned char>(value & 127);
            value >>= 7;
            section.push_back(static_cast<byte>(part | (value ? 128 : 0)));
        } while (value);
    }

    tracker.record(event(protocol, "multi_block_change", 20, section));
    const auto batch = observations.back();

    require(
        batch.changes.size() == 3 &&
        batch.changes[0].previous == 0 &&
        batch.changes[0].current == 1 &&
        batch.changes[1].previous == 1 &&
        batch.changes[1].current == 2 &&
        batch.changes[2].current == 0,
        "Multiple changes to one coordinate must survive snapshot coalescing, even when the final state is unchanged."
    );

    const auto retained = batch.changes.front();
    unload(tracker, protocol, -3, 5);

    require(
        observations.back().changes.empty() &&
        !m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), batch, retained),
        "Unloading is not movement and must invalidate pending block evidence."
    );

    tracker.record(event(protocol, "map_chunk", 10001, payload(source, "chunk")));

    require(
        observations.back().changes.empty() &&
        !m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), batch, retained),
        "Reloading must establish a new chunk lifetime without reporting fabricated changes."
    );

    tracker.record(event(protocol, "block_change", 10002, update(-48, 64, 80, initial == 1 ? 0 : 1)));

    require(observations.back().changes.size() == 1, "Updates after reload must use the newly decoded baseline.");

    const auto fresh = observations.back();
    WorldTracker damaged;
    seed(damaged, source);
    damaged.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    require(damaged.snapshot("world-connection")->block(-48, 64, 80).has_value(), "The replacement fixture needs an observed baseline.");

    damaged.record(event(protocol, "map_chunk", 4, {byte{0}}));
    require(damaged.snapshot("world-connection")->chunks.empty(), "A replacement with missing coordinates must not leave stale terrain.");

    tracker.record_loss();

    require(!m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), fresh, fresh.changes.front()), "Loss must immediately invalidate owned evidence before the next packet or GUI refresh.");

    tracker.record(event(protocol, "block_change", 10003, update(-48, 64, 80, 2)));

    require(observations.back().changes.empty(), "Missing continuity must never invent a transition.");
}

void check_known_pack_dimension_bounds(int protocol) {
    const auto source = fixture(protocol);
    const auto definition = m1tmc::get_protocol_definition(protocol);
    vector<byte> omitted;
    text(omitted, "minecraft:dimension_type");
    integer(omitted, 1);
    text(omitted, "minecraft:overworld");
    omitted.push_back(byte{0});
    WorldTracker unknown;

    unknown.record(registry(protocol, omitted));
    unknown.record(event(protocol, "login", 2, payload(source, "login")));

    require(!unknown.snapshot("world-connection")->dimension.available, "Omitted dimension NBT must remain unavailable without verified pack negotiation.");

    WorldTracker known;
    vector<byte> packs;
    integer(packs, 1);
    text(packs, "minecraft");
    text(packs, "core");
    text(packs, std::string(definition->minecraft_releases.front()));
    auto offer = registry(protocol, packs);
    offer.original.identifier = *definition->chunks->known_pack_offer;

    known.record(offer);
    offer.original.context.direction = m1tmc::PacketDirection::ClientToServer;
    offer.original.identifier = *definition->chunks->known_pack_reply;

    known.record(offer);
    known.record(registry(protocol, omitted));
    known.record(event(protocol, "login", 2, payload(source, "login")));

    require(known.snapshot("world-connection")->dimension.available && !known.snapshot("world-connection")->dimension.transmitted, "An exact observed built-in pack agreement may resolve omitted vanilla bounds with explicit provenance.");
    require(known.snapshot("world-connection")->release == definition->minecraft_releases.front(), "The actual server core release must survive registry and Play transitions.");

    WorldTracker unrecognized;
    vector<byte> unknown_packs;
    integer(unknown_packs, 1);
    text(unknown_packs, "minecraft");
    text(unknown_packs, "core");
    text(unknown_packs, "1.21.unknown");
    auto unknown_offer = registry(protocol, unknown_packs);
    unknown_offer.original.identifier = *definition->chunks->known_pack_offer;

    unrecognized.record(unknown_offer);
    unrecognized.record(registry(protocol, payload(source, "registry")));
    unrecognized.record(event(protocol, "login", 2, payload(source, "login")));
    unrecognized.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

    const auto unidentified = unrecognized.snapshot("world-connection");

    require(
        unidentified->dimension.available &&
        unidentified->release == "1.21.unknown" &&
        !unidentified->chunks.empty() &&
        !m1tmc::builtin_block_states()->states(protocol, unidentified->release),
        "An unrecognized observed release must retain numeric terrain without borrowing protocol-only names."
    );

    unrecognized.record(event(protocol, "start_configuration", 4, {}));

    require(unrecognized.snapshot("world-connection")->release.empty() && unrecognized.snapshot("world-connection")->chunks.empty(), "Configuration restart must invalidate the prior release and terrain together.");

    auto invalid_registry = payload(source, "registry");
    const vector<byte> height_name{byte{3}, byte{0}, byte{6}, byte{'h'}, byte{'e'}, byte{'i'}, byte{'g'}, byte{'h'}, byte{'t'}};
    const auto height = std::search(invalid_registry.begin(), invalid_registry.end(), height_name.begin(), height_name.end());

    require(height != invalid_registry.end(), "Fixture must contain the transmitted height tag.");

    std::fill(height + height_name.size(), height + height_name.size() + 4, byte{0});

    known.record(registry(protocol, invalid_registry));
    known.record(event(protocol, "login", 2, payload(source, "login")));

    require(!known.snapshot("world-connection")->dimension.available, "Known-pack data must never override an explicitly transmitted invalid dimension.");
}

void check_client_block_actions(int protocol) {
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto value) {
        observations.push_back(std::move(value));
    });
    auto input = m1tmc::test::world::block_action(protocol, "block_place", 1, {-48, 64, 80});

    tracker.record(input);

    require(!observations.back().action, "An action without an observed dimension must not become a spatial event.");

    seed(tracker, source);
    const auto world = tracker.snapshot("world-connection")->world;
    input.sequence = 3;
    const auto bytes = input.original.payload;

    tracker.record(input);
    const auto interaction = observations.back();

    require(
        interaction.action &&
        interaction.action->kind == "interact" &&
        interaction.action->position == m1tmc::WorldBlockPosition{-48, 64, 80} &&
        interaction.action->details.at("hand") == 1 &&
        interaction.action->details.at("face") == 1 &&
        interaction.action->details.at("hitLocation") == nlohmann::json::array({0.25, 0.5, 0.75}) &&
        interaction.action->details.at("insideBlock") == false &&
        interaction.action->details.at("worldBorderHit") == true,
        "The registered decoder must provide the actual targeted position, hand, face, hit and flag values."
    );
    require(
        interaction.changes.empty() &&
        input.original.payload == bytes &&
        tracker.snapshot("world-connection")->chunks.empty() &&
        m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), interaction, {}),
        "A client attempt must preserve input bytes and require only an observed world, without inventing terrain or a state change."
    );

    std::uint64_t sequence = 3;

    for (int status = 0; status <= 6; ++status) {
        tracker.record(m1tmc::test::world::block_action(protocol, "block_dig", ++sequence, {-48, -5, 80}, status));

        require(observations.back().action.has_value() == (status <= 2), "Drop, release-use and hand-swap actions must never be classified as digging.");

        if (status <= 2) {
            const std::string phase[]{"start", "cancel", "finish"};

            require(observations.back().action->phase == phase[status] && observations.back().action->position[1] == -5, "Digging phases and negative vertical targets must be preserved exactly.");
        }
    }

    for (const auto size : {std::size_t{0}, std::size_t{5}, bytes.size() - 1, bytes.size() + 1, std::size_t{257}}) {
        input.sequence = ++sequence;
        input.original.payload = bytes;
        input.original.payload.resize(size);

        tracker.record(input);

        require(!observations.back().action && tracker.snapshot("world-connection")->world == world, "Malformed action layouts must not execute or destroy otherwise trustworthy world observations.");
    }

    input.original.payload = bytes;
    input.original.payload[9] = std::byte{6};
    input.sequence = ++sequence;

    tracker.record(input);

    require(!observations.back().action, "Invalid target faces must not be normalized into fabricated directions.");

    input.original.payload = bytes;
    input.original.payload[10] = std::byte{0x7f};
    input.original.payload[11] = std::byte{0x80};
    input.original.payload[12] = std::byte{0};
    input.original.payload[13] = std::byte{0};
    input.sequence = ++sequence;

    tracker.record(input);

    require(!observations.back().action, "Nonfinite hit coordinates must not enter typed Workflow values.");

    auto use = input;
    use.original.identifier = m1tmc::test::play_packet_identifier(protocol, m1tmc::PacketDirection::ClientToServer, "use_item");
    const auto count = observations.size();

    tracker.record(use);

    require(observations.size() == count, "Use Item without a block target must remain outside block-interaction observation.");

    tracker.record_loss();

    require(!m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), interaction, {}), "Owned client actions must not survive lost observation continuity.");
}

void check_chunk_snapshot_storage() {
    auto west = std::make_shared<m1tmc::WorldChunk>();
    west->x = -12;
    west->z = 3;

    auto east = std::make_shared<m1tmc::WorldChunk>();
    east->x = 40;
    east->z = -6;
    m1tmc::WorldSnapshot original;
    original.chunks = {east, west};

    require(
        original.chunk(-12, 3) == west.get() &&
        original.chunk(40, -6) == east.get() &&
        !original.chunk(-12, -6),
        "Immutable chunk storage must resolve exact signed coordinates independently of insertion order."
    );

    auto copy = original;

    require(&copy.chunks.values() == &original.chunks.values(), "Metadata copies must share the immutable chunk list.");

    copy.chunks = {east};

    require(!copy.chunk(-12, 3) && original.chunk(-12, 3) == west.get(), "Replacing a snapshot's terrain must not mutate retained historical storage.");
}

void check_publication_storage() {
    const auto source = fixture(772);
    WorldTracker tracker({}, [](m1tmc::WorldBlockObservation) {});
    seed(tracker, source);

    tracker.record(event(772, "map_chunk", 3, payload(source, "chunk")));

    const auto initial = tracker.snapshot("world-connection");

    tracker.record(m1tmc::test::world::block_action(772, "block_place", 4, {-48, 64, 80}));

    const auto action = tracker.snapshot("world-connection");

    require(
        action->revision > initial->revision &&
        action->observation_sequence == 4 &&
        &action->chunks.values() == &initial->chunks.values() &&
        action->bytes == initial->bytes,
        "Client observations must publish current provenance without rebuilding unchanged chunk storage."
    );

    tracker.record(event(772, "block_change", 5, update(-48, 64, 80, *initial->block(-48, 64, 80) == 0 ? 1 : 0)));

    const auto changed = tracker.snapshot("world-connection");

    require(&changed->chunks.values() != &action->chunks.values() && changed->block(-48, 64, 80) != initial->block(-48, 64, 80), "Confirmed block changes must replace immutable publication storage while retaining historical values.");

    finish_meshes(tracker);
    const auto meshed = tracker.snapshot("world-connection");

    require(meshed->mesh_bytes > 0 && &meshed->chunks.values() != &changed->chunks.values(), "Mesh completion must publish replacement chunk storage and current aggregate costs.");

    unload(tracker, 772, -3, 5);
    const auto unloaded = tracker.snapshot("world-connection");

    require(
        unloaded->loaded_chunks == 0 &&
        unloaded->retained_chunks == 0 &&
        unloaded->mesh_bytes == 0 &&
        initial->loaded_chunks == 1,
        "Unload must refresh aggregate counters without modifying retained snapshots."
    );

    tracker.record_loss();

    tracker.record(event(772, "login", 10001, payload(source, "login")));

    const auto reset = tracker.snapshot("world-connection");

    require(
        reset->chunks.empty() &&
        reset->bytes == 0 &&
        reset->mesh_bytes == 0 &&
        reset->world != initial->world,
        "Continuity loss must invalidate published chunk storage and aggregate costs together."
    );
}

void check_biome_registry_lifecycle() {
    constexpr int protocol = 775;
    const auto source = fixture(protocol);
    WorldTracker tracker;
    seed(tracker, source);

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

    const auto original = tracker.snapshot("world-connection");

    require(original->retained_chunks == 1, "The initial observed biome registry must permit this column.");

    vector<byte> smaller;
    text(smaller, "minecraft:worldgen/biome");
    integer(smaller, 32);

    for (int index = 0; index < 32; ++index) {
        text(smaller, "minecraft:fixture_biome_" + std::to_string(index));
        smaller.push_back(byte{0});
    }

    tracker.record(registry(protocol, smaller));

    require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1, "Changing registry identities must invalidate current terrain while preserving immutable published snapshots.");

    tracker.record(event(protocol, "login", 4, payload(source, "login")));
    tracker.record(event(protocol, "map_chunk", 5, payload(source, "chunk")));

    require(tracker.snapshot("world-connection")->chunk(-3, 5)->status == WorldChunkStatus::Unavailable, "The tracker must apply the newly observed biome bound to subsequent chunks.");

    tracker.record(event(protocol, "start_configuration", 6, {}));
    tracker.record(registry(protocol, payload(source, "registry")));
    tracker.record(event(protocol, "login", 7, payload(source, "login")));
    tracker.record(event(protocol, "map_chunk", 8, payload(source, "chunk")));

    require(tracker.snapshot("world-connection")->retained_chunks == 1, "Reconfiguration must clear old biome bounds when that registry has not been observed again.");

    seed(tracker, source, "new-biome-session");

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk"), "new-biome-session"));

    require(tracker.snapshot("new-biome-session")->retained_chunks == 1, "A reconnect must use its own registry state.");
}

void check_unavailable_world_coverage() {
    WorldTracker exhausted({1, 0, 0, 128});
    const auto source = fixture(772);
    seed(exhausted, source);

    exhausted.record(event(772, "map_chunk", 3, payload(source, "chunk")));

    const auto unavailable = exhausted.snapshot("world-connection");

    require(
        unavailable->chunks.empty() &&
        unavailable->bytes == 0 &&
        unavailable->metadata_discards == 1 &&
        unavailable->not_retained == 1,
        "Even a budget unable to retain metadata must terminate safely and explicitly report incomplete coverage counts."
    );

    WorldTracker unsupported;
    auto unknown = event(47, "map_chunk", 1, {});
    unknown.original.context.protocol_version = 3;

    unsupported.record(unknown);

    require(!unsupported.snapshot("world-connection"), "Unregistered protocols must not acquire terrain observations.");
}

}

int main(int argc, char** argv) {
    using namespace m1tmc::test::world_tracker;

    try {
        if (argc == 2 && std::string_view(argv[1]) == "--coverage-only") {
            check_large_view_coverage();

            return 0;
        }

        check_world_identity_agreement();
        check_interaction_layouts();
        check_missing_world_identity();
        check_packet_routing_and_publication();

        for (int protocol : {757, 759, 763}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_live_block_search(protocol);
            check_block_observations(protocol);
        }

        check_array_chunk_families();
        check_pre_registry_chunk_families();
        check_legacy_numeric_identities();
        check_masked_chunk_families();
        check_preconfiguration_world_family();

        for (int protocol : {764, 766, 768}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_live_block_search(protocol);
        }

        for (int protocol : {773, 774, 775, 776, 777}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_known_pack_dimension_bounds(protocol);
            check_live_block_search(protocol);
        }

        for (int protocol : {769, 770, 771, 772}) {
            check_client_block_actions(protocol);
        }

        check_block_observations(769);
        check_block_observations(772);
        check_large_view_coverage();
        check_mesh_progress();
        check_chunk_snapshot_storage();
        check_publication_storage();
        check_geometry_boundary();
        check_region_bounds_known_air_and_unload();
        check_sparse_region_volume_and_overflow();
        check_region_cancellation_discards_partial_counts();
        check_complete_search_positions_and_bounds();
        check_builtin_block_catalog();
        check_block_catalog_import_validation();
        check_block_search_updates_filters_and_cancellation();
        check_search_during_world_observation();
        check_full_column_decode_validation(769);
        check_framed_column_observations_and_lifecycle(769);
        check_full_column_decode_validation(770);
        check_framed_column_observations_and_lifecycle(770);
        check_full_column_decode_validation(771);
        check_framed_column_observations_and_lifecycle(771);
        check_full_column_decode_validation(772);
        check_framed_column_observations_and_lifecycle(772);

        for (int protocol : {769, 770, 771, 772}) {
            check_live_block_search(protocol);
        }

        for (const int protocol : {769, 770, 771, 772}) {
            check_known_pack_dimension_bounds(protocol);
            check_chunk_and_session_retention_budgets(protocol);
        }

        check_historical_registry_capture();
        check_biome_registry_lifecycle();
        check_unavailable_world_coverage();
        check_chunk_boundaries();
        check_movement_retention(769);
        check_movement_retention(772);
        check_mesh_updates_and_pressure();

        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
