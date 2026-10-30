// SPDX-License-Identifier: MPL-2.0

#include "research/WorldChunks.hpp"

#include <algorithm>
#include <stdexcept>

namespace m1tmc {

WorldChunks::WorldChunks(Storage chunks) {
    if (std::any_of(chunks.begin(), chunks.end(), [](const auto& chunk) { return !chunk; })) {
        throw std::invalid_argument("World chunk snapshots cannot contain null entries");
    }
    const auto before = [](const auto& left, const auto& right) {
        return std::pair{left->x, left->z} < std::pair{right->x, right->z};
    };
    if (!std::is_sorted(chunks.begin(), chunks.end(), before)) {
        std::stable_sort(chunks.begin(), chunks.end(), before);
    }
    storage = std::make_shared<const Storage>(std::move(chunks));
}

WorldChunks::WorldChunks(std::initializer_list<std::shared_ptr<const WorldChunk>> chunks) : WorldChunks(Storage(chunks)) {
}

const WorldChunks::Storage& WorldChunks::values() const {
    static const Storage empty;
    return storage ? *storage : empty;
}

const WorldChunk* WorldChunks::find(std::int32_t x, std::int32_t z) const {
    const auto point = std::pair{x, z};
    const auto found =
        std::lower_bound(begin(), end(), point, [](const auto& chunk, const auto& coordinate) { return std::pair{chunk->x, chunk->z} < coordinate; });
    return found != end() && (*found)->x == x && (*found)->z == z ? found->get() : nullptr;
}

}
