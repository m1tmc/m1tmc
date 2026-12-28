// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintAnalysis.hpp"
#include "research/FingerprintCollector.hpp"

#include <string>

namespace m1tmc {

std::string describe_fingerprint_report(const FingerprintReport& report, const FingerprintSnapshot& snapshot = {});
std::string describe_fingerprint_packet(const FingerprintEvidence& evidence);

}
