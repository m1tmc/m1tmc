#include "control/ConsoleCommand.hpp"
#include "control/PacketMutation.hpp"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::move;
using std::uint64_t;
using std::vector;
using std::errc;
using std::expected;
using std::from_chars;
using std::istringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;

namespace {

expected<vector<byte>, string> parse_payload(string_view payload) {
    vector<byte> bytes;
    if (payload == "-") {
        return bytes;
    }
    if (payload.empty() || payload.size() % 2 != 0) {
        return unexpected("Payload must contain complete hexadecimal byte pairs.");
    }
    for (size_t index = 0; index < payload.size(); index += 2) {
        unsigned int value = 0;
        const auto parsed = from_chars(payload.data() + index, payload.data() + index + 2, value, 16);
        if (parsed.ec != errc{} || parsed.ptr != payload.data() + index + 2) {
            return unexpected("Payload contains an invalid hexadecimal byte.");
        }
        bytes.push_back(static_cast<byte>(value));
    }
    return bytes;
}

bool parse_positive_number(string_view text, uint64_t& number) {
    const auto parsed = from_chars(text.data(), text.data() + text.size(), number);
    return parsed.ec == errc{} && parsed.ptr == text.data() + text.size() && number != 0;
}

expected<ConsoleCommand, string> parse_draft_command(istringstream& input, const string& action) {
    ConsoleCommand command{ConsoleAction::DraftCreate};
    if (action == "compare-draft") command.action = ConsoleAction::DraftCompare;
    if (action == "reset-draft") command.action = ConsoleAction::DraftReset;
    if (action == "drafts") command.action = ConsoleAction::DraftList;
    if (action == "show-draft") command.action = ConsoleAction::DraftInspect;
    if (action == "set-field") command.action = ConsoleAction::DraftEditField;
    if (action == "edit-draft") command.action = ConsoleAction::DraftEdit;
    if (action == "send-draft") command.action = ConsoleAction::DraftSend;
    if (action == "delete-draft") command.action = ConsoleAction::DraftDelete;
    string session, number, payload, extra;
    if (!(input >> session) || !parse_positive_number(session, command.session)) {
        return unexpected("Session must be a positive integer.");
    }
    if (command.action == ConsoleAction::DraftList) {
        if (input >> extra) {
            return unexpected("Use: drafts <session>");
        }
        return command;
    }
    uint64_t identifier = 0;
    if (!(input >> number) || !parse_positive_number(number, identifier)) {
        return unexpected("A positive history sequence or draft ID is required.");
    }
    if (command.action == ConsoleAction::DraftCreate) {
        command.sequence = identifier;
    } else {
        command.draft_id = identifier;
    }
    if (command.action == ConsoleAction::DraftEditField) {
        std::getline(input >> std::ws, command.expression);
        const auto equals = command.expression.find('=');
        if (equals == string::npos || equals == 0 || equals + 1 == command.expression.size()) return unexpected("Use: set-field <session> <draft-id> <path>=<value>");
        return command;
    }
    if (command.action == ConsoleAction::DraftEdit) {
        if (!(input >> payload)) {
            return unexpected("Use: edit-draft <session> <draft-id> <hex-payload|->");
        }
        auto bytes = parse_payload(payload);
        if (!bytes) {
            return unexpected(bytes.error());
        }
        command.packet.payload = move(*bytes);
    }
    if (input >> extra) {
        return unexpected("Unexpected command arguments.");
    }
    return command;
}

}

