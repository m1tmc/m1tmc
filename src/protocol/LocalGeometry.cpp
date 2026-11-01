#include "protocol/LocalGeometry.hpp"

#include "platform/Files.hpp"
#include "protocol/EntityType.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>

namespace m1tmc {

namespace {

using std::filesystem::path;
using nlohmann::json;

std::string read_file(const path& file, std::size_t limit) {
    if (!std::filesystem::is_regular_file(file)) {
        throw std::runtime_error("Local geometry file is missing: " + file.filename().string());
    }
    const auto size = std::filesystem::file_size(file);
    if (size == 0 || size > limit) {
        throw std::runtime_error("Local geometry file exceeds its size limit or is empty.");
    }
    std::ifstream input(file, std::ios::binary);
    std::string text(size, '\0');
    if (!input.read(text.data(), text.size()) || input.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Could not read a complete local geometry file.");
    }
    return text;
}

std::shared_ptr<const LocalGeometry> decode_geometry(std::string_view blocks, std::string_view entities) {
    const auto& version = supported_local_geometry_version();
    auto result = std::make_shared<LocalGeometry>();
    result->blocks = decode_block_geometry(blocks);
    if (!result->blocks) {
        throw std::runtime_error("Invalid block geometry: expected bounded format 2, Minecraft " + version.release + " / protocol " +
            std::to_string(version.protocol) + " and matching state identities.");
    }
    const auto document = json::parse(entities, [](int depth, auto, auto&) {
        if (depth > 8) {
            throw std::runtime_error("Entity geometry nesting exceeds the limit.");
        }
        return true;
    });
    if (!document.at("format").is_number_integer() || !document.at("protocol").is_number_integer() ||
        document.at("format") != 1 || document.at("release") != version.release || document.at("protocol") != version.protocol ||
        document.at("runtime_sha256").get<std::string>() != std::string(geometry_runtime_sha256) || !document.at("dimensions").is_object()) {
        throw std::runtime_error("Entity geometry must use format 1 and the unmodified Minecraft " + version.release + " / protocol " +
            std::to_string(version.protocol) + " server runtime.");
    }
    std::set<std::string> names;
    for (std::int32_t id = 0; const auto name = get_entity_type_name(version.protocol, id); ++id) {
        names.emplace(*name);
    }
    if (document.at("dimensions").size() != names.size() || names.empty()) {
        throw std::runtime_error("Entity geometry does not match the entity registry.");
    }
    for (const auto& [name, value] : document.at("dimensions").items()) {
        if (!names.contains(name) || !value.is_array() || value.size() != 2) {
            throw std::runtime_error("Invalid entity geometry identity or dimensions.");
        }
        const auto dimensions = value.get<std::array<double, 2>>();
        for (const auto dimension : dimensions) {
            if (!std::isfinite(dimension) || dimension < 0 || dimension > 128) {
                throw std::runtime_error("Entity dimensions exceed the limit.");
            }
        }
        result->entities.emplace(name, dimensions);
    }
    return result;
}

struct GeometryStore {
    std::mutex mutex;
    bool initialized = false;
    std::shared_ptr<const LocalGeometry> geometry;
    std::string status = "Optional local geometry is unavailable; block shapes and entity bounds use approximate fallbacks.";
};

GeometryStore& store() {
    static GeometryStore value;
    return value;
}

std::expected<void, std::string> load(GeometryStore& value) {
    value.initialized = true;
    try {
        const auto root = local_geometry_directory();
        if (root.empty()) {
            throw std::runtime_error("No per-user data directory is available.");
        }
        if (!std::filesystem::exists(root / "current")) {
            throw std::runtime_error("Local Minecraft geometry has not been set up.");
        }
        const auto generation = read_file(root / "current", 80);
        if (!generation.starts_with(supported_local_geometry_version().release + "-") || generation.find_first_not_of("0123456789.-") != std::string::npos) {
            throw std::runtime_error("Invalid local geometry generation identifier.");
        }
        const auto loaded = read_local_geometry(root / generation);
        if (!loaded) {
            throw std::runtime_error(loaded.error());
        }
        value.geometry = *loaded;
        const auto& version = supported_local_geometry_version();
        value.status = "Validated local Minecraft " + version.release + " geometry is available (protocol " + std::to_string(version.protocol) + ").";
        return {};
    } catch (const std::exception& error) {
        value.status = std::string(error.what()) + (value.geometry ? " Previously validated geometry remains active." : " Optional geometry unavailable; approximate fallbacks remain active.");
        return std::unexpected(value.status);
    }
}

}

const GeometryDatasetVersion& supported_local_geometry_version() {
    static const GeometryDatasetVersion version{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, "1.21.8"};
    return version;
}

std::filesystem::path local_geometry_directory() {
    const auto root = data_directory();
    return root.empty() ? path{} : root / "geometry";
}

std::expected<std::shared_ptr<const LocalGeometry>, std::string> read_local_geometry(const path& directory) {
    try {
        return decode_geometry(read_file(directory / "WorldGeometry772.json.gz", MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES),
            read_file(directory / "EntityGeometry772.json", MAXIMUM_ENTITY_GEOMETRY_BYTES));
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

std::shared_ptr<const LocalGeometry> local_geometry() {
    auto& value = store();
    const std::lock_guard lock(value.mutex);
    if (!value.initialized) {
        static_cast<void>(load(value));
    }
    return value.geometry;
}

std::string local_geometry_status() {
    local_geometry();
    auto& value = store();
    const std::lock_guard lock(value.mutex);
    return value.status;
}

std::expected<void, std::string> reload_local_geometry() {
    auto& value = store();
    const std::lock_guard lock(value.mutex);
    return load(value);
}

std::expected<void, std::string> import_local_geometry(const path& directory) {
    path destination;
    try {
        const auto blocks = read_file(directory / "WorldGeometry772.json.gz", MAXIMUM_COMPRESSED_BLOCK_GEOMETRY_BYTES);
        const auto entities = read_file(directory / "EntityGeometry772.json", MAXIMUM_ENTITY_GEOMETRY_BYTES);
        const auto validated = decode_geometry(blocks, entities);
        const auto root = local_geometry_directory();
        if (root.empty()) {
            throw std::runtime_error("No per-user data directory is available.");
        }
        std::filesystem::create_directories(root.parent_path());
        create_private_directory(root);
        std::random_device random;
        const auto generation = supported_local_geometry_version().release + "-" + std::to_string(random()) + "-" + std::to_string(random());
        const auto candidate = root / generation;
        if (!std::filesystem::create_directory(candidate)) {
            throw std::runtime_error("Could not create a unique geometry generation directory.");
        }
        destination = candidate;
        for (const auto& [name, text] : {std::pair{"WorldGeometry772.json.gz", std::string_view(blocks)},
                 std::pair{"EntityGeometry772.json", std::string_view(entities)}}) {
            const auto saved = atomic_save(destination / name, text);
            if (!saved) {
                throw std::runtime_error(saved.error());
            }
        }
        auto& value = store();
        const std::lock_guard lock(value.mutex);
        const auto published = atomic_save(root / "current", generation);
        if (!published) {
            throw std::runtime_error(published.error());
        }
        value.geometry = validated;
        value.initialized = true;
        const auto& version = supported_local_geometry_version();
        value.status = "Validated local Minecraft " + version.release + " geometry is available (protocol " + std::to_string(version.protocol) + ").";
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
