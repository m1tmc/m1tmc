// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"
#include "protocol/ProtocolVersion.hpp"

namespace m1tmc::test::events {

inline constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
inline constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void test_login_transport_observation();
void test_early_transport_observation();
void test_configuration_transport_observation();
void test_replacement_completion_reasons();
void test_dispatcher_order_ownership_and_drain();
void test_slow_sink_does_not_block_publication_and_reports_loss();
void test_chunk_backlog_and_polling();
void test_byte_limit_and_sink_failure_isolation();
void test_concurrent_publishers_and_close();

}
