// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldFixtureSupport.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/LocalGeometry.hpp"

namespace m1tmc::test {

class MousePickGeometry {
public:
    MousePickGeometry() : directory(temporary_directory("m1tmc-mouse-geometry-")) {
#ifdef _WIN32
        _putenv_s("LOCALAPPDATA", directory.string().c_str());
#else
        setenv("XDG_DATA_HOME", directory.c_str(), 1);
#endif
        write_dataset(directory);

        const auto imported = import_local_geometry(directory);

        require(imported.has_value(), "The existing release-aware geometry loader must accept the bounded air/stone fixture.");
    }

    static void write_dataset(const std::filesystem::path& directory) {
        using nlohmann::json;
        json blocks{
            {"format", 2},
            {"release", "1.21.8"},
            {"protocol", 772},
            {"runtime_sha256", geometry_runtime_sha256},
            {"shapes", json::array({json::array(), json::array({{0, 0, 0, 1, 1, 1}})})},
            {"states", json::array()},
            {"identities", json::array()}
        };
        const auto mapping = builtin_block_states();

        for (const auto& state : *mapping->states(772, "1.21.8")) {
            std::string identity = "Block{" + state.name + '}';

            for (const auto& [name, value] : state.properties) {
                identity += identity.back() == '}' ? "[" : ",";
                identity += name + '=' + value;
            }

            if (!state.properties.empty()) {
                identity += ']';
            }

            blocks["identities"].push_back(identity);
            const int shape = state.name == "minecraft:stone" ? 1 : state.name == "minecraft:air" ? 0 : -1;
            blocks["states"].push_back({shape, shape, shape, 0, shape == 1, json::array(), 0, 0, 0});
        }

        json entities{
            {"format", 1},
            {"release", "1.21.8"},
            {"protocol", 772},
            {"runtime_sha256", geometry_runtime_sha256},
            {"dimensions", json::object()}
        };

        for (std::int32_t id = 0; const auto name = get_entity_type_name(772, id); ++id) {
            entities["dimensions"][*name] = {1, 1};
        }

        const auto text = blocks.dump();
        auto* file = gzopen((directory / "WorldGeometry772.json.gz").string().c_str(), "wb");
        require(file, "Synthetic mouse geometry must open.");

        const auto written = gzwrite(file, text.data(), static_cast<unsigned int>(text.size()));
        const auto closed = gzclose(file);

        require(written == static_cast<int>(text.size()) && closed == Z_OK, "Synthetic air and stone geometry must compress completely.");
        require(atomic_save(directory / "EntityGeometry772.json", entities.dump()).has_value(), "Synthetic entity identities must save.");
    }

    ~MousePickGeometry() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

private:
    std::filesystem::path directory;
};

}
