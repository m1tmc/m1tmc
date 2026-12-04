// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "codec/Hex.hpp"
#include "platform/Files.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>

#include <algorithm>
#include <iostream>
#include <thread>

int main(int count, char** arguments) {
    using m1tmc::test::require;

    require(count == 2 || (count == 3 && std::string_view(arguments[2]) == "--selection"), "Native IPC fixture requires a socket path.");

    const bool selection = count == 3;
    const auto socket = std::string_view(arguments[1]) == "--default" ? m1tmc::default_agent_socket() : std::filesystem::path(arguments[1]);
    boost::asio::io_context context;
    unsigned int registrations = 0;
    unsigned int selections = 0;
    bool active = false;
    m1tmc::AgentKeyFingerprint fingerprint{};
    m1tmc::Sha256Digest token{};
    m1tmc::AgentKeyReceiver receiver(context, socket, [&](m1tmc::AgentKey key) {
        ++registrations;
        const auto expected = selection ? std::byte{0x72} : std::byte{0x5A};

        require(std::ranges::all_of(key.shared_secret, [&](std::byte value) { return value == expected; }), "Native IPC must preserve the login secret.");

        fingerprint = key.fingerprint;
        token = m1tmc::sha256_digest(key.shared_secret).value();
        std::string text;
        m1tmc::append_hex(text, key.fingerprint);
        std::cout << text << std::endl;

        return true;
    });

    if (selection) {
        receiver.set_input_status_handler([&](const m1tmc::AgentInputStatus& status) {
            require(
                registrations == 1 &&
                status.fingerprint == fingerprint &&
                status.token == token,
                "Capability diagnostics must use the same authenticated connection credentials."
            );

            return true;
        });
        receiver.set_input_handler([&](const m1tmc::AgentInput& input) {
            require(
                registrations == 1 &&
                input.fingerprint == fingerprint &&
                input.token == token,
                "Actual Java selection messages must authenticate against their registered login secret."
            );

            if (!input.target) {
                require(input.sequence == 0 && input.request == 0, "Preparing hooks may only send a heartbeat, never a fabricated target.");

                return m1tmc::AgentInputControl{1, 7};
            }

            require(input.target->player_id == 42 && input.target->dimension == 0, "Legacy selection must retain its player and dimension context.");

            if (!active && input.active_request == 7 && input.control_revision == 1 && input.target->world_sequence == 77) {
                active = true;
                std::cout << "ARMED" << std::endl;
            }

            if (input.sequence) {
                require(
                    active &&
                    input.request == 7 &&
                    input.target->world_sequence == 77 &&
                    input.target->kind == m1tmc::ClientTargetKind::Block &&
                    input.target->block == std::array<std::int32_t,
                    3>{-302, 70, -80}, "The native receiver must decode actual instrumented Java block coordinates and ownership."
                );

                ++selections;
                std::cout << "CLICK" << std::endl;
            }

            return m1tmc::AgentInputControl{1, 7, 77, 88};
        });
    }

    receiver.start();
    std::thread worker([&] {
        context.run();
    });
    std::cout << "READY" << std::endl;
    std::string command;
    std::getline(std::cin, command);
    boost::asio::post(context, [&] {
        receiver.stop();
    });
    worker.join();

    require(command == "STOP" && registrations == 1, "The real agent must register exactly one login secret with the native receiver.");
    require(!selection || selections == 4, "The native receiver must accept four distinct persistent selection clicks.");
}
