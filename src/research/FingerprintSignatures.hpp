// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/CommandEvidence.hpp"
#include "research/FingerprintAnalysis.hpp"

#include <span>
#include <string_view>

namespace m1tmc {

inline constexpr std::string_view FINGERPRINT_SIGNATURE_CATALOG = "m18.7-1";

struct FingerprintCommandTree {
    const FingerprintEvidence* evidence;
    CommandEvidence commands;
};

void append_fingerprint_signatures(FingerprintReport& report, std::span<const FingerprintEvidence* const> evidence,
    std::span<const FingerprintCommandTree> commands, FingerprintAnalysisLimits limits);

}
