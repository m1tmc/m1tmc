// SPDX-License-Identifier: MPL-2.0

#include "EntityReferenceSources.hpp"
#include "TestSupport.hpp"
#include "WorldRayTestSupport.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/LocalEntityReference.hpp"
#include "protocol/LocalGeometry.hpp"
#include "research/EntityGeometry.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <future>
#include <thread>

namespace {

using m1tmc::test::require;
using nlohmann::json;

std::string gzip(std::string text) {
    std::string output(compressBound(text.size()) + 32, '\0');
    z_stream stream{};

    require(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK, "Initialize synthetic gzip.");

    stream.next_in = reinterpret_cast<unsigned char*>(text.data());
    stream.avail_in = text.size();
    stream.next_out = reinterpret_cast<unsigned char*>(output.data());
    stream.avail_out = output.size();
    const auto status = deflate(&stream, Z_FINISH);
    output.resize(stream.total_out);
    deflateEnd(&stream);

    require(status == Z_STREAM_END, "Compress the synthetic geometry.");

    return output;
}

json synthetic_blocks(std::int32_t protocol = 772, std::string_view release = "1.21.8") {
    json blocks{
        {"format", 2},
        {"release", "1.21.8"},
        {"protocol", 772},
        {"runtime_sha256", m1tmc::geometry_runtime_sha256},
        {"shapes", json::array({json::array({{0, 0, 0, 1, 1, 1}})})},
        {"states", json::array()},
        {"identities", json::array()}
    };
    const auto mapping = m1tmc::builtin_block_states();
    blocks["release"] = release;
    blocks["protocol"] = protocol;

    for (const auto& state : *mapping->states(protocol, release)) {
        std::string identity = "Block{" + state.name + '}';

        for (const auto& [name, value] : state.properties) {
            identity += identity.back() == '}' ? "[" : ",";
            identity += name + '=' + value;
        }

        if (!state.properties.empty()) {
            identity += ']';
        }

        blocks["identities"].push_back(identity);
        blocks["states"].push_back({0, 0, 0, 0, true, json::array(), 0, 0, 0});
    }

    return blocks;
}

json synthetic_entities(std::int32_t protocol = 772, std::string_view release = "1.21.8") {
    json entities{
        {"format", 1},
        {"release", "1.21.8"},
        {"protocol", 772},
        {"runtime_sha256", m1tmc::geometry_runtime_sha256},
        {"dimensions", json::object()}
    };
    entities["release"] = release;
    entities["protocol"] = protocol;

    for (std::int32_t id = 0; const auto name = m1tmc::get_entity_type_name(protocol, id); ++id) {
        entities["dimensions"][*name] = {1, 1};
    }

    return entities;
}

void save(const std::filesystem::path& path, std::string_view text) {
    const auto result = m1tmc::atomic_save(path, text);

    require(result.has_value(), "Write synthetic test data.");
}

json synthetic_reference(int protocol, std::string_view release) {
    const auto pins = json::parse(m1tmc::protocol_data::ENTITY_REFERENCE_SOURCES);
    const auto& pin = pins.at("releases").at(release);
    json report{
        {"format", 3},
        {"release", release},
        {"protocol", protocol},
        {"runtime_sha256", pin.at("runtime_sha256")},
        {"dimensions", json::object()}
    };
    auto& provenance = report["provenance"];

    for (const auto key : {"client_sha1", "runtime_sha256", "server_sha1", "mappings_sha1"}) {
        provenance[key] = pin.at(key);
    }

    provenance["release"] = release;
    provenance["protocol"] = protocol;
    provenance["metadata_sha1"] = pin.at("metadata_sha1").front();

    for (const auto name : m1tmc::get_entity_type_names(protocol)) {
        report["dimensions"][name] = {1.125, 1.75};
    }

    return report;
}

void verify_reference_targeting() {
    m1tmc::EntityRecord record;
    record.protocol = 772;
    record.type_name = "player";
    record.pose = m1tmc::EntityPose{5, 12};
    const auto crouching = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        crouching &&
        crouching->width == 1.125 &&
        crouching->height == 1.5 &&
        crouching->adjusted &&
        crouching->targetable &&
        crouching->evidence.find("pose packet #12") != std::string::npos,
        "Pose adjustment and evidence must use the independent reference width."
    );

    auto world = m1tmc::test::target::air_world(0, 1);
    world->release = "1.21.8";
    auto input = m1tmc::test::target::ray(world);
    input.client_camera = m1tmc::ClientCamera{{0.5, 1.25, 0.5}, {1, 0, 0}};
    input.entities_only = true;
    input.observed.reference_release = "1.21.8";
    auto entity = *input.observed.player;
    entity.id = 43;
    entity.lifetime = 2;
    entity.position->x = 5;
    entity.geometry_supported = true;
    entity.dimensions = std::array<double, 2>{crouching->width, crouching->height};
    input.observed.entities.push_back(entity);
    const auto result = m1tmc::target_observed_world(input, 16);

    require(
        result.selectable &&
        result.entities_tested == 1 &&
        result.intersections.front().shape_verified,
        "Standalone entity reference measurements must enable targeting with observed air and no detailed terrain geometry."
    );

