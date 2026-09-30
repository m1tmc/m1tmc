#pragma once

#include "protocol/play/PlayPacketTransformAction.hpp"

#include <string>

namespace m1tmc {

struct PlayPacketTransformRecord {
    std::string rule_name;
    PlayPacketTransformAction action;
};

}
