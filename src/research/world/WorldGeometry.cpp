// SPDX-License-Identifier: MPL-2.0

#include "research/WorldGeometry.hpp"

#include <algorithm>

namespace m1tmc {

std::shared_ptr<const WorldMesh> build_world_mesh(const WorldChunk& chunk, const WorldMeshNeighbors& neighbors, const ChunkPacketLayout& layout, std::size_t maximum_faces, std::stop_token stop) {
    if (
        chunk.status != WorldChunkStatus::Decoded ||
        chunk.height <= 0 ||
        chunk.blocks.size() != static_cast<std::size_t>(chunk.height) * 256 ||
        stop.stop_requested()
    ) {
        return nullptr;
    }

    auto mesh = std::make_shared<WorldMesh>();
    mesh->sequence = chunk.sequence;
    mesh->faces.reserve(std::min(maximum_faces, std::size_t{1024}));

    const auto block_at = [&](int x, int y, int z) -> std::optional<std::uint16_t> {
        if (y < 0 || y >= chunk.height) {
            return {};
        }

        const WorldChunk* source = &chunk;

        if (x < 0 || x > 15) {
            source = x < 0 ? neighbors.west : neighbors.east;
            x = (x + 16) % 16;
        } else if (z < 0 || z > 15) {
            source = z < 0 ? neighbors.north : neighbors.south;
            z = (z + 16) % 16;
        }

        if (!source || source->status != WorldChunkStatus::Decoded || source->min_y != chunk.min_y) {
            return std::nullopt;
        }

        const auto offset = static_cast<std::size_t>(y) * 256 + z * 16 + x;

        return offset < source->blocks.size() ? std::optional<std::uint16_t>{source->blocks[offset]} : std::nullopt;
    };

    constexpr int directions[6][3]{
        {-1, 0, 0},
        {1, 0, 0},
        {0, -1, 0},
        {0, 1, 0},
        {0, 0, -1},
        {0, 0, 1}
    };

    for (int y = chunk.height - 1; y >= 0 && !mesh->limited; --y) {
        if (stop.stop_requested()) {
            return nullptr;
        }

        for (int z = 0; z < 16 && !mesh->limited; ++z) {
            for (int x = 0; x < 16 && !mesh->limited; ++x) {
                const auto block = chunk.blocks[static_cast<std::size_t>(y) * 256 + z * 16 + x];

                if (world_air(block, layout)) {
                    continue;
                }

                for (unsigned side = 0; side < 6; ++side) {
                    const auto next = block_at(x + directions[side][0], y + directions[side][1], z + directions[side][2]);

                    if (next && !world_air(*next, layout)) {
                        continue;
                    }

                    if (mesh->faces.size() == maximum_faces) {
                        mesh->limited = true;
                        break;
                    }

                    mesh->faces.push_back({
                        static_cast<std::uint16_t>(y),
                        block,
                        static_cast<std::uint8_t>(x),
                        static_cast<std::uint8_t>(z),
                        static_cast<std::uint8_t>(side | (next ? 0 : 128))
                    });
                }
            }
        }
    }

    mesh->faces.shrink_to_fit();

    return mesh;
}

}