    record.observations["Scale"].value = "2";
    const auto scaled = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        scaled &&
        scaled->width == 2.25 &&
        scaled->height == 3 &&
        scaled->scale == 2,
        "Observed scale must apply to verified pose-adjusted bounds."
    );

    record.observations["Scale"].stale = true;
    const auto stale = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        stale &&
        stale->height == 1.5 &&
        !stale->targetable,
        "Stale scale must not establish a targetable hitbox."
    );

    record.pose.reset();
    record.observations.clear();
    record.type_name = "slime";
    record.observations["Metadata: size"].value = "4";
    record.observations["Scale"].value = "2";
    const auto slime = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        slime &&
        slime->width == 9 &&
        slime->height == 14 &&
        slime->adjusted,
        "Slime size and scale must adjust the verified synthetic bounds."
    );

    record.type_name = "armor_stand";
    record.observations["Metadata: client_flags"].value = "16";
    const auto marker = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        marker &&
        marker->width == 0 &&
        marker->height == 0,
        "Marker armor stands must keep their zero-sized bounds."
    );

    record.type_name = "interaction";
    record.observations.clear();
    record.observations["Metadata: width"].value = "2.25";
    record.observations["Metadata: height"].value = "0.75";
    const auto interaction = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(
        interaction &&
        interaction->width == 2.25 &&
        interaction->height == 0.75,
        "Interaction bounds must use observed dimensions with a compatible reference."
    );

    record.observations["Metadata: width"].value = "2.25e0";
    record.observations["Metadata: height"].value = "-0";
    const auto exponent_dimensions = m1tmc::observed_entity_geometry(record, "1.21.8");

    require(exponent_dimensions && exponent_dimensions->targetable && exponent_dimensions->width == 2.25 && exponent_dimensions->height == 0, "Observed dimensions must support exponent notation and zero.");

    for (const auto text : {"", ".", "2tail", "2e+", "1,5", "nan", "inf", "1e9999", "1e-9999"}) {
        record.observations["Metadata: width"].value = text;
        const auto invalid = m1tmc::observed_entity_geometry(record, "1.21.8");

        require(invalid && !invalid->targetable, "Malformed, partial, nonfinite and out-of-range dimension observations must withhold targeting.");
    }

    record.observations.clear();

    for (const auto text : {"6.25e-2", "1.6e1", "1.0000000000000002"}) {
        record.observations["Scale"].value = text;

        require(m1tmc::observed_entity_scale(record).has_value(), "Scale must accept exact boundaries and full double precision.");
    }

    require(m1tmc::observed_entity_scale(record) == 0x1.0000000000001p0, "Scale parsing must retain the next representable double above one.");

    for (const auto text : {"0.06249999999999999", "16.000000000000004", "-0", "2tail", "2e-", "+2", "nan", "inf", "1e9999", "1e-9999"}) {
        record.observations["Scale"].value = text;
        const auto invalid = m1tmc::observed_entity_geometry(record, "1.21.8");

        require(!m1tmc::observed_entity_scale(record) && invalid && !invalid->targetable, "Invalid scale must preserve the existing bounds and prevent targeting.");
    }
}

