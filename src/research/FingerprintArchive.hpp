// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/FingerprintAnalysis.hpp"

#include <expected>
#include <filesystem>

namespace m1tmc {

struct FingerprintArchive {
    FingerprintSnapshot snapshot;
    std::string target;
    std::uint64_t session = 0;
    std::int64_t saved_at_unix_us = 0;
};

std::vector<std::uint64_t> fingerprint_sessions(const FingerprintSnapshot& snapshot);
std::expected<FingerprintArchive, std::string> make_fingerprint_archive(
    const FingerprintSnapshot& snapshot, std::uint64_t session = 0, std::string target = {});
std::expected<std::string, std::string> encode_fingerprint_archive(const FingerprintArchive& archive);
std::expected<FingerprintArchive, std::string> decode_fingerprint_archive(std::string_view text);
std::expected<FingerprintArchive, std::string> load_fingerprint_archive(const std::filesystem::path& path);
std::expected<void, std::string> save_fingerprint_archive(const std::filesystem::path& path, const FingerprintArchive& archive);

}
