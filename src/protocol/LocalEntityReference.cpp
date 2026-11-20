// SPDX-License-Identifier: MPL-2.0

#include "protocol/LocalEntityReference.hpp"

#include "EntityReferenceSources.hpp"
#include "codec/Hex.hpp"
#include "crypto/Crypto.hpp"
#include "platform/Files.hpp"
#include "protocol/LocalGeometry.hpp"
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

path reference_file(std::int32_t protocol, std::string_view release) {
    const auto* definition = get_protocol_definition(protocol);
    const auto entry = source_pins().find(release);
    if (!definition || entry == source_pins().end() || entry->at("protocol") != protocol ||
        std::ranges::find(definition->minecraft_releases, release) == definition->minecraft_releases.end()) {
        throw std::runtime_error("An exact supported Minecraft release and protocol are required.");
    }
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

Snapshot decode_report(const json& report, std::int32_t protocol, std::string_view release, std::string_view extractor) {
    if (extractor != protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256) {
        throw std::runtime_error("Entity references were generated with a different extractor or mapping adapter.");
    }
    if (!report.at("format").is_number_integer() || report.at("format") != 3 ||
        report.at("release") != release || !report.at("protocol").is_number_integer() || report.at("protocol") != protocol) {
        throw std::runtime_error("Entity reference report has the wrong format, release or protocol.");
    }
    const auto& pin = source_pins().at(release);
    const auto& provenance = report.at("provenance");
    if (provenance.at("release") != release || provenance.at("protocol") != protocol ||
        report.at("runtime_sha256") != pin.at("runtime_sha256")) {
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
    return std::make_shared<const LocalEntityReference>(LocalEntityReference{
        {protocol, std::string(release)}, provenance.at("client_sha1"), provenance.at("runtime_sha256"),
        provenance.at("server_sha1"), provenance.at("metadata_sha1"), provenance.at("mappings_sha1"),
        std::string(extractor), std::move(entities)});
}

Snapshot read_reference(const path& file, std::int32_t protocol, std::string_view release) {
    const auto document = geometry_data::parse_entities(geometry_data::read_file(file, MAXIMUM_ENTITY_GEOMETRY_BYTES));
    if (!document.at("format").is_number_integer() || document.at("format") != 1 ||
        document.at("report_sha256") != digest(document.at("report").dump())) {
        throw std::runtime_error("Invalid or corrupted entity reference cache.");
    }
    return decode_report(document.at("report"), protocol, release, document.at("extractor_sha256").get<std::string>());
}

}

std::expected<void, std::string> write_entity_reference_request(const path& file, std::int32_t protocol, std::string_view release) {
    try {
        static_cast<void>(reference_file(protocol, release));
        json entities = json::object();
        for (const auto& [id, name] : get_entity_type_registry(protocol)) {
            entities[std::to_string(id)] = name;
        }
        const auto request = json{{"release", release}, {"protocol", protocol}, {"entities", std::move(entities)},
            {"pin", source_pins().at(release)}, {"java_source_sha256", protocol_data::ENTITY_REFERENCE_JAVA_SHA256}};
        return atomic_save(file, request.dump());
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::shared_ptr<const LocalEntityReference> local_entity_reference(std::int32_t protocol, std::string_view release) {
    try {
        const auto file = reference_file(protocol, release);
        auto& value = cache();
        const std::lock_guard lock(value.mutex);
        const auto [entry, inserted] = value.entries.try_emplace(file);
        if (inserted) {
            entry->second = read_reference(file, protocol, release);
        }
        return entry->second;
    } catch (const std::exception&) {
        return {};
    }
}

std::expected<std::shared_ptr<const LocalEntityReference>, std::string> reload_local_entity_reference(
        std::int32_t protocol, std::string_view release) {
    try {
        const auto file = reference_file(protocol, release);
        auto& value = cache();
        const std::lock_guard lock(value.mutex);
        auto& entry = value.entries[file];
        entry.reset();
        entry = read_reference(file, protocol, release);
        return entry;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

namespace {

std::expected<void, std::string> publish_reference(const path& generated_report, std::string_view extractor_sha256,
        const GeometryDatasetVersion* expected) {
    try {
        const auto report = geometry_data::parse_entities(geometry_data::read_file(generated_report, MAXIMUM_ENTITY_GEOMETRY_BYTES));
        const auto release = report.at("release").get<std::string>();
        const auto& protocol_id = report.at("protocol");
        if (!protocol_id.is_number_integer() || protocol_id != source_pins().at(release).at("protocol")) {
            throw std::runtime_error("An exact supported Minecraft release and protocol are required.");
        }
        const auto protocol = protocol_id.get<std::int32_t>();
        if (expected && !expected->matches(protocol, release)) {
            throw std::runtime_error("The extractor returned a different Minecraft release.");
        }
        const auto file = reference_file(protocol, release);
        const auto validated = decode_report(report, protocol, release, extractor_sha256);
        const auto document = json{{"format", 1}, {"extractor_sha256", extractor_sha256},
            {"report", report}, {"report_sha256", digest(report.dump())}}.dump();
        if (document.size() > MAXIMUM_ENTITY_GEOMETRY_BYTES) {
            throw std::runtime_error("Entity reference cache exceeds the size limit.");
        }
        std::filesystem::create_directories(file.parent_path().parent_path());
        create_private_directory(file.parent_path());
        auto& value = cache();
        const std::lock_guard lock(value.mutex);
        const auto [entry, inserted] = value.entries.try_emplace(file);
        const auto saved = atomic_save(file, document);
        if (saved) {
            entry->second = validated;
        } else if (inserted) {
            value.entries.erase(entry);
        }
        return saved;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

}

std::expected<void, std::string> publish_local_entity_reference(const path& report, std::string_view extractor_sha256) {
    return publish_reference(report, extractor_sha256, nullptr);
}

std::expected<void, std::string> publish_prepared_entity_reference(const path& report, std::int32_t protocol, std::string_view release) {
    const GeometryDatasetVersion expected{protocol, std::string(release)};
    return publish_reference(report, protocol_data::ENTITY_REFERENCE_EXTRACTOR_SHA256, &expected);
}

}