void verify_independent_references(const std::filesystem::path& directory) {
    using namespace m1tmc;

    const auto extractor = protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256;
    const auto release = "1.21.8";
    const auto file = directory / "report.json";
    const auto cache_file = data_directory() / "entity-references" / "1.21.8.json";

    require(!local_entity_reference(772, release) && !reload_local_entity_reference(772, release), "A missing reference cache must remain unavailable.");
    require(!get_entity_type_dimensions(772, "player", release) && !get_entity_type_dimensions(772, "item"), "Missing geometry must remain unavailable for exact and unspecified releases.");

    const std::optional<std::array<double, 2>> measurement = std::array{1.125, 1.75};
    auto report = synthetic_reference(772, release);
    report["eye_height_version"] = 1;
    auto& eyes = report["eye_heights"];
    eyes["player"]["adult"]["2"] = {0.2, false};
    eyes["sheep"]["adult"]["0"] = {1.235, true};
    eyes["sheep"]["baby"]["0"] = {0.6175, true};
    eyes["item_frame"]["adult"]["0"] = {0, false};
    eyes["salmon"]["reference"] = {0.26, true};
    eyes["salmon"]["variant_serializer"] = "int";
    eyes["salmon"]["variants"]["0"]["0"] = {0.13, true};

    const auto text = report.dump();
    save(file, text);

    require(publish_local_entity_reference(file, extractor).has_value(), "Publish independently of detailed geometry.");

    const auto loaded = reload_local_entity_reference(772, release);

    require(
        loaded &&
        (*loaded)->version.matches(772, release) &&
        (*loaded)->extractor_sha256 == extractor &&
        local_entity_reference(772, release) == *loaded,
        "Load the published immutable snapshot and reuse it on subsequent reads."
    );
    require(!available_local_geometry(772, release) && get_entity_type_dimensions(772, "player", release) == measurement, "Standalone references must be used without blocks.");
    require(
        !local_entity_reference(771, release) &&
        !local_entity_reference(772, "1.21.7") &&
        !get_entity_type_dimensions(771, "player", release) &&
        get_entity_type_dimensions(772, "player", "1.21.7") != measurement,
        "Protocols and releases sharing a protocol must retain exact identity."
    );
    require(!get_entity_type_dimensions(772, "item") && !get_entity_type_dimensions(772, "player"), "One local release must not establish cross-release agreement.");
    require(
        !publish_prepared_entity_reference(file, 772, "1.21.7") &&
        !local_entity_reference(772, "1.21.7") &&
        local_entity_reference(772, release) == *loaded,
        "A valid report from another release sharing the protocol must not be published for the pending request."
    );

    verify_reference_targeting();

    EntityRecord record;
    record.protocol = 772;
    record.type_name = "player";
    record.pose = EntityPose{2, 1};
    record.observations["Scale"].value = "3";
    const auto sleeping = observed_eye_height(record, release);
    require(sleeping && sleeping->height == 0.2f, "A fixed sleeping eye must retain the runtime height at nondefault scale.");

    record.type_name = "item_frame";
    record.pose.reset();
    const auto hanging = observed_eye_height(record, release);
    require(hanging && hanging->height == 0, "A measured zero offset is a valid hanging viewpoint.");

    record.type_name = "sheep";
    record.observations["Metadata: baby"].value = "true";
    const auto young = observed_eye_height(record, release);
    require(young && young->height == 0.6175f * 3 && !observed_eye_height(record, "1.21.7"), "Use the measured baby offset and observed scale only for the matching release.");

    record.observations["Metadata: baby"].stale = true;
    require(!observed_eye_height(record, release), "A stale age must withhold the runtime eye.");

    record.type_name = "salmon";
    record.observations.clear();
    auto& variant = record.observations["Metadata: type"];
    variant.value = "0";
    variant.serializer = "int";
    const auto small = observed_eye_height(record, release);
    require(small && small->height == 0.13f, "Use the eye for the observed salmon variant.");

    variant.serializer = "string";
    const auto reference = observed_eye_height(record, release);
    require(reference && reference->height == 0.26f && reference->evidence.contains("estimate"), "A mismatched variant serializer must select the reference estimate.");

    record.observation_gaps["attributes"] = 2;
    require(!observed_eye_height(record, release), "A lost scale update must withhold a scalable eye.");
    record.observations["Scale"].sequence = 3;
    record.observations["Scale"].value = "2";
    const auto restored = observed_eye_height(record, release);
    require(restored && restored->height == 0.26f * 2, "A later scale update restores the reference estimate.");

    const auto reject = [&](std::string_view invalid, std::string_view producer) {
        save(file, invalid);

        require(!publish_local_entity_reference(file, producer) && local_entity_reference(772, release) == *loaded, "An invalid report must leave the published snapshot intact.");
    };
    reject(text, "obsolete-extractor");
    reject(text.substr(0, text.size() / 2), extractor);
    reject(std::string(MAXIMUM_ENTITY_GEOMETRY_BYTES + 1, ' '), extractor);
    auto duplicate = text;
    duplicate.insert(duplicate.find("\"player\":"), "\"player\":[1,1],");
    reject(duplicate, extractor);

    for (const auto key : {"client_sha1", "runtime_sha256", "server_sha1", "metadata_sha1", "mappings_sha1"}) {
        auto invalid = report;
        invalid["provenance"][key] = std::string(invalid["provenance"][key].get<std::string>().size(), '0');
        reject(invalid.dump(), extractor);
    }

    for (const auto& value : {json{1, 129}, json{-1, 1}, json{1, "NaN"}, json{1, nullptr}, json{true, 1}, json{1}}) {
        auto invalid = report;
        invalid["dimensions"]["player"] = value;
        reject(invalid.dump(), extractor);
    }

    auto invalid = report;
    invalid["dimensions"].erase("player");
    reject(invalid.dump(), extractor);
    invalid["dimensions"]["invented_entity"] = {1, 1};
    reject(invalid.dump(), extractor);
    invalid = report;
    invalid["protocol"] = 771;
    reject(invalid.dump(), extractor);
    invalid["protocol"] = 4294968068ULL;
    reject(invalid.dump(), extractor);
    invalid = report;
    invalid["release"] = "1.21.7";
    reject(invalid.dump(), extractor);
    invalid = report;
    invalid["dimensions"]["player"] = json::parse("[[[[[[[[[[1]]]]]]]]]]");
    reject(invalid.dump(), extractor);
    save(file, text);
    save(cache_file.string() + ".partial", "{");
    auto reader = std::async(std::launch::async, [&] {
        for (int check = 0; check < 50; ++check) {
            require(get_entity_type_dimensions(772, "player", release) == measurement, "Concurrent readers must see complete snapshots during publication.");
        }
    });

    require(publish_local_entity_reference(file, extractor).has_value(), "Replace the published cache atomically.");

    reader.get();
    const auto published = geometry_data::read_file(cache_file, MAXIMUM_ENTITY_GEOMETRY_BYTES);
    auto corrupted = json::parse(published);
    corrupted["report"]["dimensions"]["player"] = {2, 2};
    save(cache_file, corrupted.dump());

    require(!reload_local_entity_reference(772, release) && !get_entity_type_dimensions(772, "player", release), "A corrupted cache must leave dimensions unavailable after reload.");

    save(cache_file, published.substr(0, published.size() / 2));

    require(!reload_local_entity_reference(772, release), "A truncated published file must be rejected.");

    corrupted = json::parse(published);
    corrupted["extractor_sha256"] = "stale";
    save(cache_file, corrupted.dump());

    require(!reload_local_entity_reference(772, release), "An obsolete extractor must invalidate the published cache.");

    save(cache_file, published);

    require(reload_local_entity_reference(772, release).has_value(), "A complete cache can be reopened after rejection.");

    auto historical = synthetic_reference(47, "1.8.9");

    for (const auto name : {"EntityHorse", "Fishing Float", "Mob", "Monster", "ThrownEgg"}) {
        historical["dimensions"].erase(name);
    }

    save(file, historical.dump());

    require(
        publish_local_entity_reference(file, extractor).has_value() &&
        get_entity_type_dimensions(47, "Creeper", "1.8.9") == measurement &&
        !get_entity_type_dimensions(47, "EntityHorse", "1.8.9"),
        "Historical measurements must retain case-sensitive names and documented gaps."
    );

    m1tmc::EntityRecord rabbit;
    rabbit.protocol = 47;
    rabbit.type_name = "Rabbit";
    rabbit.observations["Metadata: baby"].value = "true";
    const auto baby = observed_entity_geometry(rabbit, "1.8.9");

    require(
        baby &&
        baby->adjusted &&
        std::abs(baby->width - 1.125 * 0.4) < 1e-6,
        "Historical baby size must adjust the matching local reference."
    );

    historical["dimensions"].erase("Creeper");
    save(file, historical.dump());

    require(!publish_local_entity_reference(file, extractor), "A smaller historical subset must be rejected.");
}

