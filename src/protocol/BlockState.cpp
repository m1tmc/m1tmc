// SPDX-License-Identifier: MPL-2.0

#include "BlockState.hpp"

#include "BlockStateData.hpp"
#include "ProtocolVersion.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace m1tmc {

namespace {

constexpr std::size_t maximum_block_metadata_bytes = 64 * 1024 * 1024;
constexpr std::size_t maximum_catalog_states = 9 * 65536;

std::mutex mapping_mutex;
std::shared_ptr<const BlockStateMapping> published_mapping;

}

const BlockStateMapping::States* BlockStateMapping::states(std::int32_t protocol, std::string_view release) const {
    if (!release.empty()) {
        const auto found = releases.find({protocol, std::string(release)});

        return found != releases.end() ? found->second.get() : nullptr;
    }

    const auto found = protocols.find(protocol);

    return found != protocols.end() ? found->second.get() : nullptr;
}

const BlockStateIdentity* BlockStateMapping::find(std::int32_t protocol, std::uint16_t state, std::string_view release) const {
    const auto* values = states(protocol, release);

    if (!values || state >= values->size() || (*values)[state].name.empty()) {
        return nullptr;
    }

    return &(*values)[state];
}

namespace {

using Identities = std::unordered_map<nlohmann::json, std::shared_ptr<const BlockStateIdentity>>;

BlockStateIdentity decode_identity(const nlohmann::json& row) {
    if (row.is_null()) {
        return {};
    }

    if (
        !row.is_array() ||
        row.size() != 2 ||
        !row[1].is_object() ||
        row[1].size() > 32
    ) {
        throw std::runtime_error("A block state has invalid properties.");
    }

    BlockStateIdentity identity{row[0].get<std::string>(), {}};

    if (
        !identity.name.starts_with("minecraft:") ||
        identity.name.size() <= 10 ||
        identity.name.size() > 128 ||
        identity.name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", 10) != std::string::npos
    ) {
        throw std::runtime_error("A block state has an invalid Minecraft name.");
    }

    for (const auto& [name, value] : row[1].items()) {
        const auto& property = value.get_ref<const std::string&>();

        if (
            name.empty() ||
            name.size() > 64 ||
            property.empty() ||
            property.size() > 64 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos ||
            property.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos
        ) {
            throw std::runtime_error("A block state has an invalid property name or value.");
        }

        identity.properties.emplace_hint(identity.properties.end(), name, property);
    }

    return identity;
}

std::shared_ptr<const BlockStateMapping::States> decode_table(nlohmann::json& states, std::size_t& total_states, Identities& identities) {
    if (
        !states.is_array() ||
        states.empty() ||
        states.size() > 65536 ||
        states.size() > maximum_catalog_states - total_states
    ) {
        throw std::runtime_error("Block-state tables exceed the catalog limits.");
    }

    total_states += states.size();
    BlockStateMapping::StateIndex index;
    index.reserve(states.size());

    for (auto& state : states) {
        const auto [entry, inserted] = identities.try_emplace(std::move(state));

        if (inserted) {
            entry->second = std::make_shared<const BlockStateIdentity>(decode_identity(entry->first));
        }

        index.push_back(entry->second);
    }

    if (index.front()->name != "minecraft:air") {
        throw std::runtime_error("The block-state table must identify air at state zero.");
    }

    return std::make_shared<const BlockStateMapping::States>(std::views::transform(std::move(index), BlockStateMapping::ReadState{}));
}

}

