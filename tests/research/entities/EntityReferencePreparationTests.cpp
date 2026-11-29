// SPDX-License-Identifier: MPL-2.0

#include "EntityReferenceTestSupport.hpp"
#include "TestSupport.hpp"
#include "WorldTargetTestSupport.hpp"
#include "app/EntityReferencePreparation.hpp"
#include "platform/Files.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/LocalEntityReference.hpp"
#include "protocol/LocalGeometry.hpp"
#include "research/EntityGeometry.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

using namespace std::chrono_literals;
using m1tmc::EntityReferencePreparation;
using m1tmc::GeometryDatasetVersion;
using m1tmc::test::require;

template <typename Predicate>
void wait_for_preparation(boost::asio::io_context& context, Predicate complete, std::chrono::seconds timeout = 5s) {
    const auto limit = std::chrono::steady_clock::now() + timeout;

    while (!complete() && std::chrono::steady_clock::now() < limit) {
        context.restart();
        context.run_for(20ms);
        std::this_thread::sleep_for(5ms);
    }

    require(complete(), "Entity reference preparation did not finish.");
}

m1tmc::WorldTargetInput target(const m1tmc::EntityRecord& record, std::string release) {
    auto world = m1tmc::test::target::air_world(0, 1);
    world->release = release;
    auto input = m1tmc::test::target::ray(world);
    input.client_camera = m1tmc::ClientCamera{{0.5, 1.25, 0.5}, {1, 0, 0}};
    input.entities_only = true;
    input.observed.reference_release = std::move(release);
    auto entity = *input.observed.player;
    entity.id = record.id;
    entity.lifetime = record.generation;
    entity.position->x = 5;

    if (const auto bounds = m1tmc::observed_entity_geometry(record, input.observed.reference_release)) {
        entity.dimensions = std::array{bounds->width, bounds->height};
        entity.geometry = bounds->evidence;
        entity.geometry_supported = bounds->targetable;
    }

    input.observed.entities.push_back(std::move(entity));

    return input;
}