void verify_publication_race(const std::filesystem::path& directory) {
    using namespace std::chrono_literals;

    const auto root = m1tmc::local_geometry_directory();
    const auto previous = m1tmc::geometry_data::read_file(root / "current", 80);
    const auto retained = m1tmc::local_geometry();
    const m1tmc::GeometryDatasetVersion expected{772, "1.21.8"};
    std::stop_source cancellation;
    auto importing = std::async(std::launch::async, [&] {
        return m1tmc::import_local_geometry(directory, expected, cancellation.get_token());
    });

    std::filesystem::path candidate;
    bool stopped_before_files_ready = false;

    while (candidate.empty() && importing.wait_for(0s) != std::future_status::ready) {
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            const auto name = entry.path().filename().string();

            if (name.starts_with("1.21.8-") && name != previous) {
                candidate = entry.path();
                cancellation.request_stop();
                stopped_before_files_ready = !std::filesystem::exists(candidate / "EntityGeometry772.json");
                break;
            }
        }

        std::this_thread::yield();
    }

    const auto result = importing.get();
    const auto current = m1tmc::geometry_data::read_file(root / "current", 80);

    if (result) {
        require(!stopped_before_files_ready, "Stopping before the staged files are complete must prevent publication.");
        require(current != previous && m1tmc::read_local_geometry(root / current).has_value(), "If publication wins the race, the pointer must name a complete validated generation.");
    } else {
        require(result.error().find("cancelled") != std::string::npos, "A stop request during valid publication must report cancellation.");
        require(!candidate.empty() && !std::filesystem::exists(candidate), "A cancelled import must clean the observed in-progress generation.");
        require(current == previous && m1tmc::local_geometry() == retained, "Cancellation during staging must preserve the previous pointer and snapshot.");
    }
}

