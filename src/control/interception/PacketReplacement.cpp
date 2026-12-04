// SPDX-License-Identifier: MPL-2.0

#include "control/PacketReplacement.hpp"

#include "control/ExperimentValue.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::nullopt;
using std::optional;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::milliseconds;

expected<void, string> PacketReplacement::arm(const PacketReplacementRequest& selected, const PacketContext& context, uint64_t timeout_ms, Clock::time_point now, ExecutionPermission allowed) {
    if (allowed && !allowed->load()) {
        return unexpected("Replacement was cancelled before arming.");
    }

    if (request) {
        return unexpected("A script replacement is already armed.");
    }

    if (timeout_ms < MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS || timeout_ms > MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS) {
        return unexpected("Replacement timeout must be 100..10000 milliseconds.");
    }

    const auto& replacement = selected.packet;

    if (replacement.payload.size() > MAXIMUM_PAYLOAD_BYTES) {
        return unexpected("Script replacements are limited to 4 KiB.");
    }

    auto validated = selected;

    if (selected.rule) {
        const auto& rule = *selected.rule;

        if (rule.payload && !rule.edits.empty()) {
            return unexpected("Choose raw payload replacement or structured assignments, not both.");
        }

        nlohmann::json source{
            {"input", rule.input},
            {"condition", rule.condition},
            {"decision", rule.decision},
            {"continuous", rule.continuous}
        };

        if (rule.payload) {
            source["payload"] = *rule.payload;
        } else if (rule.decision == "modify") {
            source["edits"] = nlohmann::json::array();

            for (const auto& edit : rule.edits) {
                source["edits"].push_back({{"field", edit.field}, {"value", edit.value}});
            }
        }

        const auto valid = parse_packet_replacement_rule(source);

        if (!valid) {
            return unexpected(valid.error());
        }

        validated.rule = *valid;

        if (context.state != ProtocolState::Play ||
            !is_supported_interception_protocol(context.protocol_version) ||
            (context.direction != PacketDirection::ClientToServer && context.direction != PacketDirection::ServerToClient) ||
            replacement.identifier < 0 ||
            is_play_state_transition_packet(replacement.identifier, context)) {
            return unexpected("Interception requires a nonnegative packet ID in Play.");
        }
    } else {
        const auto encoded = encode_injected_packet(replacement, context, nullopt);

        if (!encoded) {
            return unexpected(encoded.error());
        }

        const auto decoded = decode_packet_structure(replacement, context);

        if (decoded.status == StructuredDecodeStatus::Malformed) {
            return unexpected("Replacement packet layout is malformed.");
        }
    }

    permission = std::move(allowed);
    request = std::move(validated);
    selected_context = context;
    replacement_deadline = selected.rule && selected.rule->continuous ? Clock::time_point::max() : now + milliseconds(timeout_ms);

    return {};
}

