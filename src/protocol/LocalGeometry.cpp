// SPDX-License-Identifier: MPL-2.0

#include "protocol/LocalGeometry.hpp"

#include "platform/Files.hpp"
#include "protocol/GeometryData.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::filesystem::path;

namespace {

using geometry_data::read_file;
using GeometrySnapshot = std::shared_ptr<const LocalGeometry>;

constexpr std::int32_t default_geometry_protocol = 772;
constexpr char default_geometry_release[] = "1.21.8";
constexpr auto identifier_characters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-";
constexpr std::size_t maximum_generation_bytes = 80;

struct GeometryEntry {
    GeometrySnapshot geometry;
    std::string status;
};

struct GeometryStore {
    std::mutex mutex;
    std::mutex loading;
    std::map<std::string, GeometryEntry, std::less<>> releases;
};

struct GeometryFiles {
    const char* block_name;
    const char* entity_name;
    std::string blocks;
    std::string entities;
};

GeometryFiles read_geometry_files(const path& directory) {
    const bool legacy = !std::filesystem::exists(directory / "WorldGeometry.json.gz");
    const auto block_name = legacy ? "WorldGeometry772.json.gz" : "WorldGeometry.json.gz";
    const auto entity_name = legacy ? "EntityGeometry772.json" : "EntityGeometry.json";

    return {
        block_name,
        entity_name,
        read_file(directory / block_name, MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES),
        read_file(directory / entity_name, MAXIMUM_ENTITY_GEOMETRY_BYTES)
    };
}

GeometrySnapshot decode_geometry(const GeometryFiles& files) {
    auto blocks = decode_block_geometry(files.blocks);

    if (!blocks) {
        throw std::runtime_error("Invalid block geometry: expected a supported format, exact release, runtime provenance and matching state identities.");
    }

    const auto& version = blocks->version;
    const auto document = geometry_data::parse_entities(files.entities);
    const auto& format = document.at("format");

    if (
        !format.is_number_integer() ||
        !document.at("protocol").is_number_integer() ||
        document.at("release") != version.release ||
        document.at("protocol") != version.protocol ||
        document.at("runtime_sha256") != blocks->runtime_sha256
    ) {
        throw std::runtime_error("Entity geometry must match the format and runtime provenance of Minecraft " + version.release + " / protocol " + std::to_string(version.protocol) + " server runtime.");
    }

    const bool partial = !blocks->client_sha1.empty();
    const bool has_provenance = !blocks->provenance.empty();
    const auto expected_format = partial ? 3 : (has_provenance ? 2 : 1);

    if (format != expected_format || (has_provenance && document.at("provenance").dump() != blocks->provenance)) {
        throw std::runtime_error("Block and entity geometry must have identical runtime and asset provenance.");
    }

    auto entities = geometry_data::decode_dimensions(document.at("dimensions"), version.protocol, partial);
    auto eyes = geometry_data::decode_eye_heights(document, entities);

    return std::make_shared<const LocalGeometry>(LocalGeometry{std::move(blocks), std::move(entities), std::move(eyes)});
}

GeometryStore& store() {
    static GeometryStore value;

    return value;
}

bool compatible_release(std::int32_t protocol, std::string_view release) {
    if (release.empty() || release.find_first_not_of(identifier_characters) != std::string_view::npos) {
        return false;
    }

    const auto* definition = get_protocol_definition(protocol);

    return definition && std::ranges::find(definition->minecraft_releases, release) != definition->minecraft_releases.end();
}

std::optional<GeometrySnapshot> cached_geometry(GeometryStore& value, std::string_view release) {
    const std::lock_guard lock(value.mutex);
    const auto found = value.releases.find(release);

    if (found == value.releases.end()) {
        return std::nullopt;
    }

    return found->second.geometry;
}

std::expected<GeometrySnapshot, std::string> read_cached_geometry(std::int32_t protocol, std::string_view release) {
    try {
        const auto base = local_geometry_directory();

        if (base.empty()) {
            return std::unexpected("No per-user data directory is available.");
        }

        auto current = base / "releases" / release / "current";

        if (!std::filesystem::exists(current)) {
            if (release != default_geometry_release || !std::filesystem::exists(base / "current")) {
                return std::unexpected("Local Minecraft geometry has not been set up.");
            }

            current = base / "current";
        }

        const auto generation = read_file(current, maximum_generation_bytes);

        if (!generation.starts_with(std::string(release) + "-") || generation.find_first_not_of(identifier_characters) != std::string::npos) {
            return std::unexpected("Invalid local geometry generation identifier.");
        }

        auto geometry = read_local_geometry(current.parent_path() / generation);

        if (geometry && !(*geometry)->blocks->version.matches(protocol, release)) {
            return std::unexpected("Cached geometry does not match the requested release.");
        }

        return geometry;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::string validated_geometry_status(const GeometryDatasetVersion& version) {
    return "Validated local Minecraft " + version.release + " geometry is available (protocol " + std::to_string(version.protocol) + ").";
}

std::expected<GeometrySnapshot, std::string> load_and_publish_geometry(GeometryStore& value, std::int32_t protocol, std::string_view release) {
    auto loaded = read_cached_geometry(protocol, release);
    const std::lock_guard lock(value.mutex);
    auto& entry = value.releases[std::string(release)];

    if (loaded) {
        entry = {*loaded, validated_geometry_status((*loaded)->blocks->version)};

        return loaded;
    }

    entry.status = loaded.error() + (entry.geometry ? " Previously validated geometry remains active." : " Optional geometry unavailable; approximate fallbacks remain active.");

    return std::unexpected(entry.status);
}

}

std::filesystem::path local_geometry_directory() {
    const auto root = data_directory();

    return root.empty() ? path{} : root / "geometry";
}

std::expected<std::shared_ptr<const LocalGeometry>, std::string> read_local_geometry(const path& directory) {
    try {
        return decode_geometry(read_geometry_files(directory));
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::shared_ptr<const LocalGeometry> available_local_geometry(std::int32_t protocol, std::string_view release) {
    auto geometry = cached_geometry(store(), release).value_or(nullptr);

    if (!geometry || !geometry->blocks->version.matches(protocol, release)) {
        return {};
    }

    return geometry;
}

std::shared_ptr<const LocalGeometry> local_geometry() {
    return local_geometry(default_geometry_protocol, default_geometry_release);
}

std::shared_ptr<const LocalGeometry> local_geometry(std::int32_t protocol, std::string_view release) {
    if (!compatible_release(protocol, release)) {
        return {};
    }

    auto& value = store();

    if (auto cached = cached_geometry(value, release)) {
        return std::move(*cached);
    }

    const std::lock_guard loading(value.loading);

    if (auto cached = cached_geometry(value, release)) {
        return std::move(*cached);
    }

    return load_and_publish_geometry(value, protocol, release).value_or(nullptr);
}

std::string local_geometry_status() {
    local_geometry();
    auto& value = store();
    const std::lock_guard lock(value.mutex);

    return value.releases.at(default_geometry_release).status;
}

std::expected<void, std::string> reload_local_geometry() {
    return reload_local_geometry(default_geometry_protocol, default_geometry_release);
}

std::expected<void, std::string> reload_local_geometry(std::int32_t protocol, std::string_view release) {
    if (!compatible_release(protocol, release)) {
        return std::unexpected("An exact supported Minecraft release and protocol are required.");
    }

    auto& value = store();
    const std::lock_guard loading(value.loading);

    if (auto loaded = load_and_publish_geometry(value, protocol, release); !loaded) {
        return std::unexpected(std::move(loaded.error()));
    }

    return {};
}

std::expected<void, std::string> import_local_geometry(const path& directory, const std::optional<GeometryDatasetVersion>& expected_version, std::stop_token cancellation) {
    path destination;

    try {
        const auto files = read_geometry_files(directory);
        auto validated = decode_geometry(files);
        const auto& version = validated->blocks->version;
        if (expected_version && !version.matches(expected_version->protocol, expected_version->release)) {
            throw std::runtime_error("Prepared geometry does not match the requested release.");
        }

        const auto base = local_geometry_directory();

        if (base.empty()) {
            throw std::runtime_error("No per-user data directory is available.");
        }

        const auto root = validated->blocks->provenance.empty() ? base : base / "releases" / version.release;
        std::filesystem::create_directories(base.parent_path());
        create_private_directory(base);

        if (root != base) {
            create_private_directory(base / "releases");
            create_private_directory(root);
        }

        std::random_device random;
        const auto generation = version.release + "-" + std::to_string(random()) + "-" + std::to_string(random());
        auto candidate = root / generation;

        if (!std::filesystem::create_directory(candidate)) {
            throw std::runtime_error("Could not create a unique geometry generation directory.");
        }

        destination = std::move(candidate);
        const std::array files_to_save{
            std::pair{files.block_name, std::string_view(files.blocks)},
            std::pair{files.entity_name, std::string_view(files.entities)}
        };

        for (const auto& [name, text] : files_to_save) {
            const auto saved = atomic_save(destination / name, text);

            if (!saved) {
                throw std::runtime_error(saved.error());
            }
        }

        auto status = validated_geometry_status(version);
        GeometryEntry accepted{std::move(validated), std::move(status)};

        auto& value = store();
        const std::lock_guard loading(value.loading);
        if (cancellation.stop_requested()) {
            throw std::runtime_error("Geometry publication was cancelled.");
        }

        const auto published = atomic_save(root / "current", generation);

        if (!published) {
            throw std::runtime_error(published.error());
        }

        destination.clear();
        const std::lock_guard lock(value.mutex);
        value.releases.insert_or_assign(version.release, std::move(accepted));

        return {};
    } catch (const std::exception& error) {
        if (!destination.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(destination, ignored);
        }

        return std::unexpected(error.what());
    }
}

}