void verify_geometry_import(const std::filesystem::path& directory) {
    require(!m1tmc::local_geometry(), "No geometry must be loaded for a new user.");
    require(!m1tmc::read_local_geometry(directory), "Absent files must fail explicitly.");

    const auto blocks = synthetic_blocks();
    const auto entities = synthetic_entities();
    const auto compressed = gzip(blocks.dump());
    const auto block_path = directory / "WorldGeometry772.json.gz";
    const auto entity_path = directory / "EntityGeometry772.json";
    save(block_path, compressed);
    save(entity_path, entities.dump());

    const auto older = m1tmc::read_local_geometry(directory);
    require(older && !(*older)->eye_heights, "A dimension-only generation must remain readable and eligible for an upgrade.");
    auto extended = entities;
    extended["eye_height_version"] = 1;
    extended["eye_heights"]["player"]["adult"]["0"] = {129, true};
    save(entity_path, extended.dump());
    const auto malformed = m1tmc::read_local_geometry(directory);
    require(malformed && !(*malformed)->eye_heights && (*malformed)->entities == (*older)->entities, "An invalid optional eye measurement must preserve validated dimensions and terrain.");
    extended["eye_height_version"] = 2;
    extended["eye_heights"]["player"]["adult"]["0"] = {1.62, true};
    save(entity_path, extended.dump());
    const auto unknown = m1tmc::read_local_geometry(directory);
    require(unknown && !(*unknown)->eye_heights && (*unknown)->blocks->version.matches(772, "1.21.8"), "An unknown eye schema must leave the terrain available without admitting its eye values.");
    save(entity_path, entities.dump());
    require(m1tmc::import_local_geometry(directory).has_value(), "Valid data must publish as a complete pair.");

    verify_publication_race(directory);

    const auto retained = m1tmc::local_geometry();
    const auto root = m1tmc::local_geometry_directory();
    const auto generation = m1tmc::geometry_data::read_file(root / "current", 80);
    const auto count = std::distance(std::filesystem::directory_iterator(root), std::filesystem::directory_iterator{});

    std::stop_source cancelled;
    cancelled.request_stop();
    const m1tmc::GeometryDatasetVersion expected{772, "1.21.8"};

    require(!m1tmc::import_local_geometry(directory, expected, cancelled.get_token()), "Cancellation before pointer publication must discard the staged generation.");
    require(!m1tmc::import_local_geometry(directory, m1tmc::GeometryDatasetVersion{772, "1.21.7"}), "A prepared dataset for a different requested release must be rejected.");
    require(m1tmc::geometry_data::read_file(root / "current", 80) == generation, "A cancelled import must preserve the previous generation on disk.");
    require(std::distance(std::filesystem::directory_iterator(root), std::filesystem::directory_iterator{}) == count, "Cancelled publication must clean its candidate generation.");
    require(m1tmc::local_geometry() == retained, "A cancelled import must preserve the valid in-memory dataset.");

    require(m1tmc::get_entity_type_dimensions(772, "player", "1.21.8") == std::array{1.0, 1.0}, "Matching detailed geometry must take priority over the standalone cache.");
    require(
        retained &&
        retained->blocks->version.matches(772, "1.21.8") &&
        retained->blocks->states.size() == blocks["states"].size(),
        "Publication must expose both exact-release tables."
    );

    for (const auto release : {"1.21.7", "1.21.9", "unknown"}) {
        require(!m1tmc::load_local_block_geometry(772, release) && !m1tmc::get_entity_type_dimensions(772, "player", release), "Detailed shapes and entity dimensions must stay with their exact release.");
    }

    const auto reference = directory / "reference.json";
    save(reference, synthetic_reference(772, "1.21.7").dump());

    require(
        m1tmc::publish_local_entity_reference(reference, m1tmc::protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256).has_value() &&
        m1tmc::get_entity_type_dimensions(772, "player", "1.21.7") == std::array{1.125, 1.75} &&
        !m1tmc::get_entity_type_dimensions(772, "player"),
        "Matching standalone tables must not hide a different authoritative detailed measurement for one release."
    );

    const auto reject_blocks = [&](json invalid) {
        save(block_path, gzip(invalid.dump()));

        require(!m1tmc::import_local_geometry(directory), "Invalid block geometry must be rejected before publication.");
        require(m1tmc::local_geometry() == retained, "Rejected imports must preserve the active snapshot.");
    };

    for (const auto& [field, value] : std::vector<std::pair<std::string, json>>{
        {"format", 1},
        {"format", 2.0},
        {"release", "1.21.7"},
        {"protocol", 771},
        {"protocol", 4294968068ULL},
        {"runtime_sha256", "incorrect"},
        {"runtime_sha256", nullptr},
        {"runtime_sha256", 1}
    }) {
        auto invalid = blocks;
        invalid[field] = value;
        reject_blocks(std::move(invalid));
    }

    auto invalid = blocks;
    std::swap(invalid["identities"][0], invalid["identities"][1]);
    reject_blocks(std::move(invalid));

    for (const auto& [field, value] : std::vector<std::pair<int, json>>{
        {0, -2},
        {1, 1},
        {2, 0.5},
        {3, 4},
        {4, 1},
        {5, {0, 0}},
        {5, {0.1, 0, 0}},
        {6, 3},
        {7, 1.1},
        {7, "nan"},
        {8, -1}
    }) {
        invalid = blocks;
        invalid["states"][0][field] = value;
        reject_blocks(std::move(invalid));
    }

    invalid = blocks;
    invalid["shapes"][0][0] = {1, 0, 0, 0, 1, 1};
    reject_blocks(std::move(invalid));
    invalid = blocks;
    invalid["shapes"][0] = std::vector<json>(129, json::array({0, 0, 0, 1, 1, 1}));
    reject_blocks(std::move(invalid));

    for (const auto& text : {
        compressed.substr(0, compressed.size() - 1),
        compressed + "trailing",
        std::string(m1tmc::MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES + 1, 'x'),
        gzip(std::string(m1tmc::MAXIMUM_BLOCK_GEOMETRY_TEXT_BYTES + 1, ' ')),
        gzip(std::string(32, '[') + "0" + std::string(32, ']'))
    }) {
        save(block_path, text);

        require(!m1tmc::read_local_geometry(directory), "Truncated, trailing, oversized and deeply nested inputs must fail safely.");
    }

    save(block_path, compressed);

    for (const auto& [field, value] : std::vector<std::pair<std::string, json>>{
        {"format", 2},
        {"release", "1.21.7"},
        {"protocol", 773},
        {"runtime_sha256", "incorrect"},
        {"runtime_sha256", nullptr},
        {"runtime_sha256", 1},
        {"dimensions", json::array()}
    }) {
        auto broken = entities;
        broken[field] = value;
        save(entity_path, broken.dump());

        require(!m1tmc::read_local_geometry(directory), "Mismatched entity metadata must fail validation.");
    }

    for (const auto& value : std::vector<json>{{-1, 1}, {1, 129}, {1}, {1, "nan"}}) {
        auto broken = entities;
        broken["dimensions"]["player"] = value;
        save(entity_path, broken.dump());

        require(!m1tmc::read_local_geometry(directory), "Malformed entity dimensions must be rejected.");
    }

    auto broken = entities;
    broken["dimensions"].erase("player");
    broken["dimensions"]["invented_entity"] = {1, 1};
    save(entity_path, broken.dump());

    require(!m1tmc::read_local_geometry(directory), "Entity identities must match the complete registry.");

    save(entity_path, std::string(m1tmc::MAXIMUM_ENTITY_GEOMETRY_BYTES + 1, ' '));

    require(!m1tmc::read_local_geometry(directory), "Oversized entity geometry must be rejected before parsing.");

    save(entity_path, entities.dump());
    std::vector<std::future<void>> readers;

    for (int thread = 0; thread < 4; ++thread) {
        readers.push_back(std::async(std::launch::async, [] {
            for (int call = 0; call < 1000; ++call) {
                require(m1tmc::load_local_block_geometry(772, "1.21.8") && m1tmc::get_entity_type_dimensions(772, "player", "1.21.8"), "Concurrent readers must see valid snapshots.");
            }
        }));
    }

    require(m1tmc::reload_local_geometry().has_value(), "An explicit reload must validate the published pair.");

    for (auto& reader : readers) {
        reader.get();
    }

    require(retained->blocks->version.matches(772, "1.21.8") && retained->blocks->states.size() == blocks["states"].size(), "Retained API handles must outlive reloads.");

    const auto current = m1tmc::local_geometry();
    save(m1tmc::local_geometry_directory() / "current", "../elsewhere");

    require(m1tmc::local_geometry() == current, "Ordinary reads must not reparse changed files.");
    require(!m1tmc::reload_local_geometry() && m1tmc::local_geometry() == current, "Invalid refresh must retain the validated snapshot.");
}

