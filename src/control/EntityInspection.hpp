#pragma once

#include "research/EntityTracker.hpp"

#include <string>

namespace m1tmc {

std::string describe_entities(const EntitySnapshot& snapshot);
std::string describe_entity_history(const EntityHistorySnapshot& snapshot);

}