PacketReplacementResult PacketReplacement::offer(const MinecraftPacket& outgoing, const PacketContext& context, uint64_t sequence, vector<byte> frame, optional<int32_t> compression, Clock::time_point now, const PlayPacketEvent* event) {
    PacketReplacementResult result;
    result.frame = std::move(frame);

    if (!request) {
        return result;
    }

    if (permission && !permission->load()) {
        cancel();
        result.completion = unexpected("Replacement cancelled; packet forwarded unchanged.");

        return result;
    }

    if (now >= replacement_deadline) {
        cancel();
        result.completion = unexpected("Replacement timed out; packet forwarded unchanged.");

        return result;
    }

    if (context.protocol_version != selected_context.protocol_version || context.state != selected_context.state) {
        cancel();
        result.completion = unexpected("Replacement protocol context changed; packet forwarded unchanged.");

        return result;
    }

    if (context.direction != selected_context.direction || outgoing.identifier != request->packet.identifier) {
        return result;
    }

    const auto fail = [&](const string& message) {
        result.selected = true;
        result.completion = unexpected(message + "; packet forwarded unchanged.");
        result.decision = "script_replacement_failed";
        cancel();
    };

    MinecraftPacket replacement = request->packet;
    string decision = "modify";
    bool predicate_matched = true;

    if (request->rule) {
        const auto& rule = *request->rule;

        if (!event ||
            event->origin != PlayPacketOrigin::Received ||
            event->injected ||
            event->delivery ||
            event->interception ||
            event->replay_of ||
            event->draft_id ||
            outgoing.payload.size() > MAXIMUM_PAYLOAD_BYTES ||
            event->original.identifier != outgoing.identifier ||
            event->original.context.protocol_version != context.protocol_version ||
            event->original.context.state != context.state ||
            event->original.context.direction != context.direction ||
            event->original.payload != outgoing.payload) {
            fail("Interception requires an original received packet within 4 KiB");

            return result;
        }

        ExperimentInputs inputs;

        if (rule.reads_packet) {
            auto packet = experiment_packet_value(*event);

            if (!packet) {
                fail(packet.error());

                return result;
            }

            inputs.emplace(rule.input, std::move(*packet));
        }

        const auto condition = evaluate_experiment_input(rule.condition, {}, false, inputs);

        if (!condition || !condition->is_boolean()) {
            fail(condition ? "Interception condition must be boolean" : condition.error());

            return result;
        }

        predicate_matched = condition->get<bool>();
        decision = predicate_matched ? rule.decision : "pass";

        if (decision == "modify") {
            replacement = outgoing;
        }

        if (decision == "modify" && rule.payload) {
            const auto payload = evaluate_experiment_input(*rule.payload, {}, false, inputs);

            if (!payload || !experiment_input_matches(*payload, "bytes") || payload->size() > MAXIMUM_PAYLOAD_BYTES) {
                fail(payload ? "Raw Modify requires Bytes within 4 KiB" : payload.error());

                return result;
            }

            replacement.payload.clear();
            replacement.payload.reserve(payload->size());

            for (const auto& value : *payload) {
                replacement.payload.push_back(static_cast<byte>(value.get<unsigned>()));
            }
        } else if (decision == "modify") {
            vector<PacketFieldAssignment> assignments;

            for (const auto& edit : rule.edits) {
                auto value = evaluate_experiment_input(edit.value, {}, false, inputs);

                if (!value) {
                    fail(value.error());

                    return result;
                }

                assignments.push_back({edit.field, std::move(*value)});
            }

            const auto edited = edit_packet_fields(outgoing, context, assignments, MAXIMUM_PAYLOAD_BYTES);

            if (!edited) {
                fail(edited.error());

                return result;
            }

            replacement.payload = *edited;
        }
    }

    optional<vector<byte>> encoded;

    if (decision == "modify") {
        const auto frame = encode_injected_packet(replacement, context, compression);

        if (!frame || replacement.payload.size() > MAXIMUM_PAYLOAD_BYTES) {
            fail(frame ? "Replacement exceeds 4 KiB" : frame.error());

            return result;
        }

        encoded = *frame;
    }

    if (permission && !permission->load()) {
        fail("Replacement cancelled");

        return result;
    }

    if (request->rule && !request->rule->continuous && !predicate_matched) {
        return result;
    }

    if (decision == "modify") {
        result.frame = std::move(*encoded);
        result.replacement = std::move(replacement);
    } else if (decision == "drop") {
        result.frame.clear();
    }

    result.selected = predicate_matched;

    if (decision == "modify") {
        result.decision = "script_replaced";
    } else if (decision == "drop") {
        result.decision = "script_dropped";
    } else {
        result.decision = "script_passed";
    }

    result.completion = sequence;

    if (!request->rule || !request->rule->continuous) {
        cancel();
    }

    return result;
}

bool PacketReplacement::active() const {
    return request.has_value();
}

bool PacketReplacement::permission_revoked() const {
    return permission && !permission->load();
}

PacketReplacement::Clock::time_point PacketReplacement::deadline() const {
    return replacement_deadline;
}

void PacketReplacement::cancel() {
    request.reset();
    permission.reset();
}

}