void verify_multiple_releases(const std::filesystem::path& directory) {
    require(
        !m1tmc::get_entity_type_name(110, 0) &&
        m1tmc::get_entity_type_name(110, 50) == "Creeper" &&
        !m1tmc::get_entity_type_dimensions(110, "player", "1.9.3") &&
        !m1tmc::get_entity_type_dimensions(110, "player", "1.9.4"),
        "Sparse legacy identities must not invent index zero or borrow another release's entity geometry."
    );

    for (const auto& [protocol, release] : std::vector<std::pair<int, std::string>>{{4, "1.7.2"}, {5, "1.7.10"}, {47, "1.8.9"}}) {
        require(m1tmc::get_entity_type_name(protocol, 50) == "Creeper" && !m1tmc::get_entity_type_dimensions(protocol, "player", release), "Verified legacy entity identities must remain independent of unavailable exact-release hitboxes.");
    }

    std::shared_ptr<const m1tmc::LocalGeometry> previous;

    for (const auto& [protocol, release] : std::vector<std::pair<int, std::string>>{
        {393, "1.13"},
        {485, "1.14.2"},
        {754, "1.16.4"},
        {754, "1.16.5"},
        {772, "1.21.7"},
        {769, "1.21.4"},
        {776, "26.2"},
        {777, "26.3"},
        {757, "1.18"},
        {766, "1.20.5"},
        {768, "1.21.3"}
    }) {
        auto blocks = synthetic_blocks(protocol, release);
        auto entities = synthetic_entities(protocol, release);
        json provenance{
            {"release", release},
            {"protocol", protocol},
            {"server_sha1", std::string(40, 'a')},
            {"mappings_sha1", std::string(40, 'b')},
            {"metadata_sha1", std::string(40, 'c')},
            {"runtime_sha256", std::string(64, 'd')}
        };
        blocks["format"] = 3;
        entities["format"] = 2;
        blocks["runtime_sha256"] = entities["runtime_sha256"] = provenance["runtime_sha256"];
        blocks["provenance"] = entities["provenance"] = provenance;
        save(directory / "WorldGeometry.json.gz", gzip(blocks.dump()));
        save(directory / "EntityGeometry.json", entities.dump());

        require(m1tmc::import_local_geometry(directory).has_value(), "A release-aware dataset must publish independently.");

        const auto loaded = m1tmc::local_geometry(protocol, release);

        require(
            loaded &&
            loaded->blocks->version.release == release &&
            m1tmc::get_entity_type_dimensions(protocol, "player", release),
            "Block and entity lookups must select the exact dataset."
        );
        require(m1tmc::reload_local_geometry(protocol, release).has_value(), "Versioned cache entries must reload independently.");
        require(!m1tmc::local_geometry(protocol, "") && !m1tmc::get_entity_type_dimensions(protocol, "invented_entity"), "Protocol-only requests must not choose a geometry release.");

        entities["provenance"]["runtime_sha256"] = std::string(64, 'e');
        save(directory / "EntityGeometry.json", entities.dump());

        require(!m1tmc::import_local_geometry(directory) && m1tmc::local_geometry(protocol, release), "Mismatched provenance must preserve the usable release dataset.");

        if (previous) {
            require(m1tmc::local_geometry(previous->blocks->version.protocol, previous->blocks->version.release) == previous, "Publishing a different release must preserve existing snapshots.");
        }

        previous = m1tmc::local_geometry(protocol, release);
    }
}

