// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintArchive.hpp"

namespace m1tmc {

enum class FingerprintChangeKind { Added, NotObserved, Changed, Unchanged };

struct FingerprintChange {
    FingerprintFindingKind kind = FingerprintFindingKind::Observed;
    std::string key;
    FingerprintChangeKind change = FingerprintChangeKind::Unchanged;
    std::vector<FingerprintFinding> before;
    std::vector<FingerprintFinding> after;
};

struct FingerprintComparison {
    FingerprintArchive before;
    FingerprintArchive after;
    std::vector<FingerprintChange> changes;
};

std::string_view fingerprint_change_name(FingerprintChangeKind change);
std::expected<FingerprintComparison, std::string> compare_fingerprint_archives(
    const FingerprintArchive& before, const FingerprintArchive& after, std::uint64_t before_session = 0, std::uint64_t after_session = 0);
std::string describe_fingerprint_change(const FingerprintComparison& comparison, const FingerprintChange& change);
std::string describe_fingerprint_comparison(const FingerprintComparison& comparison);

}
