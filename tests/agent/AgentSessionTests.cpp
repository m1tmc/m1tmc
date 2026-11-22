// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentSocketTestSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "agent/AgentKeyStore.hpp"
#include "crypto/Crypto.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/write.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::write;
using boost::asio::local::stream_protocol;
using boost::system::error_code;
using m1tmc::AesCfb8Cipher;
using m1tmc::AGENT_REGISTRATION_BYTE_COUNT;
using m1tmc::AgentKey;
using m1tmc::AgentKeyReceiver;
using m1tmc::AgentKeyStore;
using m1tmc::fingerprint_agent_secret;
using m1tmc::test::is_agent_socket;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::make_unique;
using std::move;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;
using std::filesystem::path;

class SocketDirectory {
public:
    SocketDirectory() : directory(m1tmc::test::temporary_directory("m1s-")) {}

    ~SocketDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    path socket_path() const { return directory / "agent.sock"; }

private:
    path directory;
};

struct Registration {
    vector<byte> encrypted_secret;
    AgentKey key;
    array<byte, AGENT_REGISTRATION_BYTE_COUNT> message;
};

Registration registration(uint64_t pid, byte marker) {
    Registration result{vector<byte>(128, marker), AgentKey{pid, {}, {}}, {byte{'M'}, byte{'1'}, byte{'K'}, byte{'2'}}};
    const auto fingerprint = fingerprint_agent_secret(result.encrypted_secret);

    require(fingerprint.has_value(), "Registration fingerprint must be available.");

    result.key.fingerprint = *fingerprint;
    result.key.shared_secret.fill(marker);
    for (size_t index = 0; index < 8; ++index) {
        result.message[4 + index] = static_cast<byte>((pid >> ((7 - index) * 8)) & 0xFF);
    }
    for (size_t index = 0; index < 32; ++index) {
        result.message[12 + index] = result.key.fingerprint[index];
    }
    for (size_t index = 0; index < 16; ++index) {
        result.message[44 + index] = result.key.shared_secret[index];
    }
    return result;
}

void pump(io_context& context) {
    context.restart();
    context.run_for(milliseconds(20));
}

void require_acknowledgement(stream_protocol::socket& client, byte expected) {
    client.non_blocking(true);
    array<byte, 1> response{};
    error_code error;
    const auto count = client.read_some(buffer(response), error);

    require(!error && count == 1 && response[0] == expected, "Agent must receive the correct registration acknowledgement.");
}

void verify_login_secret(AgentKeyStore& store, const Registration& expected) {
    const auto fingerprint = fingerprint_agent_secret(expected.encrypted_secret);
    const auto key = store.take(*fingerprint);

    require(key && key->process_identifier == expected.key.process_identifier && key->shared_secret == expected.key.shared_secret,
        "Login must consume its own registered secret.");
    require(!store.take(*fingerprint), "A registered secret must not be consumed twice.");

    auto encryptor = AesCfb8Cipher::create_encryptor(expected.key.shared_secret);
    auto decryptor = AesCfb8Cipher::create_decryptor(key->shared_secret);

    require(encryptor && decryptor, "Matched secret must initialize AES state.");

    const vector<byte> plaintext{byte{3}, byte{1}, byte{2}, byte{3}, byte{4}, byte{5}};
    const auto ciphertext = encryptor->process(plaintext);

    require(ciphertext.has_value(), "Synthetic client encryption must succeed.");

    const auto decoded = decryptor->process(*ciphertext);

    require(decoded && *decoded == plaintext, "Matched AES state must decrypt the correct client's bytes.");
}

void test_overlapping_registrations() {
    SocketDirectory directory;
    io_context context;
    AgentKeyStore store;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) { return store.store(move(key)); });
    receiver.start();
    const array<Registration, 3> registrations{registration(100, byte{11}), registration(200, byte{22}), registration(100, byte{33})};
    vector<stream_protocol::socket> clients;
    for (const auto& item : registrations) {
        clients.emplace_back(context);
        clients.back().connect(stream_protocol::endpoint(directory.socket_path().string()));
        write(clients.back(), buffer(item.message.data(), 12));
    }
    pump(context);
    for (const auto& item : registrations) {
        require(!store.take(item.key.fingerprint), "Incomplete registrations must never enter the key store.");
    }
    for (const size_t index : {size_t{2}, size_t{0}, size_t{1}}) {
        write(clients[index], buffer(registrations[index].message.data() + 12, 48));
        pump(context);
        require_acknowledgement(clients[index], byte{1});
    }
    const auto unknown = registration(999, byte{99});

    require(!store.take(unknown.key.fingerprint), "Unknown login must not steal any pending key.");

    for (const size_t index : {size_t{1}, size_t{2}, size_t{0}}) {
        verify_login_secret(store, registrations[index]);
    }
}