void verify_legacy_geometry(const std::filesystem::path& directory) {
    require(
        m1tmc::get_entity_type_registry(47).at(50) == "Creeper" &&
        m1tmc::get_entity_type_name(47, 10) == "Arrow" &&
        m1tmc::get_entity_type_name(47, 10, true, 0) == "MinecartRideable",
        "Sparse mob IDs and object-spawn IDs must remain distinct authoritative registries."
    );

    for (const auto& [protocol, release] : std::vector<std::pair<int, std::string>>{{4, "1.7.2"}, {5, "1.7.10"}, {47, "1.8.9"}, {340, "1.12.2"}}) {
        auto blocks = synthetic_blocks(protocol, release);
        json provenance{
            {"release", release},
            {"protocol", protocol},
            {"server_sha1", std::string(40, 'a')},
            {"mappings_sha1", std::string(40, 'b')},
            {"metadata_sha1", std::string(40, 'c')},
            {"runtime_sha256", std::string(64, 'd')},
            {"client_sha1", std::string(40, 'e')}
        };
        blocks["format"] = 4;
        blocks["runtime_sha256"] = provenance["runtime_sha256"];
        blocks["provenance"] = provenance;
        blocks["models"] = std::vector<json>(blocks["states"].size(), nullptr);

        if (protocol < 47) {
            blocks["visuals"] = std::vector<json>(blocks["states"].size(), nullptr);
            blocks["visuals"][16] = json::array({0, false, std::vector<std::string>(6, "minecraft:blocks/stone")});
            blocks["visuals"][17] = json::array({0, true, std::vector<std::string>(6, "minecraft:blocks/stone")});
        } else {
            blocks["models"][16] = "minecraft:stone#normal";
            blocks["models"][17] = "minecraft:granite#normal";
        }

        const auto creeper = protocol <= 47 ? "Creeper" : "creeper";
        json entities{
            {"format", 3},
            {"release", release},
            {"protocol", protocol},
            {"runtime_sha256", provenance["runtime_sha256"]},
            {"provenance", provenance},
            {"dimensions", {{creeper, {0.6, 1.7}}}}
        };
        const auto save_pair = [&] {
            save(directory / "WorldGeometry.json.gz", gzip(blocks.dump()));
            save(directory / "EntityGeometry.json", entities.dump());
        };
        save_pair();

        require(m1tmc::import_local_geometry(directory).has_value(), "A sparse partial entity dataset must not block verified legacy block metadata.");

        auto geometry = m1tmc::local_geometry(protocol, release);

        require(
            geometry &&
            (protocol < 47 ? geometry->blocks->visuals[16]->crossed != geometry->blocks->visuals[17]->crossed : geometry->blocks->model_locations[16] != geometry->blocks->model_locations[17]) &&
            m1tmc::get_entity_type_dimensions(protocol, creeper, release) &&
            !m1tmc::get_entity_type_dimensions(protocol, "player", release),
            "Adjacent metadata slots must keep separate model identities; absent dimensions must remain unknown."
        );

        entities["dimensions"] = json::object();
        save_pair();

        require(m1tmc::import_local_geometry(directory).has_value() && m1tmc::local_geometry(protocol, release)->entities.empty(), "Block geometry must publish even when no trustworthy entity dimensions are available.");

        if (protocol < 47) {
            const auto valid = blocks["visuals"][16];

            for (const auto& visual : std::vector<json>{
                json::array({1, false, valid[2]}),
                json::array({0, 1, valid[2]}),
                json::array({0, false, {"minecraft:blocks/stone"}}),
                json::array({0, false, std::vector<std::string>(6, "minecraft:blocks/../stone")})
            }) {
                blocks["visuals"][16] = visual;
                save_pair();

                require(!m1tmc::import_local_geometry(directory), "Invalid primitive references and texture paths must be rejected.");
            }

            blocks["visuals"][16] = valid;
            const auto* identities = m1tmc::builtin_block_states()->states(protocol, release);
            const auto unknown = std::find_if(identities->begin(), identities->end(), [](const auto& state) {
                return state.name.empty();
            });

            require(unknown != identities->end(), "The legacy mapping must retain unknown numeric states.");

            const auto unknown_slot = std::distance(identities->begin(), unknown);
            blocks["visuals"][unknown_slot] = valid;
            save_pair();

            require(!m1tmc::import_local_geometry(directory), "Unknown numeric identities cannot acquire invented visual geometry.");

            blocks["visuals"][unknown_slot] = nullptr;
            blocks["models"][16] = "minecraft:stone#normal";
            save_pair();

            require(!m1tmc::import_local_geometry(directory), "Code-defined releases cannot silently substitute JSON model references.");

            blocks["models"][16] = nullptr;
        }

        for (const auto& location : std::vector<json>{"minecraft:../stone#normal", "minecraft:stone", "minecraft:stone#", 7}) {
            blocks["models"][16] = location;
            save_pair();

            require(!m1tmc::import_local_geometry(directory), "Malformed model identities must never replace validated numeric geometry.");
        }

        blocks["models"][16] = protocol < 47 ? json(nullptr) : json("minecraft:stone#normal");
        entities["dimensions"]["invented_entity"] = {1, 1};
        save_pair();

        require(!m1tmc::import_local_geometry(directory), "Partial dimensions must still reject identities outside the verified registries.");

        entities["dimensions"] = json::object();
        blocks["provenance"]["client_sha1"] = std::string(40, 'f');
        save_pair();

        require(!m1tmc::import_local_geometry(directory), "Block and entity provenance must identify the same exact client artifact.");
        require(!m1tmc::local_geometry(protocol, "") && !m1tmc::local_geometry(protocol, release + "-wrong"), "Numeric geometry must retain exact-release ambiguity and reject adjacent release substitution.");
    }
}

