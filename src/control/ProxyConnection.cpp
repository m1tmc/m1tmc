// SPDX-License-Identifier: MPL-2.0

#include "control/ProxyConnection.hpp"

#include "platform/Files.hpp"

namespace m1tmc {

ProxySettings default_proxy_settings() {
    ProxySettings settings;
    settings.agent_socket = default_agent_socket().string();

    return settings;
}

}
