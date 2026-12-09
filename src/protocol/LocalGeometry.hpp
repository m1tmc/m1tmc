// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/BlockGeometry.hpp"
#include "protocol/GeometryData.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace m1tmc {

inline constexpr std::string_view geometry_runtime_sha256 = "2bee159e4ce87ae857b4323f9f32c7a3d7d448f7f8c3f62fa6f295a72e228250";

struct LocalGeometry {
    std::shared_ptr<const BlockGeometryTable> blocks;
    geometry_data::EntityDimensions entities;
    std::optional<geometry_data::EntityEyeHeights> eye_heights;
};

std::filesystem::path local_geometry_directory();
std::expected<std::shared_ptr<const LocalGeometry>, std::string> read_local_geometry(const std::filesystem::path& directory);
std::shared_ptr<const LocalGeometry> available_local_geometry(std::int32_t protocol, std::string_view release);
std::shared_ptr<const LocalGeometry> local_geometry();
std::shared_ptr<const LocalGeometry> local_geometry(std::int32_t protocol, std::string_view release);
std::string local_geometry_status();
std::expected<void, std::string> reload_local_geometry();
std::expected<void, std::string> reload_local_geometry(std::int32_t protocol, std::string_view release);
std::expected<void, std::string> import_local_geometry(const std::filesystem::path& directory, const std::optional<GeometryDatasetVersion>& expected_version = {}, std::stop_token cancellation = {});

}
