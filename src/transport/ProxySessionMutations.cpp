#include "transport/ProxySession.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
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

string ProxySession::execute_mutation_command(const ConsoleCommand& command) {
    if (connection_closed) return "Session is no longer active.";
    if (command.action == ConsoleAction::MutationGenerate) {
        const auto recipe = parse_packet_mutation_recipe(command.expression);
        if (!recipe) return recipe.error();
        const auto generated = generate_mutations(command.draft_id, *recipe);
        return generated ? describe_packet_mutations(*generated) : generated.error();
    }
    const auto& batch = mutation_workspace.snapshot();
    if (!batch) return "No mutation batch in this session. Use mutate <session> <draft-id> <recipe>.";
    if (command.action == ConsoleAction::MutationList) return describe_packet_mutations(*batch);
    if (command.action == ConsoleAction::MutationInspect) return describe_packet_mutation_case(*batch, static_cast<size_t>(command.sequence));
    if (command.action == ConsoleAction::MutationDraft) {
        const auto created = stage_mutation(batch->id, static_cast<size_t>(command.sequence));
        return created ? "Created draft " + to_string(*created) + " from case " + to_string(command.sequence) + ". Nothing sent; use show-draft or compare-draft to review it." : created.error();
    }
    if (command.action == ConsoleAction::MutationExport) {
        const auto saved = save_packet_mutations(command.file_path, *batch);
        return saved ? "Saved mutation batch with source, recipe and all cases. Nothing sent." : saved.error();
    }
    if (command.action == ConsoleAction::MutationScript) {
        const auto saved = save_packet_mutation_script(command.file_path, *batch);
        return saved ? "Saved script; rejected cases omitted. Nothing run or sent. Use script-check before an explicit script-run." : saved.error();
    }
    return "Unsupported mutation command.";
}

}
