// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/GeometryData.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <expected>
#include <memory>

namespace m1tmc {

struct LocalEntityReference {
    GeometryDatasetVersion version;
    std::string client_sha1;
    std::string runtime_sha256;
    std::string server_sha1;
    std::string metadata_sha1;
    std::string mappings_sha1;
    std::string extractor_sha256;
    geometry_data::EntityDimensions entities;
    std::optional<geometry_data::EntityEyeHeights> eye_heights;
};

std::expected<void, std::string> write_entity_reference_request(const std::filesystem::path& file, std::int32_t protocol, std::string_view release);
std::expected<void, std::string> publish_prepared_entity_reference(const std::filesystem::path& report, std::int32_t protocol, std::string_view release);
std::expected<void, std::string> publish_local_entity_reference(const std::filesystem::path& generated_report, std::string_view extractor_sha256);

std::shared_ptr<const LocalEntityReference> local_entity_reference(std::int32_t protocol, std::string_view release);
std::expected<std::shared_ptr<const LocalEntityReference>, std::string> reload_local_entity_reference(std::int32_t protocol, std::string_view release);

namespace geometry_data {

bool reuse_cached_entity_reference(std::int32_t protocol, std::string_view release);

}

}
