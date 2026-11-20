// SPDX-License-Identifier: MPL-2.0

#include "protocol/LocalGeometry.hpp"

#include "platform/Files.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/GeometryData.hpp"
#include "protocol/BlockState.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>

namespace m1tmc {

using std::filesystem::path;
using nlohmann::json;

namespace geometry_data {

std::string read_file(const path& file, std::size_t limit) {
    if (!std::filesystem::is_regular_file(file)) {
        throw std::runtime_error("Local geometry file is missing: " + file.filename().string());
    }
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || static_cast<std::size_t>(size) > limit) {
        throw std::runtime_error("Local geometry file exceeds its size limit or is empty.");
    }
    input.seekg(0);
    std::string text(size, '\0');
    if (!input.read(text.data(), text.size()) || input.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Could not read a complete local geometry file.");
    }
    return text;
}

json parse_entities(std::string_view text) {
    std::vector<std::set<std::string>> object_keys;
    return json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
        if (depth > 8) {
            throw std::runtime_error("Entity geometry nesting exceeds the limit.");
        }
        switch (event) {
            case json::parse_event_t::object_start:
                object_keys.emplace_back();
                break;
            case json::parse_event_t::object_end:
                object_keys.pop_back();
                break;
            case json::parse_event_t::key:
                if (!object_keys.back().insert(value.get_ref<const std::string&>()).second) {
                    throw std::runtime_error("Duplicate key in entity geometry.");
                }
                break;
            default:
                break;
        }
        return true;
    });
}

EntityDimensions decode_dimensions(const json& dimensions, std::int32_t protocol, bool partial) {
    EntityDimensions result;
    const auto registry_names = get_entity_type_names(protocol);
    const std::set<std::string_view> names(registry_names.begin(), registry_names.end());
    if (!dimensions.is_object() || names.empty() || dimensions.size() > names.size() || (!partial && dimensions.size() != names.size())) {
        throw std::runtime_error("Entity geometry does not match the entity registry.");
    }
    for (const auto& [name, value] : dimensions.items()) {
        if (!names.contains(name) || !value.is_array() || value.size() != 2 || !value[0].is_number() || !value[1].is_number()) {
            throw std::runtime_error("Invalid entity geometry identity or dimensions.");
        }
        const auto measurement = value.get<std::array<double, 2>>();
        for (const auto dimension : measurement) {
            if (!std::isfinite(dimension) || dimension < 0 || dimension > 128) {
                throw std::runtime_error("Entity dimensions exceed the limit.");
            }
        }
        result.emplace(name, measurement);
    }
    return result;
}

}

namespace {

using geometry_data::read_file;

std::shared_ptr<const LocalGeometry> decode_geometry(std::string_view blocks, std::string_view entities) {
    auto result = std::make_shared<LocalGeometry>();
    result->blocks = decode_block_geometry(blocks);
    if (!result->blocks) {
        throw std::runtime_error("Invalid block geometry: expected a supported format, exact release, runtime provenance and matching state identities.");
    }
    const auto& version = result->blocks->version;
    const auto document = geometry_data::parse_entities(entities);
    if (!document.at("format").is_number_integer() || !document.at("protocol").is_number_integer() ||
        (document.at("format") != 1 && document.at("format") != 2 && document.at("format") != 3) || document.at("release") != version.release || document.at("protocol") != version.protocol ||
        document.at("runtime_sha256").get<std::string>() != result->blocks->runtime_sha256 || !document.at("dimensions").is_object()) {
        throw std::runtime_error("Entity geometry must match the format and runtime provenance of Minecraft " + version.release + " / protocol " +
            std::to_string(version.protocol) + " server runtime.");
    }
    const bool partial = !result->blocks->client_sha1.empty();
    const auto expected_format = partial ? 3 : result->blocks->provenance.empty() ? 1 : 2;
    if (document.at("format") != expected_format ||
        (!result->blocks->provenance.empty() && document.at("provenance").dump() != result->blocks->provenance)) {
        throw std::runtime_error("Block and entity geometry must have identical runtime and asset provenance.");
    }
    result->entities = geometry_data::decode_dimensions(document.at("dimensions"), version.protocol, partial);
    return result;
}

struct GeometryEntry {
    bool initialized = false;
    std::shared_ptr<const LocalGeometry> geometry;
    std::string status = "Optional local geometry is unavailable; block shapes and entity bounds use approximate fallbacks.";
};

struct GeometryStore {
    std::mutex mutex;
    std::mutex loading;
    std::map<std::string, GeometryEntry> releases;
};

GeometryStore& store() {
    static GeometryStore value;
    return value;
}

path release_directory(std::string_view release) {
    return local_geometry_directory() / "releases" / release;
}

bool compatible_release(std::int32_t protocol, std::string_view release) {
    if (release.empty() || release.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") != std::string_view::npos) {
        return false;
    }
    const auto* definition = get_protocol_definition(protocol);
    return definition && std::ranges::find(definition->minecraft_releases, release) != definition->minecraft_releases.end();
}

std::expected<void, std::string> load(GeometryEntry& value, std::int32_t protocol, std::string_view release) {
    value.initialized = true;
    try {
        auto root = release_directory(release);
        if (release == "1.21.8" && !std::filesystem::exists(root / "current")) {
            root = local_geometry_directory();
        }
        if (local_geometry_directory().empty()) {
            throw std::runtime_error("No per-user data directory is available.");
        }
        if (!std::filesystem::exists(root / "current")) {
            throw std::runtime_error("Local Minecraft geometry has not been set up.");
        }
        const auto generation = read_file(root / "current", 80);
        if (!generation.starts_with(std::string(release) + "-") || generation.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") != std::string::npos) {
            throw std::runtime_error("Invalid local geometry generation identifier.");
        }
        const auto loaded = read_local_geometry(root / generation);
        if (!loaded) {
            throw std::runtime_error(loaded.error());
        }
        if (!(*loaded)->blocks->version.matches(protocol, release)) {
            throw std::runtime_error("Cached geometry does not match the requested release.");
        }
        value.geometry = *loaded;
        const auto& version = value.geometry->blocks->version;
        value.status = "Validated local Minecraft " + version.release + " geometry is available (protocol " + std::to_string(version.protocol) + ").";
        return {};
    } catch (const std::exception& error) {
        value.status = std::string(error.what()) + (value.geometry ? " Previously validated geometry remains active." : " Optional geometry unavailable; approximate fallbacks remain active.");
        return std::unexpected(value.status);
    }
}

}

