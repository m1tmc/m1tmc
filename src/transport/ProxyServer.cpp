// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxyServer.hpp"

#include "transport/ProxySession.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <iostream>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::invalid_argument;
using std::make_shared;
using std::shared_ptr;
using std::uint64_t;
using std::weak_ptr;

ProxyServer::ProxyServer(io_context& context, const tcp::endpoint& listen_endpoint, UpstreamTarget target, ProxyMode mode, shared_ptr<PlayPacketEventDispatcher> events, shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts)
    : context(context),
      acceptor(context),
      target(std::move(target)),
      mode(mode),
      timeouts(timeouts),
      events(std::move(events)),
      keys(std::move(keys)) {
    acceptor.open(listen_endpoint.protocol());
#ifndef _WIN32
    acceptor.set_option(tcp::acceptor::reuse_address(true));
#endif
    acceptor.bind(listen_endpoint);

    const auto local = acceptor.local_endpoint();
    const auto& remote = this->target.endpoint;
    if (local == remote || (local.port() == remote.port() && local.address().is_unspecified() && remote.address().is_loopback())) {
        throw boost::system::system_error(boost::asio::error::address_in_use, "The local address matches the server address. Choose a different local port");
    }

    acceptor.listen();

    if (!timeouts.valid()) {
        throw invalid_argument("Proxy timeouts must be positive.");
    }
}

ProxyServer::~ProxyServer() {
    stop();
}

void ProxyServer::start() {
    if (started || stopping) {
        return;
    }

    started = true;
    const auto endpoint = listen_endpoint();
    SynchronizedOutput(cout) << "[INFO] [Listener] Listening on " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
    SynchronizedOutput(cout) << "[INFO] [Listener] Forwarding to " << target.host << ':' << target.port << " (" << target.endpoint.address().to_string() << ':' << target.endpoint.port()
                      << ")\n";
    accept_client();
}

void ProxyServer::stop() {
    if (stopping) {
        return;
    }

    stopping = true;
    error_code ignored;
    acceptor.close(ignored);

    SessionMap closing_sessions = std::move(*sessions);
    sessions->clear();
    packet_observer.reset();
    const auto observer_lifetime = session_closed_observer;

    for (const auto& [number, session] : closing_sessions) {
        session->stop();
    }
}

tcp::endpoint ProxyServer::listen_endpoint() const {
    return acceptor.local_endpoint();
}

void ProxyServer::enable_history() {
    if (history_enabled) {
        return;
    }

    history_enabled = true;
    fingerprint_collector = make_shared<FingerprintCollector>();

    for (const auto& [number, session] : *sessions) {
        session->enable_history();
        session->set_fingerprint_collector(fingerprint_collector, number);
    }
}

void ProxyServer::set_packet_observer(PacketObserver observer) {
    packet_observer = make_shared<PacketObserver>(std::move(observer));

    for (const auto& [number, session] : *sessions) {
        observe_session(number, session);
    }
}

void ProxyServer::set_session_closed_observer(SessionClosedObserver observer) {
    set_session_end_observer([observer = std::move(observer)](uint64_t number, SessionEnd) {
        if (observer) {
            observer(number);
        }
    });
}

void ProxyServer::set_session_end_observer(SessionEndObserver observer) {
    *session_closed_observer = std::move(observer);
}

void ProxyServer::observe_session(uint64_t number, const shared_ptr<ProxySession>& session) {
    const shared_ptr<PacketObserver> observer = packet_observer;

    if (!observer || !*observer) {
        session->set_packet_observer({});
        return;
    }

    session->set_packet_observer([observer, number](const PlayPacketEvent& event) { (*observer)(number, event); });
}

void ProxyServer::accept_client() {
    if (stopping) {
        return;
    }

    const auto client = make_shared<tcp::socket>(context);
    const weak_ptr<SessionMap> registry = sessions;
    acceptor.async_accept(*client, [server = this, registry, client](const error_code& error) {
        if (registry.expired()) {
            return;
        }

        server->handle_client_accept(std::move(*client), error);
    });
}

void ProxyServer::handle_client_accept(tcp::socket client, const error_code& error) {
    if (stopping) {
        return;
    }

    if (error) {
        SynchronizedOutput(cout) << "[ERROR] [Listener] Client accept failed: " << error.message() << '\n';
        accept_client();
        return;
    }

    if (sessions->size() >= MAXIMUM_ACTIVE_SESSIONS) {
        error_code ignored_error;
        client.close(ignored_error);
        SynchronizedOutput(cout) << "[WARN] [Listener] Active session limit reached; new connection rejected.\n";
        accept_client();
        return;
    }

    error_code endpoint_error;
    const tcp::endpoint endpoint = client.remote_endpoint(endpoint_error);

    if (!endpoint_error) {
        SynchronizedOutput(cout) << "[INFO] [Listener] Client connected from " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
    }

    const auto session = make_shared<ProxySession>(std::move(client), context, target, mode, events, keys, timeouts);
    const uint64_t number = next_session++;
    sessions->emplace(number, session);

    const weak_ptr<SessionMap> registry = sessions;
    const weak_ptr<SessionEndObserver> closed_observer = session_closed_observer;
    session->set_closed_callback([registry, closed_observer, number, source = weak_ptr<ProxySession>(session), failures = delay_errors] {
        const auto closed = source.lock();
        if (closed && !closed->network_delay_error().empty()) {
            if (failures->size() == 16) {
                failures->erase(failures->begin());
            }

            failures->push_back("Network Delay failure on connection " + std::to_string(number) + ": " + closed->network_delay_error());
        }

        if (const auto active_sessions = registry.lock()) {
            active_sessions->erase(number);
        }

        const auto observer = closed_observer.lock();

        if (observer && *observer) {
            const SessionEndObserver callback = *observer;
            callback(number, closed ? closed->close_reason() : SessionEnd::Disconnected);
        }
    });
    observe_session(number, session);
    session->set_fingerprint_collector(fingerprint_collector, number);

    if (history_enabled) {
        session->enable_history();
    }

    SynchronizedOutput(cout) << "[INFO] [Listener] Session " << number << " opened.\n";
    session->connect_to_server();
    accept_client();
}

}
