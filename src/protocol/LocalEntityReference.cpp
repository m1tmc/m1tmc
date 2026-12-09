// SPDX-License-Identifier: MPL-2.0

#include "protocol/LocalEntityReference.hpp"

#include "EntityReferenceSources.hpp"
#include "codec/Hex.hpp"
#include "crypto/Crypto.hpp"
#include "platform/Files.hpp"
#include "protocol/EntityType.hpp"

#include <algorithm>
#include <mutex>
#include <span>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace m1tmc {

namespace {

using nlohmann::json;
using std::filesystem::path;
using Snapshot = std::shared_ptr<const LocalEntityReference>;

constexpr auto exact_release_required = "An exact supported Minecraft release and protocol are required.";

enum class CacheRead { FirstLookup, RetryMissing, Reload };

struct ReferenceCache {
    std::mutex mutex;
    std::map<path, Snapshot> entries;
};

ReferenceCache& cache() {
    static ReferenceCache value;

    return value;
}

const json& source_pins() {
    static const auto pins = json::parse(protocol_data::ENTITY_REFERENCE_SOURCES).at("releases");

    return pins;
}

const json& release_pin(std::string_view release, std::int64_t protocol) {
    const auto entry = source_pins().find(release);

    if (entry == source_pins().end() || entry->at("protocol").get<std::int64_t>() != protocol) {
        throw std::runtime_error(exact_release_required);
    }

    const auto* definition = get_protocol_definition(static_cast<std::int32_t>(protocol));

    if (
        !definition ||
        std::ranges::find(definition->minecraft_releases, release) == definition->minecraft_releases.end()
    ) {
        throw std::runtime_error(exact_release_required);
    }

    return *entry;
}

path reference_file(std::string_view release) {
    const auto root = data_directory();

    if (root.empty()) {
        throw std::runtime_error("No per-user data directory is available.");
    }

    return root / "entity-references" / (std::string(release) + ".json");
}

std::string digest(std::string_view bytes) {
    const auto hash = sha256_digest(std::as_bytes(std::span(bytes)));

    if (!hash) {
        throw std::runtime_error("Could not compute the entity reference checksum.");
    }

    std::string result;
    append_hex(result, *hash);

    return result;
}

Snapshot decode_report(const json& report, std::int32_t protocol, std::string_view release, const json& pin, std::string_view extractor) {
    if (extractor != protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256) {
        throw std::runtime_error("Entity references were generated with a different extractor or mapping adapter.");
    }

    if (
        !report.at("format").is_number_integer() ||
        report.at("format") != 3 ||
        report.at("release").get<std::string>() != release ||
        !report.at("protocol").is_number_integer() ||
        report.at("protocol") != protocol
    ) {
        throw std::runtime_error("Entity reference report has the wrong format, release or protocol.");
    }

    const auto& provenance = report.at("provenance");

    if (
        provenance.at("release").get<std::string>() != release ||
        provenance.at("protocol") != protocol ||
        report.at("runtime_sha256") != pin.at("runtime_sha256")
    ) {
        throw std::runtime_error("Entity reference runtime provenance mismatch.");
    }

    for (const auto key : {"client_sha1", "runtime_sha256", "server_sha1", "mappings_sha1"}) {
        if (provenance.at(key) != pin.at(key)) {
            throw std::runtime_error(std::string("Entity reference source checksum mismatch: ") + key);
        }
    }

    const auto& metadata = pin.at("metadata_sha1");

    if (std::ranges::find(metadata, provenance.at("metadata_sha1")) == metadata.end()) {
        throw std::runtime_error("Entity reference release metadata checksum mismatch.");
    }

    const auto measured_names = pin.find("measured_names_sha256");
    auto entities = geometry_data::decode_dimensions(report.at("dimensions"), protocol, measured_names != pin.end());

    if (measured_names != pin.end()) {
        std::string names;

        for (const auto& [name, dimensions] : entities) {
            names += name;
            names += '\n';
        }

        if (*measured_names != digest(names)) {
            throw std::runtime_error("Entity reference report is missing expected historical measurements.");
        }
    }

    auto eyes = geometry_data::decode_eye_heights(report, entities);
    return std::make_shared<const LocalEntityReference>(LocalEntityReference{
        {protocol, std::string(release)},
        provenance.at("client_sha1"),
        provenance.at("runtime_sha256"),
        provenance.at("server_sha1"),
        provenance.at("metadata_sha1"),
        provenance.at("mappings_sha1"),
        std::string(extractor),
        std::move(entities),
        std::move(eyes)
    });
}

Snapshot read_reference(const path& file, std::int32_t protocol, std::string_view release, const json& pin) {
    const auto document = geometry_data::parse_entities(geometry_data::read_file(file, MAXIMUM_ENTITY_GEOMETRY_BYTES));
    const auto& report = document.at("report");

    if (
        !document.at("format").is_number_integer() ||
        document.at("format") != 1 ||
        document.at("report_sha256") != digest(report.dump())
    ) {
        throw std::runtime_error("Invalid or corrupted entity reference cache.");
    }

    return decode_report(report, protocol, release, pin, document.at("extractor_sha256").get_ref<const std::string&>());
}

std::expected<Snapshot, std::string> load_reference(std::int32_t protocol, std::string_view release, CacheRead read) {
    try {
        const auto& pin = release_pin(release, protocol);
        const auto file = reference_file(release);
        auto& value = cache();
        const std::lock_guard lock(value.mutex);
        const auto [entry, inserted] = value.entries.try_emplace(file);
        auto& snapshot = entry->second;

        if (inserted || read == CacheRead::Reload || (read == CacheRead::RetryMissing && !snapshot)) {
            snapshot.reset();
            snapshot = read_reference(file, protocol, release, pin);
        }

        return snapshot;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::expected<void, std::string> publish_reference(const path& generated_report, std::string_view extractor_sha256, const GeometryDatasetVersion* expected) {
    try {
        auto report = geometry_data::parse_entities(geometry_data::read_file(generated_report, MAXIMUM_ENTITY_GEOMETRY_BYTES));
        const auto& release = report.at("release").get_ref<const std::string&>();
        const auto& protocol_id = report.at("protocol");

        if (!protocol_id.is_number_integer()) {
            throw std::runtime_error(exact_release_required);
        }

        const auto reported_protocol = protocol_id.get<std::int64_t>();
        const auto& pin = release_pin(release, reported_protocol);
        const auto protocol = static_cast<std::int32_t>(reported_protocol);

        if (expected && !expected->matches(protocol, release)) {
            throw std::runtime_error("The extractor returned a different Minecraft release.");
        }

        const auto file = reference_file(release);
        auto validated = decode_report(report, protocol, release, pin, extractor_sha256);
        auto document = json{{"format", 1}, {"extractor_sha256", extractor_sha256}, {"report_sha256", digest(report.dump())}};
        document["report"] = std::move(report);
        const auto bytes = document.dump();

        if (bytes.size() > MAXIMUM_ENTITY_GEOMETRY_BYTES) {
            throw std::runtime_error("Entity reference cache exceeds the size limit.");
        }

        std::filesystem::create_directories(file.parent_path().parent_path());
        create_private_directory(file.parent_path());

        auto& value = cache();
        const std::lock_guard lock(value.mutex);
        const auto [entry, inserted] = value.entries.try_emplace(file);
        const auto saved = atomic_save(file, bytes);

        if (saved) {
            entry->second = std::move(validated);
        } else if (inserted) {
            value.entries.erase(entry);
        }

        return saved;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

}

std::expected<void, std::string> write_entity_reference_request(const path& file, std::int32_t protocol, std::string_view release) {
    try {
        const auto& pin = release_pin(release, protocol);
        static_cast<void>(reference_file(release));
        json entities = json::object();

        for (const auto& [id, name] : get_entity_type_registry(protocol)) {
            entities[std::to_string(id)] = name;
        }

        const auto request = json{
            {"release", release},
            {"protocol", protocol},
            {"entities", std::move(entities)},
            {"pin", pin},
            {"java_source_sha256", protocol_data::ENTITY_REFERENCE_JAVA_SHA256}
        };

        return atomic_save(file, request.dump());
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::expected<void, std::string> publish_prepared_entity_reference(const path& report, std::int32_t protocol, std::string_view release) {
    const GeometryDatasetVersion expected{protocol, std::string(release)};

    return publish_reference(report, protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256, &expected);
}

std::expected<void, std::string> publish_local_entity_reference(const path& report, std::string_view extractor_sha256) {
    return publish_reference(report, extractor_sha256, nullptr);
}

std::shared_ptr<const LocalEntityReference> local_entity_reference(std::int32_t protocol, std::string_view release) {
    return load_reference(protocol, release, CacheRead::FirstLookup).value_or(nullptr);
}

std::expected<std::shared_ptr<const LocalEntityReference>, std::string> reload_local_entity_reference(std::int32_t protocol, std::string_view release) {
    return load_reference(protocol, release, CacheRead::Reload);
}

bool geometry_data::reuse_cached_entity_reference(std::int32_t protocol, std::string_view release) {
    return load_reference(protocol, release, CacheRead::RetryMissing).value_or(nullptr) != nullptr;
}

}
