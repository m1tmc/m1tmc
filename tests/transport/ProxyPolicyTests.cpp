// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyPolicy.hpp"

using m1tmc::is_inspection_failure_fatal;
using m1tmc::is_supported_interception_protocol;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::ProxyMode;
using m1tmc::supports_protocol_for_mode;
using m1tmc::test::require;
using m1tmc::test::UNREGISTERED_PROTOCOL;

int main() {
    return m1tmc::test::run([] {
        for (const auto protocol : {771, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, 773}) {
            require(is_supported_interception_protocol(protocol), "Known protocols must support interception.");

            for (const auto mode : {ProxyMode::Relay, ProxyMode::OfflineIntercept, ProxyMode::AgentIntercept}) {
                require(supports_protocol_for_mode(mode, protocol), "Known protocols must support every connection mode.");
            }
        }

        require(!is_supported_interception_protocol(UNREGISTERED_PROTOCOL), "Unknown protocols must not support interception.");
        require(supports_protocol_for_mode(ProxyMode::Relay, UNREGISTERED_PROTOCOL), "Relay must preserve unknown protocols.");
        require(!supports_protocol_for_mode(ProxyMode::OfflineIntercept, UNREGISTERED_PROTOCOL), "Offline inspection must reject unknown protocols.");
        require(!supports_protocol_for_mode(ProxyMode::AgentIntercept, UNREGISTERED_PROTOCOL), "Agent inspection must reject unknown protocols.");

        require(!is_inspection_failure_fatal(ProxyMode::Relay), "Relay must tolerate inspection failures.");
        require(is_inspection_failure_fatal(ProxyMode::OfflineIntercept), "Offline inspection failures must be fatal.");
        require(is_inspection_failure_fatal(ProxyMode::AgentIntercept), "Agent inspection failures must be fatal.");

        return 0;
    });
}
