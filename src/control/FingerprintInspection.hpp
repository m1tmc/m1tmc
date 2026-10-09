#pragma once

#include "research/FingerprintCollector.hpp"
#include "research/FingerprintAnalysis.hpp"

#include <string>

namespace m1tmc {

std::string describe_fingerprint(const FingerprintSnapshot& snapshot);
std::string describe_fingerprint_report(const FingerprintReport& report);
std::string describe_fingerprint_packet(const FingerprintEvidence& evidence);

}
