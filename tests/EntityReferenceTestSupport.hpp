// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "platform/Files.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/LocalEntityReference.hpp"

#include <algorithm>
#include <initializer_list>
#include <nlohmann/json.hpp>

namespace m1tmc::test {

inline std::expected<void, std::string> publish_entity_reference_fixture(const std::filesystem::path& directory, const GeometryDatasetVersion& version, std::array<double, 2> dimensions = {1.25, 2.0}, std::initializer_list<std::string_view> omitted = {}) {
    using nlohmann::json;
    const auto request = directory / "request.json";

    if (const auto written = write_entity_reference_request(request, version.protocol, version.release); !written) {
        return written;
    }

    auto description = json::parse(geometry_data::read_file(request, 65536));
    auto provenance = description.at("pin");
    provenance["metadata_sha1"] = description["pin"]["metadata_sha1"].front();
    provenance["release"] = version.release;
    json report{
        {"format", 3},
        {"release", version.release},
        {"protocol", version.protocol},
        {"provenance", provenance},
        {"runtime_sha256", provenance["runtime_sha256"]},
        {"dimensions", json::object()}
    };

    for (const auto name : get_entity_type_names(version.protocol)) {
        if (std::ranges::find(omitted, name) == omitted.end()) {
            report["dimensions"][name] = dimensions;
        }
    }

    const auto file = directory / "report.json";

    if (const auto written = atomic_save(file, report.dump()); !written) {
        return written;
    }

    return publish_prepared_entity_reference(file, version.protocol, version.release);
}

}
