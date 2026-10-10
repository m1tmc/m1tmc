#pragma once

#include "control/PacketMutation.hpp"
#include "control/PacketDraftStore.hpp"

#include <functional>

namespace m1tmc {

class MutationWorkspace {
public:
    std::expected<PacketMutationBatch, std::string> generate(const PacketDraftStore& drafts, std::uint64_t id, const PacketMutationRecipe& recipe);
    std::expected<std::uint64_t, std::string> stage(PacketDraftStore& drafts, std::string_view batch_id, std::size_t index) const;
    const std::optional<PacketMutationBatch>& snapshot() const;
    void clear();

private:
    std::optional<PacketMutationBatch> batch;
};

struct MutationWorkspaceAccess {
    std::function<std::expected<PacketMutationBatch, std::string>(std::uint64_t, std::uint64_t, const PacketMutationRecipe&)> generate;
    std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, std::string_view, std::size_t)> stage;
};

}