expected<ConsoleCommand, string> parse_console_command(string_view text) {
    if (text.size() > 8192) {
        return unexpected("Command exceeds 8192 characters.");
    }
    istringstream input{string(text)};
    string action, session, direction, identifier, payload, extra;
    input >> action;
    if (action == "mutate" || action == "mutations" || action == "inspect-mutation" || action == "draft-mutation" || action == "export-mutations" || action == "mutation-script") {
        ConsoleCommand command{action == "mutate" ? ConsoleAction::MutationGenerate : action == "mutations" ? ConsoleAction::MutationList : action == "inspect-mutation" ? ConsoleAction::MutationInspect : action == "draft-mutation" ? ConsoleAction::MutationDraft : action == "export-mutations" ? ConsoleAction::MutationExport : ConsoleAction::MutationScript};
        if (!(input >> session) || !parse_positive_number(session, command.session)) return unexpected("A positive session number is required.");
        if (command.action == ConsoleAction::MutationGenerate) {
            if (!(input >> identifier) || !parse_positive_number(identifier, command.draft_id)) return unexpected("Use mutate <session> <draft-id> <field or bytes recipe>.");
            std::getline(input >> std::ws, command.expression);
            if (command.expression.empty()) return unexpected("A mutation recipe is required: field <path> <value,value,...> | field <path> boundaries | bytes <count> <seed> [offset].");
            return command;
        }
        if (command.action == ConsoleAction::MutationInspect || command.action == ConsoleAction::MutationDraft) {
            if (!(input >> identifier) || !parse_positive_number(identifier, command.sequence)) return unexpected("A positive case index from the current batch is required.");
            if (command.sequence > MAXIMUM_MUTATION_CASES) return unexpected("Case indices must be 1..64.");
        } else if (command.action == ConsoleAction::MutationExport || command.action == ConsoleAction::MutationScript) {
            if (!(input >> std::quoted(command.file_path)) || command.file_path.empty() || command.file_path.size() > 4096) return unexpected("A file path is required; quote paths containing spaces.");
        }
        if (input >> extra) return unexpected("Unexpected mutation command arguments.");
        return command;
    }
    if (action == "help" || action == "sessions") {
        if (input >> extra) {
            return unexpected("Unexpected command arguments.");
        }
        return ConsoleCommand{action == "help" ? ConsoleAction::Help : ConsoleAction::Sessions};
    }
    if (action == "set-field" || action == "draft" || action == "drafts" || action == "show-draft" || action == "edit-draft" || action == "send-draft" || action == "delete-draft" || action == "compare-draft" || action == "reset-draft") {
        return parse_draft_command(input, action);
    }
    if (action == "fingerprint-export" || action == "fingerprint-compare") {
        ConsoleCommand command{action == "fingerprint-export" ? ConsoleAction::FingerprintExport : ConsoleAction::FingerprintCompare};
        const string usage = action == "fingerprint-export" ? "Use: fingerprint-export <session|all> <path>" : "Use: fingerprint-compare <baseline-path> <session> [baseline-session]";
        if (command.action == ConsoleAction::FingerprintExport) {
            if (!(input >> session >> std::quoted(command.file_path)) || (session != "all" && !parse_positive_number(session, command.session))) return unexpected(usage);
        } else {
            if (!(input >> std::quoted(command.file_path) >> session) || !parse_positive_number(session, command.session)) return unexpected(usage);
            if (input >> identifier) if (!parse_positive_number(identifier, command.baseline_session)) return unexpected(usage);
        }
        if (command.file_path.empty() || command.file_path.size() > 1024 || (input >> extra) || std::ranges::any_of(command.file_path, [](unsigned char value) { return value < 32 || value == 127; })) return unexpected(usage);
        return command;
    }
    if (action == "fingerprint-packet") {
        ConsoleCommand command{ConsoleAction::FingerprintPacket};
        if (!(input >> identifier) || !parse_positive_number(identifier, command.evidence_id) || (input >> extra)) return unexpected("Use: fingerprint-packet <evidence-id>");
        return command;
    }
    if (action == "fingerprint" || action == "fingerprint-evidence") {
        ConsoleCommand command{action == "fingerprint" ? ConsoleAction::Fingerprint : ConsoleAction::FingerprintEvidence};
        if (input >> session) {
            if (!parse_positive_number(session, command.session) || (input >> extra)) return unexpected("Use: " + action + " [session]");
        }
        return command;
    }
    if (action == "entities" || action == "entity-history") {
        ConsoleCommand command{action == "entities" ? ConsoleAction::Entities : ConsoleAction::EntityHistory};
        if (!(input >> session) || !parse_positive_number(session, command.session)) return unexpected("Session must be a positive integer.");
        if (command.action == ConsoleAction::Entities) {
            if (input >> command.expression) {
                command.include_removed_entities = command.expression == "all";
                if (command.include_removed_entities) command.expression.clear();
                if (command.expression.size() > 128 || (input >> extra)) return unexpected("Use: entities <session> [all|name-or-uuid-or-id]");
            }
        } else {
            if (!(input >> identifier)) return unexpected("Use: entity-history <session> <entity-id> [generation]");
            const auto parsed = from_chars(identifier.data(), identifier.data() + identifier.size(), command.entity_id);
            if (parsed.ec != errc{} || parsed.ptr != identifier.data() + identifier.size() || command.entity_id < 0) return unexpected("Entity ID must be a nonnegative 32-bit integer.");
            string generation;
            if (input >> generation) {
                if (!parse_positive_number(generation, command.entity_generation) || (input >> extra)) return unexpected("Generation must be a positive integer.");
            }
        }
        return command;
    }
    if (action == "edit-held" || action == "set-held-field" || action == "reset-held" || action == "compare-held") {
        ConsoleCommand command{action == "edit-held" ? ConsoleAction::InterceptEdit : action == "set-held-field" ? ConsoleAction::InterceptEditField : action == "reset-held" ? ConsoleAction::InterceptReset : ConsoleAction::InterceptCompare};
        string sequence;
        if (!(input >> session >> sequence) || !parse_positive_number(session, command.session) || !parse_positive_number(sequence, command.sequence)) return unexpected("A positive session and held sequence are required.");
        if (command.action == ConsoleAction::InterceptEditField) {
            std::getline(input >> std::ws, command.expression);
            const auto equals = command.expression.find('=');
            if (equals == string::npos || equals == 0 || equals + 1 == command.expression.size()) return unexpected("Use: set-held-field <session> <sequence> <path>=<value>");
        } else {
            if (command.action == ConsoleAction::InterceptEdit) {
                if (!(input >> payload)) return unexpected("Use: edit-held <session> <sequence> <hex-payload|->");
                auto bytes = parse_payload(payload);
                if (!bytes) return unexpected(bytes.error());
                command.packet.payload = move(*bytes);
            }
            if (input >> extra) return unexpected("Unexpected command arguments.");
        }
        return command;
    }
    if (action == "intercept" || action == "held" || action == "forward-held" || action == "drop-held" || action == "intercept-off") {
        ConsoleCommand command{ConsoleAction::InterceptArm};
        if (action == "held") command.action = ConsoleAction::InterceptInspect;
        if (action == "forward-held") command.action = ConsoleAction::InterceptForward;
        if (action == "drop-held") command.action = ConsoleAction::InterceptDrop;
        if (action == "intercept-off") command.action = ConsoleAction::InterceptOff;
        if (!(input >> session) || !parse_positive_number(session, command.session)) return unexpected("Session must be a positive integer.");
        if (command.action == ConsoleAction::InterceptArm) {
            if (!(input >> direction >> identifier)) return unexpected("Use: intercept <session> <c2s|s2c> <packet-id> [timeout-ms]");
            const auto filter = parse_console_command("send " + session + " " + direction + " " + identifier + " -");
            if (!filter) return unexpected(filter.error());
            command.direction = filter->direction;
            command.packet.identifier = filter->packet.identifier;
            string timeout;
            if (input >> timeout) {
                if (!parse_positive_number(timeout, command.timeout_ms) || command.timeout_ms < 100 || command.timeout_ms > 30000) return unexpected("Interception timeout must be 100..30000 milliseconds.");
            }
        } else if (command.action == ConsoleAction::InterceptForward || command.action == ConsoleAction::InterceptDrop) {
            string sequence;
            if (!(input >> sequence) || !parse_positive_number(sequence, command.sequence)) return unexpected("A positive held sequence is required.");
        }
        if (input >> extra) return unexpected("Unexpected command arguments.");
        return command;
    }
    if (action == "history" || action == "inspect" || action == "replay") {
        ConsoleCommand command{action == "history" ? ConsoleAction::History : action == "inspect" ? ConsoleAction::Inspect : ConsoleAction::Replay};
        if (!(input >> session)) {
            return unexpected("A session number is required.");
        }
        const auto parsed = from_chars(session.data(), session.data() + session.size(), command.session);
        if (parsed.ec != errc{} || parsed.ptr != session.data() + session.size() || command.session == 0) {
            return unexpected("Session must be a positive integer.");
        }
        if (command.action == ConsoleAction::History) {
            if (!(input >> direction)) {
                return command;
            }
            if (!(input >> identifier) || (input >> extra)) {
                return unexpected("Use: history <session> [<c2s|s2c> <packet-id>]");
            }
            const auto filter = parse_console_command("send " + session + " " + direction + " " + identifier + " -");
            if (!filter) {
                return unexpected(filter.error());
            }
            command.direction = filter->direction;
            command.packet.identifier = filter->packet.identifier;
            command.filtered = true;
            return command;
        }
        string sequence;
        if (!(input >> sequence) || (input >> extra)) {
            return unexpected("Use: inspect|replay <session> <sequence>");
        }
        const auto number = from_chars(sequence.data(), sequence.data() + sequence.size(), command.sequence);
        if (number.ec != errc{} || number.ptr != sequence.data() + sequence.size() || command.sequence == 0) {
            return unexpected("Sequence must be a positive integer.");
        }
        return command;
    }
    if (action != "send" || !(input >> session >> direction >> identifier >> payload) || (input >> extra)) {
        return unexpected("Use: send <session> <c2s|s2c> <packet-id> <hex-payload|->");
    }
    ConsoleCommand command{ConsoleAction::Send};
    const auto parsed_session = from_chars(session.data(), session.data() + session.size(), command.session);
    if (parsed_session.ec != errc{} || parsed_session.ptr != session.data() + session.size() || command.session == 0) {
        return unexpected("Session must be a positive integer.");
    }
    if (direction != "c2s" && direction != "s2c") {
        return unexpected("Direction must be c2s or s2c.");
    }
    command.direction = direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
    string_view id = identifier;
    const bool hexadecimal = id.starts_with("0x") || id.starts_with("0X");
    if (hexadecimal) {
        id.remove_prefix(2);
    }
    if (id.empty()) {
        return unexpected("Packet ID is missing.");
    }
    const auto parsed_id = from_chars(id.data(), id.data() + id.size(), command.packet.identifier, hexadecimal ? 16 : 10);
    if (parsed_id.ec != errc{} || parsed_id.ptr != id.data() + id.size() || command.packet.identifier < 0) {
        return unexpected("Packet ID must be a nonnegative 32-bit integer.");
    }
    auto bytes = parse_payload(payload);
    if (!bytes) {
        return unexpected(bytes.error());
    }
    command.packet.payload = move(*bytes);
    return command;
}

}
