// SPDX-License-Identifier: MPL-2.0

#include "control/PacketVariationWorkspace.hpp"

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

expected<PacketVariantBatch, string> PacketVariationWorkspace::generate(const PacketDraftStore& drafts, uint64_t id, const PacketVariationSettings& recipe) {
    const auto draft = drafts.find(id);

    if (!draft) {
        return unexpected("Draft does not exist in this session.");
    }

    const PacketVariationSource source{draft->id, draft->source_sequence, draft->context, draft->packet};
    const auto generated = generate_packet_variants(source, recipe);

    if (!generated) {
        return unexpected(generated.error());
    }

    batch = *generated;

    return *batch;
}

expected<uint64_t, string> PacketVariationWorkspace::stage(PacketDraftStore& drafts, string_view batch_id, size_t index) const {
    if (!batch || batch->id != batch_id) {
        return unexpected("Packet variants changed or are unavailable. Generate a new preview.");
    }

    if (!index || index > batch->cases.size()) {
        return unexpected("Select a case from the current set of packet variants.");
    }

    const auto& item = batch->cases[index - 1];

    if (!packet_variant_can_stage(item)) {
        return unexpected("Rejected cases cannot be copied to drafts: " + item.reason);
    }

    const auto& source = batch->source;
    const auto created = drafts.create({source.source_sequence, source.context, source.packet, false});

    if (!created) {
        return unexpected(created.error());
    }

    const auto edited = drafts.edit(*created, item.packet->payload);

    if (!edited) {
        drafts.erase(*created);

        return unexpected(edited.error());
    }

    return *created;
}

const std::optional<PacketVariantBatch>& PacketVariationWorkspace::snapshot() const {
    return batch;
}

void PacketVariationWorkspace::clear() {
    batch.reset();
}

}
