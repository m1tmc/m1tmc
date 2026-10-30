// SPDX-License-Identifier: MPL-2.0

#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyPolicy.hpp"

#include <cassert>

using m1tmc::is_inspection_failure_fatal;
using m1tmc::is_supported_interception_protocol;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::ProxyMode;
using m1tmc::supports_protocol_for_mode;

int main() {
    assert(is_supported_interception_protocol(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8));
    assert(is_supported_interception_protocol(771));
    assert(is_supported_interception_protocol(773));

    assert(supports_protocol_for_mode(ProxyMode::Relay, 771));
    assert(supports_protocol_for_mode(ProxyMode::Relay, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8));
    assert(supports_protocol_for_mode(ProxyMode::Relay, 773));

    assert(supports_protocol_for_mode(ProxyMode::OfflineIntercept, 771));
    assert(supports_protocol_for_mode(ProxyMode::OfflineIntercept, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8));
    assert(supports_protocol_for_mode(ProxyMode::OfflineIntercept, 773));

    assert(supports_protocol_for_mode(ProxyMode::AgentIntercept, 771));
    assert(supports_protocol_for_mode(ProxyMode::AgentIntercept, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8));
    assert(supports_protocol_for_mode(ProxyMode::AgentIntercept, 773));

    assert(!is_supported_interception_protocol(999999));
    assert(supports_protocol_for_mode(ProxyMode::Relay, 999999));
    assert(!supports_protocol_for_mode(ProxyMode::OfflineIntercept, 999999));
    assert(!supports_protocol_for_mode(ProxyMode::AgentIntercept, 999999));

    assert(!is_inspection_failure_fatal(ProxyMode::Relay));
    assert(is_inspection_failure_fatal(ProxyMode::OfflineIntercept));
    assert(is_inspection_failure_fatal(ProxyMode::AgentIntercept));
    return 0;
}