std::filesystem::path local_geometry_directory() {
    const auto root = data_directory();
    return root.empty() ? path{} : root / "geometry";
}

std::expected<std::shared_ptr<const LocalGeometry>, std::string> read_local_geometry(const path& directory) {
    try {
        const bool legacy = !std::filesystem::exists(directory / "WorldGeometry.json.gz");
        return decode_geometry(read_file(directory / (legacy ? "WorldGeometry772.json.gz" : "WorldGeometry.json.gz"), MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES),
            read_file(directory / (legacy ? "EntityGeometry772.json" : "EntityGeometry.json"), MAXIMUM_ENTITY_GEOMETRY_BYTES));
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::shared_ptr<const LocalGeometry> available_local_geometry(std::int32_t protocol, std::string_view release) {
    auto& value = store();
    const std::lock_guard lock(value.mutex);
    const auto found = value.releases.find(std::string(release));
    return found != value.releases.end() && found->second.geometry && found->second.geometry->blocks->version.matches(protocol, release)
        ? found->second.geometry : nullptr;
}

std::shared_ptr<const LocalGeometry> local_geometry() {
    return local_geometry(772, "1.21.8");
}

std::shared_ptr<const LocalGeometry> local_geometry(std::int32_t protocol, std::string_view release) {
    if (!compatible_release(protocol, release)) {
        return {};
    }
    auto& value = store();
    {
        const std::lock_guard lock(value.mutex);
        const auto found = value.releases.find(std::string(release));
        if (found != value.releases.end() && found->second.initialized) {
            return found->second.geometry;
        }
    }
    static_cast<void>(reload_local_geometry(protocol, release));
    return available_local_geometry(protocol, release);
}

std::string local_geometry_status() {
    local_geometry();
    auto& value = store();
    const std::lock_guard lock(value.mutex);
    return value.releases["1.21.8"].status;
}

std::expected<void, std::string> reload_local_geometry() {
    return reload_local_geometry(772, "1.21.8");
}

std::expected<void, std::string> reload_local_geometry(std::int32_t protocol, std::string_view release) {
    if (!compatible_release(protocol, release)) {
        return std::unexpected("An exact supported Minecraft release and protocol are required.");
    }
    auto& value = store();
    const std::lock_guard loading(value.loading);
    GeometryEntry next;
    {
        const std::lock_guard lock(value.mutex);
        next = value.releases[std::string(release)];
    }
    const auto result = load(next, protocol, release);
    {
        const std::lock_guard lock(value.mutex);
        value.releases[std::string(release)] = std::move(next);
    }
    return result;
}

std::expected<void, std::string> import_local_geometry(const path& directory) {
    path destination;
    try {
        const bool legacy = !std::filesystem::exists(directory / "WorldGeometry.json.gz");
        const auto block_name = legacy ? "WorldGeometry772.json.gz" : "WorldGeometry.json.gz";
        const auto entity_name = legacy ? "EntityGeometry772.json" : "EntityGeometry.json";
        const auto blocks = read_file(directory / block_name, MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES);
        const auto entities = read_file(directory / entity_name, MAXIMUM_ENTITY_GEOMETRY_BYTES);
        const auto validated = decode_geometry(blocks, entities);
        const auto& version = validated->blocks->version;
        const auto root = validated->blocks->provenance.empty() ? local_geometry_directory() : release_directory(version.release);
        if (root.empty()) {
            throw std::runtime_error("No per-user data directory is available.");
        }
        const auto base = local_geometry_directory();
        std::filesystem::create_directories(base.parent_path());
        create_private_directory(base);
        if (root != base) {
            create_private_directory(base / "releases");
            create_private_directory(root);
        }
        std::random_device random;
        const auto generation = version.release + "-" + std::to_string(random()) + "-" + std::to_string(random());
        const auto candidate = root / generation;
        if (!std::filesystem::create_directory(candidate)) {
            throw std::runtime_error("Could not create a unique geometry generation directory.");
        }
        destination = candidate;
        for (const auto& [name, text] : {std::pair{block_name, std::string_view(blocks)},
                 std::pair{entity_name, std::string_view(entities)}}) {
            const auto saved = atomic_save(destination / name, text);
            if (!saved) {
                throw std::runtime_error(saved.error());
            }
        }
        auto& value = store();
        const std::lock_guard loading(value.loading);
        const auto published = atomic_save(root / "current", generation);
        if (!published) {
            throw std::runtime_error(published.error());
        }
        const std::lock_guard lock(value.mutex);
        auto& entry = value.releases[version.release];
        entry.geometry = validated;
        entry.initialized = true;
        entry.status = "Validated local Minecraft " + version.release + " geometry is available (protocol " + std::to_string(version.protocol) + ").";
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
