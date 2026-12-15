// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <expected>
#include <functional>
#include <string>

namespace m1tmc {

struct ProxySettings {
    std::string server_address;
    std::string server_port = "25565";
    std::string listen_address = "127.0.0.1";
    std::string listen_port;

    std::string mode = "agent-intercept";
    std::string agent_socket;

    bool capture_enabled = false;
    std::string capture_path;
    std::string capture_payload = "full";
    std::string capture_direction = "both";
    std::string capture_packets = "all";
    std::string capture_maximum_bytes = "67108864";

    std::string play_log = "important";

    bool operator==(const ProxySettings&) const = default;
};

ProxySettings default_proxy_settings();

enum class ProxyConnectionState {
    Stopped,
    Starting,
    Listening
};

enum class SessionEnd {
    None,
    Disconnected,
    DestinationUnavailable,
    UnsupportedVersion,
    RegistrationMissing,
    EncryptionRequired,
    LoginTimedOut
};

struct ConnectionStatusLine {
    std::string text;
    bool diagnostic = false;
    bool failed = false;
};

struct ProxyConnectionSnapshot {
    ProxyConnectionState state = ProxyConnectionState::Stopped;
    std::string server;
    std::string listen;
    std::string message;
    std::string mode;
    std::string agent_socket;
    std::string capture;
    SessionEnd last_session_end = SessionEnd::None;
};

struct ProxyConnectionAccess {
    ProxySettings settings;
    std::string settings_path;
    std::string message;

    std::function<ProxyConnectionSnapshot()> snapshot;
    std::function<std::expected<void, std::string>(const ProxySettings&)> start;
    std::function<void()> stop;
    std::function<std::expected<void, std::string>(const ProxySettings&)> save;
    std::function<std::expected<void, std::string>(const ProxySettings&)> validate;

    bool settings_saved = false;
};

}