void verify_preparation_lifecycle(const std::filesystem::path& directory) {
    using namespace m1tmc;

    boost::asio::io_context context;
    std::atomic<int> generated = 0;
    std::atomic<bool> allow_publication = false;
    EntityRecord observed;
    observed.protocol = 772;
    observed.type_name = "player";
    observed.id = 43;
    observed.generation = 7;
    const auto initial = observed_entity_geometry(observed, "1.21.8");

    require(!local_entity_reference(772, "1.21.8") && !initial, "A cold observation must have no entity bounds before a verified source is published.");

    const auto before = target_observed_world(target(observed, "1.21.8"), 16);

    require(!before.selectable && before.entities_unavailable == 1, "Without exact reference geometry the camera must withhold the hit.");

    EntityReferencePreparation preparation(context, [&](const GeometryDatasetVersion& version, std::stop_token stop) {
        ++generated;

        if (version.release == "1.21.7") {
            return std::expected<void, std::string>(std::unexpected("Fixture mapping acquisition failed"));
        }

        while (!allow_publication && !stop.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }

        return stop.stop_requested() ? std::expected<void, std::string>(std::unexpected("cancelled")) : m1tmc::test::publish_entity_reference_fixture(directory, version);
    });

    preparation.request(772, "");
    preparation.request(771, "1.21.8");

    require(generated == 0, "Unknown or incompatible releases must not schedule work.");

    preparation.request(772, "1.21.8");
    preparation.request(772, "1.21.8");
    preparation.request(772, "1.21.7");
    wait_for_preparation(context, [&] {
        return generated == 1;
    });

    require(!preparation.status(772, "1.21.8").empty() && !local_entity_reference(772, "1.21.8"), "Duplicate requests must share pending work, without exposing incomplete data.");

    allow_publication = true;
    wait_for_preparation(context, [&] {
        return local_entity_reference(772, "1.21.8") &&
            generated == 2 &&
            preparation.status(772, "1.21.7").contains("acquisition failed");
    });

    const auto published = observed_entity_geometry(observed, "1.21.8");

    require(
        published &&
        published->width == 1.25 &&
        !observed_entity_geometry(observed, "1.21.7") &&
        !local_entity_reference(772, "1.21.7"),
        "Generation failure must leave that release unavailable while the matching observation refreshes."
    );

    const auto after = target_observed_world(target(observed, "1.21.8"), 16);

    require(
        after.selectable &&
        after.entities_tested == 1 &&
        after.intersections.front().entity->lifetime == observed.generation &&
        after.intersections.front().geometry.starts_with("Vanilla 1.21.8"),
        "Valid local references must enable entity targeting without detailed block geometry."
    );
    require(!get_entity_type_dimensions(772, "player") && !get_entity_type_dimensions(772, "unknown_entity", "1.21.8"), "A single conflicting or incomplete release must not establish protocol-wide measurements.");

    auto switched = target(observed, "1.21.7");

    require(!target_observed_world(switched, 16).selectable && !world_target_unavailable(after, switched).empty(), "Changes to exact release must invalidate a pending target.");

    preparation.request(772, "1.21.7");
    preparation.request(772, "1.21.8");
    wait_for_preparation(context, [&] {
        return preparation.status(772, "1.21.8").empty();
    });

    require(generated == 2, "Warm or recently failed sources must avoid repeated generation.");

    const auto cache_file = data_directory() / "entity-references/1.21.7.json";

    require(atomic_save(cache_file, "{").has_value(), "Write a corrupt reference fixture.");

    EntityReferencePreparation recovered(context, [&](const GeometryDatasetVersion& version, std::stop_token) {
        ++generated;

        return m1tmc::test::publish_entity_reference_fixture(directory, version);
    });

    recovered.request(772, "1.21.7");
    wait_for_preparation(context, [&] {
        return local_entity_reference(772, "1.21.7") && recovered.status(772, "1.21.7").empty();
    });

    require(generated == 3 && reload_local_entity_reference(772, "1.21.7").has_value(), "A later application lifecycle must recover and publish a complete, reopenable cache.");

    const auto complete = geometry_data::read_file(cache_file, MAXIMUM_ENTITY_GEOMETRY_BYTES);

    require(atomic_save(cache_file, "{").has_value() && !reload_local_entity_reference(772, "1.21.7"), "A failed explicit reload must invalidate a standalone reference.");
    require(atomic_save(cache_file, complete).has_value() && !local_entity_reference(772, "1.21.7"), "A regular lookup must keep the recorded miss until preparation or reload checks disk again.");

    recovered.request(772, "1.21.7");
    wait_for_preparation(context, [&] {
        return recovered.status(772, "1.21.7").empty() && local_entity_reference(772, "1.21.7");
    });

    require(generated == 3, "Preparation must reuse a valid cache published after a recorded miss.");
    require(get_entity_type_dimensions(772, "player") == std::array{1.25, 2.0}, "Matching independent measurements for every release can establish protocol-wide dimensions.");
    require(
        m1tmc::test::publish_entity_reference_fixture(directory, {772, "1.21.7"}, {2.0, 2.0}).has_value() &&
        !get_entity_type_dimensions(772, "player"),
        "Conflicting local tables must withhold protocol-wide dimensions."
    );

    std::atomic<bool> cancelled = false;
    {
        EntityReferencePreparation closing(context, [&](const GeometryDatasetVersion&, std::stop_token stop) {
            ++generated;

            while (!stop.stop_requested()) {
                std::this_thread::sleep_for(5ms);
            }

            cancelled = true;

            return std::expected<void, std::string>(std::unexpected("cancelled"));
        });

        closing.request(771, "1.21.6");
        wait_for_preparation(context, [&] {
            return generated == 4;
        });

        closing.request(770, "1.21.5");
    }

    require(cancelled && !local_entity_reference(771, "1.21.6"), "Shutdown must cancel and join the active request.");

    recovered.request(771, "1.21.6");
    wait_for_preparation(context, [&] {
        return recovered.status(771, "1.21.6").empty() && local_entity_reference(771, "1.21.6");
    });

    require(generated == 5 && !local_entity_reference(770, "1.21.5"), "The cancelled lifecycle must discard queued work and leave the replacement request independent.");
}

int verify_runtime_reference(int protocol, std::string_view release) {
    boost::asio::io_context context;
    EntityReferencePreparation preparation(context);

    preparation.request(protocol, release);
    wait_for_preparation(context, [&] {
        return m1tmc::local_entity_reference(protocol, release) || preparation.status(protocol, release).contains("unavailable");
    }, 310s);
    const auto reference = m1tmc::local_entity_reference(protocol, release);

    if (!reference) {
        std::cerr << preparation.status(protocol, release) << '\n';

        return 1;
    }

    std::cout << "Minecraft " << reference->version.release << ": " << reference->entities.size()
              << " measurements, client SHA-256 " << reference->runtime_sha256
              << ", metadata SHA-1 " << reference->metadata_sha1
              << ", mapping SHA-1 " << reference->mappings_sha1 << '\n';

    return 0;
}

}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--real") {
        return verify_runtime_reference(std::stoi(argv[2]), argv[3]);
    }

    const auto temporary = m1tmc::test::temporary_directory("m1tmc-entity-preparation-");
#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", temporary.string().c_str());
#else
    setenv("XDG_DATA_HOME", temporary.c_str(), 1);
#endif
    try {
        verify_preparation_lifecycle(temporary);

        std::filesystem::remove_all(temporary);
    } catch (...) {
        std::filesystem::remove_all(temporary);
        throw;
    }
}
