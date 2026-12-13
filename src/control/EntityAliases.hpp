// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_ENTITY_ALIASES = 4096;
inline constexpr std::size_t MAXIMUM_ENTITY_ALIAS_BYTES = 96;

struct EntityAliasServer {
    std::string host;
    std::uint16_t port = 0;

    bool operator==(const EntityAliasServer&) const = default;
};

class EntityAliases {
public:
    std::expected<void, std::string> load(std::filesystem::path file);

    std::optional<std::string> find(const EntityAliasServer& server, std::string_view uuid) const;
    std::vector<std::string> matching_uuids(const EntityAliasServer& server, std::string_view filter) const;

    std::expected<void, std::string> set(const EntityAliasServer& server, std::string_view uuid, std::string_view label);

private:
    using Key = std::pair<std::string, std::string>;

    std::filesystem::path file;
    std::map<Key, std::string> entries;
    bool writable = false;
};

std::filesystem::path default_entity_aliases_path();
std::optional<std::string> canonical_entity_uuid(std::string_view text);
std::optional<std::string> entity_alias_server_key(const EntityAliasServer& server);

}