std::expected<BlockStateMapping, std::string> decode_block_state_reports(std::string_view text) {
    if (text.size() > maximum_block_metadata_bytes) {
        return std::unexpected("Block metadata exceeds the 64 MiB limit.");
    }

    try {
        using Event = nlohmann::json::parse_event_t;
        Identities identities;
        std::vector<std::shared_ptr<const BlockStateMapping::States>> tables;
        std::size_t total_states = 0;
        bool reading_tables = false;

        const auto document = nlohmann::json::parse(text, [&](int depth, Event event, nlohmann::json& value) {
            if (depth > 12) {
                throw std::runtime_error("Geometry nesting exceeds the limit.");
            }

            if (depth == 1 && event == Event::key) {
                reading_tables = value == "tables";
            } else if (reading_tables && depth == 2 && event == Event::array_end) {
                tables.push_back(decode_table(value, total_states, identities));
                value = nullptr;
            }

            return true;
        });

        if (
            document.at("format") != 2 ||
            !document.at("tables").is_array() ||
            document.at("tables").size() != tables.size() ||
            !document.at("releases").is_array()
        ) {
            return std::unexpected("The block-state metadata format is unsupported.");
        }

        BlockStateMapping result;

        for (const auto& report : document.at("releases")) {
            const auto release = report.at("release").get<std::string>();

            if (!report.at("protocol").is_number_integer() || !report.at("table").is_number_integer()) {
                return std::unexpected("Release protocols and table references must be integers.");
            }

            const auto protocol_value = report.at("protocol").get<std::int64_t>();
            const auto table = report.at("table").get<std::int64_t>();

            if (
                protocol_value < 0 ||
                protocol_value > 1000000 ||
                table < 0 ||
                static_cast<std::size_t>(table) >= tables.size()
            ) {
                return std::unexpected("A release references an unsupported protocol or missing block-state table.");
            }

            const auto protocol = static_cast<std::int32_t>(protocol_value);
            const auto* definition = get_protocol_definition(protocol);

            if (
                !definition ||
                std::find(definition->minecraft_releases.begin(), definition->minecraft_releases.end(), release) == definition->minecraft_releases.end() ||
                !result.releases.emplace(std::pair{protocol, release}, tables[table]).second
            ) {
                return std::unexpected("The metadata contains an unsupported or duplicate Minecraft release.");
            }

            const bool legacy = definition->chunks && definition->chunks->legacy_numeric_states();

            if (definition->chunks) {
                const auto maximum_states = static_cast<std::size_t>(definition->chunks->maximum_state) + 1;

                if (tables[table]->size() > maximum_states || (!legacy && tables[table]->size() != maximum_states)) {
                    return std::unexpected("The block-state count does not match the verified terrain layout.");
                }
            }

            if (legacy) {
                if (tables[table]->size() % 16) {
                    return std::unexpected("Legacy metadata tables must contain complete numeric block slots.");
                }

                for (std::size_t state = 0; state < tables[table]->size(); ++state) {
                    const auto& identity = (*tables[table])[state];

                    if (identity.name.empty()) {
                        continue;
                    }

                    if (
                        identity.properties.size() != 2 ||
                        !identity.properties.contains("block_id") ||
                        !identity.properties.contains("metadata") ||
                        identity.properties.at("block_id") != std::to_string(state >> 4) ||
                        identity.properties.at("metadata") != std::to_string(state & 15)
                    ) {
                        return std::unexpected("A legacy state must preserve its exact numeric block ID and metadata.");
                    }
                }
            } else if (!tables[table]->front().properties.empty() || std::ranges::any_of(*tables[table], [](const auto& state) { return state.name.empty(); })) {
                return std::unexpected("Flattened block-state tables must contain complete named identities.");
            }
        }

        for (const auto& protocol : supported_protocols()) {
            if (protocol.minecraft_releases.empty()) {
                continue;
            }

            std::shared_ptr<const BlockStateMapping::States> common;
            bool complete = true;

            for (const auto& release : protocol.minecraft_releases) {
                const auto found = result.releases.find({protocol.version, std::string(release)});

                if (found == result.releases.end() ||
                    (common && common != found->second && !std::ranges::equal(*common, *found->second))) {
                    complete = false;
                    break;
                }

                common = found->second;
            }

            if (complete && common) {
                result.protocols.emplace(protocol.version, std::move(common));
            }
        }

        if (result.releases.empty()) {
            return std::unexpected("No supported block-state mappings were found.");
        }

        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    } catch (const std::exception&) {
        return std::unexpected("Invalid block-state metadata.");
    }
}

std::shared_ptr<const BlockStateMapping> available_block_states() {
    const std::lock_guard lock(mapping_mutex);

    return published_mapping;
}

std::shared_ptr<const BlockStateMapping> builtin_block_states() {
    static const auto mapping = []() -> std::shared_ptr<const BlockStateMapping> {
        const auto& data = protocol_data::BLOCK_STATES;
        const auto size = sizeof(data);

        if (size < 18) {
            return {};
        }

        std::uint32_t length = 0;

        for (int index = 0; index < 4; ++index) {
            length |= static_cast<std::uint32_t>(data[size - 4 + index]) << (index * 8);
        }

        if (!length || length > maximum_block_metadata_bytes) {
            return {};
        }

        std::string text(length, '\0');
        z_stream stream{};
        stream.next_in = const_cast<unsigned char*>(data);
        stream.avail_in = static_cast<uInt>(size);
        stream.next_out = reinterpret_cast<unsigned char*>(text.data());
        stream.avail_out = length;

        if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK) {
            return {};
        }

        const auto result = inflate(&stream, Z_FINISH);
        const bool complete = result == Z_STREAM_END && stream.total_out == length && stream.avail_in == 0;
        inflateEnd(&stream);

        if (!complete) {
            return {};
        }

        auto decoded = decode_block_state_reports(text);

        return decoded ? std::make_shared<const BlockStateMapping>(std::move(*decoded)) : nullptr;
    }();

    {
        const std::lock_guard lock(mapping_mutex);

        published_mapping = mapping;
    }

    return mapping;
}

}
