// SPDX-License-Identifier: MPL-2.0

#include "control/RegionObservation.hpp"

#include "NativeOperations.hpp"
#include "codec/MinecraftCompression.hpp"
#include "research/WorldTracker.hpp"

#include <algorithm>
#include <array>
#include <map>

namespace m1tmc {

namespace {

using nlohmann::json;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;

constexpr size_t page_cells = 1024;
constexpr size_t page_mask = page_cells / 8;
constexpr size_t page_bytes = page_mask + 2 * page_cells;

using Dimensions = std::array<std::uint64_t, 3>;

Dimensions relative_position(const Dimensions& size, size_t index) {
    return {index % size[0], index / size[0] / size[2], index / size[0] % size[2]};
}

}

std::expected<json, string> observe_region(const WorldSnapshot& world, const WorldBlockRegion& bounds, std::stop_token stop) {
    const auto volume = bounds.volume();
    if (!volume || !*volume || *volume > MAXIMUM_REGION_CELLS) {
        return std::unexpected("Select a nonempty region of at most 1048576 cells.");
    }

    const auto size = bounds.dimensions();
    json pages = json::array();
    size_t bytes = 0;
    for (size_t start = 0; start < *volume; start += page_cells) {
        if (stop.stop_requested()) {
            return std::unexpected("Region observation cancelled.");
        }

        std::array<byte, page_bytes> page{};
        const auto cells = std::min<std::uint64_t>(page_cells, *volume - start);
        for (size_t i = 0; i < cells; ++i) {
            const auto offset = relative_position(size, start + i);
            const auto coordinate = [&](size_t axis) {
                return static_cast<std::int32_t>(bounds.minimum[axis] + static_cast<std::int64_t>(offset[axis]));
            };
            const auto state = world.block(coordinate(0), coordinate(1), coordinate(2));
            if (state) {
                page[i / 8] |= byte(1 << (i % 8));
                page[page_mask + 2 * i] = byte(*state & 255);
                page[page_mask + 2 * i + 1] = byte(*state >> 8);
            }
        }

        const auto compressed = compress_zlib_payload(page);
        if (!compressed) {
            return std::unexpected("Could not encode the region page.");
        }
        auto encoded = native::base64(*compressed);
        bytes += encoded.size() + 3;
        if (bytes > MAXIMUM_REGION_BYTES) {
            return std::unexpected("Region data exceeds 320 KiB. Select smaller sections.");
        }
        pages.push_back(std::move(encoded));
    }

    return json{
        {"format", "m1tmc.region.1"},
        {"size", size},
        {"protocol", world.protocol},
        {"release", world.release},
        {"dimension", world.world_name},
        {"revision", world.revision},
        {"pages", std::move(pages)}
    };
}

namespace native {

namespace {

struct Cell {
    bool observed = false;
    const BlockStateIdentity* block = nullptr;

    bool air() const {
        if (!block) {
            return false;
        }
        const auto& name = block->name;
        return name == "minecraft:air" || name == "minecraft:cave_air" || name == "minecraft:void_air" ||
            name == "air" || name == "void_air" || name == "cave_air";
    }
};

class RegionReader {
public:
    explicit RegionReader(const json& input) : input(input) {
        const auto& dimensions = input.at("size");
        if (!dimensions.is_array() || dimensions.size() != 3) {
            throw std::invalid_argument("Supply three region dimensions.");
        }

        for (size_t axis = 0; axis < 3; ++axis) {
            size[axis] = count(dimensions[axis], MAXIMUM_REGION_CELLS / volume);
            if (!size[axis]) {
                throw std::invalid_argument("Select a nonempty region.");
            }
            volume *= size[axis];
        }

        if (input.contains("pages")) {
            const auto& pages = input.at("pages");
            if (input.at("format") != "m1tmc.region.1" || !pages.is_array() || pages.size() != (volume + page_cells - 1) / page_cells) {
                throw std::invalid_argument("Invalid region page count or format.");
            }
            mapping = builtin_block_states();
            states = mapping->states(static_cast<int>(count(input.at("protocol"), 2147483647)), text_of(input.at("release")));
        } else if (volume > MAXIMUM_COLLECTION_ENTRIES || !input.at("cells").is_object()) {
            throw std::invalid_argument("Supply a World snapshot or a small relative cell map.");
        }
    }

    void load(size_t start, ProgramWork& work) {
        work.charge(std::min(page_cells, volume - start) * 3);
        if (!input.contains("pages")) {
            return;
        }
        const auto& encoded = text_of(input.at("pages").at(start / page_cells));
        encoded_bytes += encoded.size() + 3;
        if (encoded_bytes > MAXIMUM_REGION_BYTES) {
            throw std::invalid_argument("Region data exceeds 320 KiB. Select smaller sections.");
        }
        const auto data = unbase64(encoded);
        auto decoded = decompress_zlib_payload(data, page_bytes, page_bytes);
        if (!decoded || decoded->size() != page_bytes) {
            throw std::invalid_argument("Invalid compressed region page.");
        }
        page = std::move(*decoded);
    }

