// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketTestRun.hpp"
#include "control/PacketDraftStore.hpp"

#include <functional>

namespace m1tmc {

class PacketVariationWorkspace {
public:
    std::expected<PacketVariantBatch, std::string> generate(const PacketDraftStore& drafts, std::uint64_t id, const PacketVariationSettings& recipe);
    std::expected<std::uint64_t, std::string> stage(PacketDraftStore& drafts, std::string_view batch_id, std::size_t index) const;

    const std::optional<PacketVariantBatch>& snapshot() const;
    void clear();

private:
    std::optional<PacketVariantBatch> batch;
};

struct PacketVariationWorkspaceAccess {
    std::function<std::expected<PacketVariantBatch, std::string>(std::uint64_t, std::uint64_t, const PacketVariationSettings&)> generate;
    std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, std::string_view, std::size_t)> stage;
    std::function<std::expected<void, std::string>(std::uint64_t, std::string_view, const PacketTestRunOptions&)> run = {};
    std::function<std::string(std::uint64_t)> stop = {};
    std::function<PacketTestRunSnapshot()> test_run = {};
};

}