void verify_historical_flattened_geometry(const std::filesystem::path& directory) {
    auto blocks = synthetic_blocks(404, "1.13.2");
    const json provenance{
        {"release", "1.13.2"},
        {"protocol", 404},
        {"server_sha1", std::string(40, 'a')},
        {"mappings_sha1", std::string(40, 'b')},
        {"metadata_sha1", std::string(40, 'c')},
        {"runtime_sha256", std::string(64, 'd')},
        {"client_sha1", std::string(40, 'e')}
    };
    blocks["format"] = 3;
    blocks["runtime_sha256"] = provenance["runtime_sha256"];
    blocks["provenance"] = provenance;
    json entities{
        {"format", 3},
        {"release", "1.13.2"},
        {"protocol", 404},
        {"runtime_sha256", provenance["runtime_sha256"]},
        {"provenance", provenance},
        {"dimensions", {{"creeper", {0.6, 1.7}}}}
    };
    const auto save_pair = [&] {
        save(directory / "WorldGeometry.json.gz", gzip(blocks.dump()));
        save(directory / "EntityGeometry.json", entities.dump());
    };
    save_pair();
    const auto release_cache = m1tmc::local_geometry_directory() / "releases/1.13.2";
    const auto generation = "1.13.2-fixture";
    m1tmc::create_private_directory(release_cache);
    std::filesystem::create_directory(release_cache / generation);

    for (const auto name : {"WorldGeometry.json.gz", "EntityGeometry.json"}) {
        std::filesystem::copy_file(directory / name, release_cache / generation / name);
    }

    save(release_cache / "current", generation);

    require(!m1tmc::available_block_geometry(404, "1.13.2"), "An available-only lookup must leave the disk cache cold.");

    auto first_load = std::async(std::launch::async, [] {
        return m1tmc::load_local_block_geometry(404, "1.13.2");
    });
    const auto loaded = m1tmc::load_local_block_geometry(404, "1.13.2");

    require(
        loaded &&
        first_load.get() == loaded &&
        m1tmc::available_block_geometry(404, "1.13.2") == loaded,
        "Concurrent on-demand lookups must share the validated disk snapshot with available-only readers."
    );
    require(m1tmc::import_local_geometry(directory).has_value(), "Flattened states must support historical artifact identity and partial reference dimensions.");

    const auto retained = m1tmc::local_geometry(404, "1.13.2");

    require(
        retained &&
        retained->blocks->model_locations.empty() &&
        retained->blocks->visuals.empty() &&
        retained->blocks->client_sha1 == provenance["client_sha1"].get<std::string>() &&
        retained->entities.size() == 1 &&
        !m1tmc::get_entity_type_dimensions(404, "player", "1.13.2"),
        "Historical identity must not turn flattened IDs into numeric metadata or invent missing dimensions."
    );

    entities["format"] = 2;
    save_pair();

    require(!m1tmc::import_local_geometry(directory), "Partial historical dimensions must declare their own availability.");

    entities["format"] = 3;
    entities["provenance"]["client_sha1"] = std::string(40, 'f');
    save_pair();

    require(!m1tmc::import_local_geometry(directory) && m1tmc::local_geometry(404, "1.13.2") == retained, "Mismatched artifact identity must preserve the previous validated dataset.");

    entities["provenance"] = provenance;
    blocks["provenance"]["client_sha1"] = "invalid";
    save_pair();

    require(!m1tmc::import_local_geometry(directory), "Flattened historical client checksums must pass the same validation as numeric releases.");
}

}

int main() {
    const auto temporary = m1tmc::test::temporary_directory("m1tmc-local-geometry-");
#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", temporary.string().c_str());
#else
    setenv("XDG_DATA_HOME", temporary.c_str(), 1);
#endif
    try {
        verify_independent_references(temporary / "references");
        verify_geometry_import(temporary / "synthetic");
        verify_multiple_releases(temporary / "multiple");
        verify_legacy_geometry(temporary / "legacy");
        verify_historical_flattened_geometry(temporary / "historical");

        std::filesystem::remove_all(temporary);
    } catch (...) {
        std::filesystem::remove_all(temporary);
        throw;
    }
}
