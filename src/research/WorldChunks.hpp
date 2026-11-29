// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ChunkPacketDecoder.hpp"

#include <memory>
#include <vector>

namespace m1tmc {

class WorldChunks {
public:
    using Storage = std::vector<std::shared_ptr<const WorldChunk>>;

    WorldChunks() = default;
    WorldChunks(Storage chunks);
    WorldChunks(std::initializer_list<std::shared_ptr<const WorldChunk>> chunks);

    const Storage& values() const;
    auto begin() const { return values().begin(); }
    auto end() const { return values().end(); }
    std::size_t size() const { return values().size(); }
    bool empty() const { return values().empty(); }
    const auto& operator[](std::size_t index) const { return values()[index]; }
    const auto& front() const { return values().front(); }
    const auto& back() const { return values().back(); }

    const WorldChunk* find(std::int32_t x, std::int32_t z) const;

private:
    std::shared_ptr<const Storage> storage;
};

}
