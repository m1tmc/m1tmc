// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintCollector.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class FingerprintFindingKind { Advertised, Observed, Inferred, Conflict };
enum class FingerprintConfidence { Low, Medium };

struct FingerprintSignatureMatch {
    std::string signature;
    std::string signal;
    std::string value;
    std::string source;
    std::vector<std::uint64_t> evidence_ids;
};

struct FingerprintFinding {
    std::uint64_t session = 0;
    FingerprintFindingKind kind = FingerprintFindingKind::Observed;
    std::string key;
    std::string value;
    std::string reason;
    std::optional<FingerprintConfidence> confidence;
    std::vector<std::uint64_t> evidence_ids;
    std::vector<FingerprintSignatureMatch> signature_matches = {};
};

struct FingerprintAnalysisLimits {
    std::size_t evidence = 128;
    std::size_t value_bytes = 512;
    std::size_t findings = 1024;
    bool signatures = true;
    bool contextual = true;
};

struct FingerprintReport {
    bool enabled = false;
    FingerprintStats stats;
    std::size_t analyzed_evidence = 0;
    std::size_t omitted_evidence = 0;
    std::size_t omitted_findings = 0;
    std::vector<FingerprintFinding> findings;
    std::string signature_catalog;
};

std::string_view fingerprint_finding_kind_name(FingerprintFindingKind kind);
std::string_view fingerprint_confidence_name(FingerprintConfidence confidence);
FingerprintReport analyze_fingerprint(const FingerprintSnapshot& snapshot, FingerprintAnalysisLimits limits = {});

}
