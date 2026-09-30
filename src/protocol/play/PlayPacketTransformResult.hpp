#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/play/PlayPacketTransformAction.hpp"

#include <optional>
#include <utility>

namespace m1tmc {

struct PlayPacketTransformResult {
    PlayPacketTransformAction action;
    std::optional<MinecraftPacket> packet;

    static PlayPacketTransformResult pass() {
        return PlayPacketTransformResult{PlayPacketTransformAction::Pass, std::nullopt};
    }

    static PlayPacketTransformResult modify(MinecraftPacket packet) {
        return PlayPacketTransformResult{PlayPacketTransformAction::Modify, std::move(packet)};
    }

    static PlayPacketTransformResult drop() {
        return PlayPacketTransformResult{PlayPacketTransformAction::Drop, std::nullopt};
    }
};

}
