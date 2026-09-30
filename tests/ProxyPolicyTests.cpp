#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyPolicy.hpp"

#include <cassert>

using m1tmc::is_supported_interception_protocol;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::ProxyMode;
using m1tmc::requires_minecraft_authentication;
using m1tmc::supports_protocol_for_mode;
using m1tmc::is_inspection_failure_fatal;

int main() {
    assert(!requires_minecraft_authentication(ProxyMode::Relay));
    assert(!requires_minecraft_authentication(ProxyMode::OfflineIntercept));
    assert(!requires_minecraft_authentication(ProxyMode::AgentIntercept));
    assert(requires_minecraft_authentication(ProxyMode::OnlineIntercept));

    assert(is_supported_interception_protocol(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8));
    assert(!is_supported_interception_protocol(771));
    assert(!is_supported_interception_protocol(773));

    assert(supports_protocol_for_mode(ProxyMode::Relay, 771));
    assert(supports_protocol_for_mode(ProxyMode::Relay, 772));
    assert(supports_protocol_for_mode(ProxyMode::Relay, 773));

    assert(!supports_protocol_for_mode(ProxyMode::OfflineIntercept, 771));
    assert(supports_protocol_for_mode(ProxyMode::OfflineIntercept, 772));
    assert(!supports_protocol_for_mode(ProxyMode::OfflineIntercept, 773));

    assert(!supports_protocol_for_mode(ProxyMode::OnlineIntercept, 771));
    assert(supports_protocol_for_mode(ProxyMode::OnlineIntercept, 772));
    assert(!supports_protocol_for_mode(ProxyMode::OnlineIntercept, 773));

    assert(!supports_protocol_for_mode(ProxyMode::AgentIntercept, 771));
    assert(supports_protocol_for_mode(ProxyMode::AgentIntercept, 772));
    assert(!supports_protocol_for_mode(ProxyMode::AgentIntercept, 773));

    assert(!is_inspection_failure_fatal(ProxyMode::Relay));
    assert(is_inspection_failure_fatal(ProxyMode::OfflineIntercept));
    assert(is_inspection_failure_fatal(ProxyMode::OnlineIntercept));
    assert(is_inspection_failure_fatal(ProxyMode::AgentIntercept));
    return 0;
}
