// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct BlockStateIdentity {
    std::string name;
    std::map<std::string, std::string> properties;

    bool operator==(const BlockStateIdentity&) const = default;
};

struct BlockStateMapping {
    using States = std::vector<BlockStateIdentity>;

    std::map<std::pair<std::int32_t, std::string>, std::shared_ptr<const States>> releases;
    std::map<std::int32_t, std::shared_ptr<const States>> protocols;

    const States* states(std::int32_t protocol, std::string_view release = {}) const;
    const BlockStateIdentity* find(std::int32_t protocol, std::uint16_t state, std::string_view release = {}) const;
};

std::expected<BlockStateMapping, std::string> decode_block_state_reports(std::string_view text);
std::shared_ptr<const BlockStateMapping> builtin_block_states();
std::shared_ptr<const BlockStateMapping> available_block_states();

}
