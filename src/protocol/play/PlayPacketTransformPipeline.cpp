#include "protocol/play/PlayPacketTransformPipeline.hpp"

#include <expected>
#include <span>
#include <string>
#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::span;
using std::string;
using std::unexpected;

expected<PlayPacketTransformResult, PlayPacketTransformError> run_play_packet_transform_pipeline(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config, span<const PlayPacketTransformRule> rules) {
    for (const PlayPacketTransformRule& rule : rules) {
        if (rule.name.empty() || rule.apply == nullptr) {
            return unexpected(PlayPacketTransformError::InvalidRuleDefinition);
        }
    }

    PlayPacketTransformResult result = PlayPacketTransformResult::pass();
    for (const PlayPacketTransformRule& rule : rules) {
        const MinecraftPacket& current_packet = result.packet ? *result.packet : packet;
        auto decision = rule.apply(current_packet, context, config);
        if (!decision) {
            return unexpected(decision.error());
        }
        if (!decision->applied_rules.empty()) {
            return unexpected(PlayPacketTransformError::InvalidRuleResult);
        }

        switch (decision->action) {
            case PlayPacketTransformAction::Pass:
                if (decision->packet) {
                    return unexpected(PlayPacketTransformError::InvalidRuleResult);
                }
                break;
            case PlayPacketTransformAction::Modify:
                if (!decision->packet || decision->packet->identifier < 0) {
                    return unexpected(PlayPacketTransformError::InvalidRuleResult);
                }
                result.applied_rules.push_back(PlayPacketTransformRecord{string(rule.name), decision->action});
                result.action = PlayPacketTransformAction::Modify;
                result.packet = move(decision->packet);
                break;
            case PlayPacketTransformAction::Drop:
                if (decision->packet) {
                    return unexpected(PlayPacketTransformError::InvalidRuleResult);
                }
                result.applied_rules.push_back(PlayPacketTransformRecord{string(rule.name), decision->action});
                result.action = PlayPacketTransformAction::Drop;
                result.packet.reset();
                return result;
            default:
                return unexpected(PlayPacketTransformError::InvalidRuleResult);
        }
    }

    return result;
}

}
