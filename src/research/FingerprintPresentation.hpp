// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintAnalysis.hpp"

namespace m1tmc {

std::vector<std::string> describe_fingerprint_support(const FingerprintFinding& finding, const FingerprintSnapshot& snapshot, bool details);

}
