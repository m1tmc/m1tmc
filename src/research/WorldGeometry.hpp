// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ChunkPacketDecoder.hpp"

#include <stop_token>

namespace m1tmc {

struct WorldMeshNeighbors {
    const WorldChunk* west = nullptr;
    const WorldChunk* east = nullptr;
    const WorldChunk* north = nullptr;
    const WorldChunk* south = nullptr;
};

std::shared_ptr<const WorldMesh> build_world_mesh(
    const WorldChunk& chunk, const WorldMeshNeighbors& neighbors, const ChunkPacketLayout& layout, std::size_t maximum_faces, std::stop_token stop = {});

}