    Cell cell(size_t index) {
        if (page.empty()) {
            const auto& cells = input.at("cells");
            const auto found = cells.find(json(relative_position(size, index)).dump());
            if (found == cells.end() || !found->is_object() || found->empty()) {
                return {};
            }
            if (!found->contains("name") || !found->contains("properties")) {
                return {true, nullptr};
            }
            legacy.name = text_of(found->at("name"));
            legacy.properties = found->at("properties").get<decltype(legacy.properties)>();
            return {true, legacy.name.empty() ? nullptr : &legacy};
        }

        const auto i = index % page_cells;
        if ((page[i / 8] & byte(1 << (i % 8))) == byte{}) {
            return {};
        }
        const size_t id = std::to_integer<unsigned>(page[page_mask + 2 * i]) |
            (std::to_integer<unsigned>(page[page_mask + 2 * i + 1]) << 8);
        const auto* block = states && id < states->size() ? &(*states)[id] : nullptr;
        return {true, block && !block->name.empty() ? block : nullptr};
    }

    Dimensions size{};
    size_t volume = 1;

private:
    const json& input;
    std::shared_ptr<const BlockStateMapping> mapping;
    const BlockStateMapping::States* states = nullptr;
    size_t encoded_bytes = 0;
    std::vector<byte> page;
    BlockStateIdentity legacy;
};

string block_name(const BlockStateIdentity& block) {
    return block.name.starts_with("minecraft:") ? block.name.substr(10) : block.name;
}

json describe(const Cell& cell) {
    if (!cell.block) {
        return cell.observed ? "unmapped" : "unobserved";
    }
    const auto name = block_name(*cell.block);
    return cell.block->properties.empty() ? name : name + " " + json(cell.block->properties).dump();
}

}

json region_summary(const json& region, const json& items, ProgramWork& work) {
    RegionReader reader(region);
    size_t unknown = 0;
    size_t unmapped = 0;
    size_t air = 0;
    std::map<string, size_t> quantities;
    for (size_t start = 0; start < reader.volume; start += page_cells) {
        reader.load(start, work);
        for (size_t i = start; i < std::min(start + page_cells, reader.volume); ++i) {
            const auto cell = reader.cell(i);
            if (!cell.observed) {
                ++unknown;
            } else if (!cell.block) {
                ++unmapped;
            } else if (cell.air()) {
                ++air;
            } else {
                ++quantities[block_name(*cell.block)];
                if (quantities.size() > MAXIMUM_COLLECTION_ENTRIES) {
                    throw std::invalid_argument("More than 1024 materials. Select a smaller section.");
                }
            }
        }
    }

    json materials = json::object();
    for (const auto& [name, quantity] : quantities) {
        auto& row = materials[name];
        row["quantity"] = quantity;
        const auto definition = items.find(name);
        if (definition == items.end()) {
            continue;
        }
        const auto size = count(definition->is_object() ? definition->at("stack") : *definition, 99);
        if (!size) {
            throw std::invalid_argument("Stack sizes must be positive.");
        }
        const auto slots = (quantity + size - 1) / size;
        row["item"] = definition->is_object() ? text_of(definition->at("item")) : name;
        row["stacks"] = slots;
        row["boxes"] = (slots + 26) / 27;
    }

    return {{"materials", std::move(materials)}, {"total", reader.volume}, {"air", air}, {"unobserved", unknown}, {"unmapped", unmapped}};
}

json region_compare(const json& reference, const json& current, size_t limit, ProgramWork& work) {
    RegionReader left(reference);
    RegionReader right(current);
    if (left.size != right.size) {
        throw std::invalid_argument("Choose regions of equal size.");
    }

    json differences = json::object();
    size_t matched = 0;
    size_t missing = 0;
    size_t incorrect = 0;
    size_t unknown = 0;
    for (size_t start = 0; start < left.volume; start += page_cells) {
        left.load(start, work);
        right.load(start, work);
        for (size_t i = start; i < std::min(start + page_cells, left.volume); ++i) {
            const auto goal = left.cell(i);
            const auto actual = right.cell(i);
            string_view status;
            if (!goal.block || !actual.block) {
                ++unknown;
                status = "unknown";
            } else if (goal.block == actual.block || *goal.block == *actual.block) {
                ++matched;
                continue;
            } else if (actual.air() && !goal.air()) {
                ++missing;
                status = "missing";
            } else {
                ++incorrect;
                status = "incorrect";
            }

            if (differences.size() < limit) {
                const auto key = json(relative_position(left.size, i)).dump();
                differences[key] = {{"status", status}, {"reference", describe(goal)}, {"current", describe(actual)}};
            }
        }
    }

    return {
        {"total", left.volume},
        {"counts", {{"matching", matched}, {"missing", missing}, {"incorrect", incorrect}, {"unknown", unknown}}},
        {"completePercent", 100.0 * matched / left.volume},
        {"limited", left.volume - matched > differences.size()},
        {"differences", std::move(differences)}
    };
}

}
}
