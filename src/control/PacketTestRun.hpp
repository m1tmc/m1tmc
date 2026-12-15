// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketTestRunAnalysis.hpp"
#include "control/ExecutionPermission.hpp"
#include "control/PacketVariation.hpp"
#include "control/SessionSnapshot.hpp"
#include "events/PlayPacketEvent.hpp"

#include <boost/asio/io_context.hpp>

#include <functional>
#include <memory>

namespace m1tmc {

inline constexpr std::uint64_t DEFAULT_TEST_RUN_DELAY_MS = 250;
inline constexpr std::uint64_t MAXIMUM_TEST_RUN_DELAY_MS = 10'000;
inline constexpr std::uint64_t MAXIMUM_TEST_RUN_PACING_MS = 60'000;
inline constexpr std::uint64_t DEFAULT_TEST_RUN_WRITE_TIMEOUT_MS = 5'000;
inline constexpr std::uint64_t MAXIMUM_TEST_RUN_WRITE_TIMEOUT_MS = 30'000;
inline constexpr std::uint64_t DEFAULT_TEST_RUN_RESPONSE_MS = 500;
inline constexpr std::uint64_t MAXIMUM_TEST_RUN_RESPONSE_MS = 10'000;
inline constexpr std::size_t MAXIMUM_TEST_RUN_INPUT_CHARACTERS = 128;

struct PacketTestRunOptions {
    std::size_t first_case = 1;
    std::size_t last_case = 1;
    std::uint64_t delay_ms = DEFAULT_TEST_RUN_DELAY_MS;
    std::uint64_t write_timeout_ms = DEFAULT_TEST_RUN_WRITE_TIMEOUT_MS;
    std::uint64_t response_ms = 0;
};

enum class PacketTestRunStatus {
    Idle,
    Running,
    Stopping,
    Completed,
    Stopped,
    Failed
};
enum class PacketTestRunCaseStatus {
    Pending,
    Queued,
    Written,
    Skipped,
    Failed,
    Cancelled,
    Unconfirmed
};

struct PacketTestRunCase {
    std::size_t index;
    PacketTestRunCaseStatus status = PacketTestRunCaseStatus::Pending;
    std::optional<std::uint64_t> send_sequence;
    std::string error;
    std::optional<MinecraftPacket> packet = {};
    std::int64_t written_timestamp_unix_us = 0;
    PacketTestRunResponses responses{};
};

struct PacketTestRunSnapshot {
    std::uint64_t run_id = 0;
    std::uint64_t session = 0;
    std::string capture_session_id;
    std::string batch_id;
    PacketContext context{};
    std::uint64_t source_sequence = 0;
    PacketTestRunOptions options;
    PacketTestRunStatus status = PacketTestRunStatus::Idle;
    std::vector<PacketTestRunCase> cases;
    std::string message;
    bool session_closed = false;
    std::int64_t session_closed_timestamp_unix_us = 0;
};

std::expected<PacketTestRunOptions, std::string> parse_packet_test_run_options(std::string_view text);
std::expected<void, std::string> validate_packet_test_run_options(const PacketTestRunOptions& options);
std::string_view packet_test_run_status_name(PacketTestRunStatus status);
std::string_view packet_test_run_case_status_name(PacketTestRunCaseStatus status);

class PacketTestRunRunner {
public:
    using Send = std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection, std::uint64_t)>;
    using SessionReader = std::function<std::optional<SessionSnapshot>(std::uint64_t)>;

    PacketTestRunRunner(boost::asio::io_context& context, Send send, SessionReader sessions);
    ~PacketTestRunRunner();

    PacketTestRunRunner(const PacketTestRunRunner&) = delete;
    PacketTestRunRunner& operator=(const PacketTestRunRunner&) = delete;

    std::expected<void, std::string> start(std::uint64_t session, const PacketVariantBatch& batch, const PacketTestRunOptions& options, ExecutionPermission permission = {});
    std::string stop();
    PacketTestRunSnapshot snapshot() const;

    std::function<void(std::uint64_t, const PlayPacketEvent&)> observer();
    std::function<void(std::uint64_t)> closed_observer();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