void test_abandoned_registration_and_capacity_recovery() {
    SocketDirectory directory;
    io_context context;
    AgentKeyStore::Clock::time_point now{};
    AgentKeyStore store(milliseconds(100), 1, [&] { return now; });
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) { return store.store(move(key)); });
    receiver.start();
    const auto abandoned = registration(100, byte{1});
    {
        stream_protocol::socket partial(context);
        partial.connect(stream_protocol::endpoint(directory.socket_path().string()));
        write(partial, buffer(abandoned.message.data(), 59));
    }
    pump(context);

    require(!store.take(abandoned.key.fingerprint), "Disconnect before completing registration must not store a key.");

    {
        stream_protocol::socket client(context);
        client.connect(stream_protocol::endpoint(directory.socket_path().string()));
        write(client, buffer(abandoned.message));
        pump(context);
        require_acknowledgement(client, byte{1});
    }
    const auto next = registration(100, byte{2});
    stream_protocol::socket rejected(context);
    rejected.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(rejected, buffer(next.message));
    pump(context);
    require_acknowledgement(rejected, byte{0});

    require(!store.take(next.key.fingerprint), "Rejected registration must not enter the key store.");

    now += milliseconds(100);
    stream_protocol::socket retried(context);
    retried.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(retried, buffer(next.message));
    pump(context);
    require_acknowledgement(retried, byte{1});

    require(!store.take(abandoned.key.fingerprint), "An abandoned login must expire before reuse.");

    verify_login_secret(store, next);
}

void test_retry_acknowledgements_and_clear() {
    SocketDirectory directory;
    io_context context;
    AgentKeyStore::Clock::time_point now{};
    AgentKeyStore store(milliseconds(100), 1, [&] { return now; });
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) { return store.store(move(key)); });
    receiver.start();
    const auto original = registration(100, byte{11});
    const auto exchange = [&](const Registration& item, byte acknowledgement) {
        stream_protocol::socket client(context);
        client.connect(stream_protocol::endpoint(directory.socket_path().string()));
        write(client, buffer(item.message));
        pump(context);
        require_acknowledgement(client, acknowledgement);
    };
    exchange(original, byte{1});
    now += milliseconds(50);
    exchange(original, byte{1});
    auto conflict = original;
    conflict.message.back() = byte{99};
    exchange(conflict, byte{0});

    require(store.purge_expired() == AgentKeyStore::Clock::time_point{} + milliseconds(100),
        "Acknowledged retries must not extend retention of an unused login key.");

    receiver.stop();
    store.clear();

    require(!store.take(original.key.fingerprint), "Proxy shutdown must make an accepted but unused key unavailable.");

    AgentKeyReceiver replacement(context, directory.socket_path(), [&](AgentKey key) { return store.store(move(key)); });
    replacement.start();
    exchange(original, byte{1});
    verify_login_secret(store, original);
}

void test_stop_with_pending_acknowledgement_and_restart() {
    SocketDirectory directory;
    io_context context;
    AgentKeyStore old_store;
    unsigned registrations = 0;
    auto old_receiver = make_unique<AgentKeyReceiver>(context, directory.socket_path(), [&](AgentKey key) {
        ++registrations;
        return old_store.store(move(key));
    });
    old_receiver->start();
    const auto previous = registration(100, byte{1});
    stream_protocol::socket old_client(context);
    old_client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(old_client, buffer(previous.message));
    context.restart();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (registrations == 0) {
        require(context.run_one_until(deadline) == 1, "The old receiver must dispatch the registration before shutdown.");
    }

    old_receiver.reset();
    AgentKeyStore fresh_store;
    AgentKeyReceiver fresh_receiver(context, directory.socket_path(), [&](AgentKey key) { return fresh_store.store(move(key)); });
    fresh_receiver.start();
    pump(context);

    require(registrations == 1, "Late acknowledgement completion must not dispatch the registration again.");
    require(!fresh_store.take(previous.key.fingerprint), "Restarted proxy must not inherit the previous store's registration.");
    require(is_agent_socket(directory.socket_path()), "Cancelled callbacks must not remove the replacement socket.");

    const auto current = registration(100, byte{2});
    stream_protocol::socket current_client(context);
    current_client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(current_client, buffer(current.message));
    pump(context);
    require_acknowledgement(current_client, byte{1});
    verify_login_secret(fresh_store, current);
}

}

int main() {
    const char* scenario = "overlapping registrations";
    try {
        test_overlapping_registrations();
        scenario = "abandoned registration and capacity recovery";
        test_abandoned_registration_and_capacity_recovery();
        scenario = "retry acknowledgements and clear";
        test_retry_acknowledgements_and_clear();
        scenario = "stop with pending acknowledgement and restart";
        test_stop_with_pending_acknowledgement_and_restart();
    } catch (const std::exception& error) {
        std::cerr << "Agent session tests failed (" << scenario << "): " << error.what() << '\n';
        return 1;
    }
}
