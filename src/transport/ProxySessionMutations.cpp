#include "transport/ProxySession.hpp"

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

expected<PacketMutationBatch, string> ProxySession::generate_mutations(uint64_t id, const PacketMutationRecipe& recipe) {
    if (connection_closed) return unexpected("Session is no longer active.");
    const auto draft = packet_drafts.find(id);
    if (!draft) return unexpected("Draft does not exist in this session.");
    if (draft->context.protocol_version != client_protocol_version || draft->context.state != protocol_state) return unexpected("Draft context no longer matches the active session.");
    return mutation_workspace.generate(packet_drafts, id, recipe);
}

expected<uint64_t, string> ProxySession::stage_mutation(string_view batch_id, size_t index) {
    if (connection_closed) return unexpected("Session is no longer active.");
    const auto& batch = mutation_workspace.snapshot();
    if (!batch || batch->source.context.protocol_version != client_protocol_version || batch->source.context.state != protocol_state) return unexpected("Mutation context no longer matches the active session.");
    return mutation_workspace.stage(packet_drafts, batch_id, index);
}

}
