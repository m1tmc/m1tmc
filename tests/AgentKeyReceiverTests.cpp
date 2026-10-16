#include "TestSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>
#include <boost/asio/read.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using m1tmc::test::require;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::local::stream_protocol;
using boost::asio::post;
using boost::asio::write;
using boost::asio::read;
using boost::system::error_code;
using m1tmc::AgentKeyReceiver;
using m1tmc::AgentKey;
using m1tmc::AGENT_REGISTRATION_BYTE_COUNT;
using m1tmc::MinecraftSharedSecret;
using std::array;
using std::byte;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;
using std::filesystem::perms;
using std::invalid_argument;
using std::make_unique;
using std::ofstream;
using std::pair;
using std::size_t;
using std::string;
using std::this_thread::sleep_for;
using std::to_string;
using std::uint64_t;
using std::vector;

using Message = array<byte, AGENT_REGISTRATION_BYTE_COUNT>;

class SocketDirectory {
  public:
    SocketDirectory() : directory(std::filesystem::temp_directory_path() / ("m1tmc-agent-test-" + to_string(steady_clock::now().time_since_epoch().count()))) {
        require(std::filesystem::create_directory(directory), "Test socket directory must be unique.");
    }

    ~SocketDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    path socket_path() const {
        return directory / "agent.sock";
    }

  private:
    path directory;
};

Message message_for(uint64_t pid) {
    Message message{byte{'M'}, byte{'1'}, byte{'K'}, byte{'2'}};
    for (size_t index = 0; index < 8; ++index) {
        message[4 + index] = static_cast<byte>((pid >> ((7 - index) * 8)) & 0xFF);
    }
    for (size_t index = 12; index < message.size(); ++index) {
        message[index] = static_cast<byte>(index);
    }
    return message;
}

void pump(io_context& context, milliseconds duration = milliseconds(20)) {
    context.restart();
    context.run_for(duration);
}

void send_message(io_context& context, const path& socket_path, const Message& message, size_t size = AGENT_REGISTRATION_BYTE_COUNT) {
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(socket_path.string()));
    write(client, buffer(message.data(), size));
    client.close();
}

void test_fragmented_message_and_repeated_start() {
    SocketDirectory directory;
    io_context context;
    vector<pair<uint64_t, MinecraftSharedSecret>> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        received.emplace_back(key.process_identifier, key.shared_secret);
        return true;
    });

    require((std::filesystem::status(directory.socket_path()).permissions() & perms::all) == (perms::owner_read | perms::owner_write), "Agent socket must be owner-only.");

    receiver.start();
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    const auto message = message_for(0x0102030405060708);
    write(client, buffer(message.data(), 7));
    pump(context);

    require(received.empty(), "A partial message must not publish a key.");

    write(client, buffer(message.data() + 7, message.size() - 7));
    pump(context);

    require(received.size() == 1 && received.front().first == 0x0102030405060708, "Fragmented messages must decode the big-endian PID exactly once.");

    for (size_t index = 0; index < received.front().second.size(); ++index) {
        require(received.front().second[index] == message[44 + index], "Received secret bytes must remain unchanged.");
    }
    array<byte, 1> acknowledgement{};
    read(client, buffer(acknowledgement));

    require(acknowledgement[0] == byte{1}, "Accepted registrations must be acknowledged after the handler runs.");

    client.close();
    send_message(context, directory.socket_path(), message_for(42));
    pump(context);

    require(received.size() == 2 && received.back().first == 42, "Receiver must accept the next connection after a complete message.");

    receiver.stop();
    receiver.stop();
    receiver.start();
    pump(context);

    require(!std::filesystem::exists(directory.socket_path()), "Stopping must remove the owned socket path.");
}

void test_invalid_and_truncated_messages() {
    SocketDirectory directory;
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        received.push_back(key.process_identifier);
        return true;
    });
    receiver.start();
    auto invalid_magic = message_for(1);
    invalid_magic[3] = byte{'1'};
    send_message(context, directory.socket_path(), invalid_magic);
    send_message(context, directory.socket_path(), message_for(0));
    send_message(context, directory.socket_path(), message_for(uint64_t{1} << 63));
    send_message(context, directory.socket_path(), message_for(2), 59);
    send_message(context, directory.socket_path(), message_for(3), 0);
    send_message(context, directory.socket_path(), message_for(99));
    pump(context);

    require(received == vector<uint64_t>{99}, "Malformed or incomplete messages must not publish secrets or prevent subsequent valid messages.");
}

void test_idle_and_partial_connections_expire() {
    for (const size_t partial_bytes : {size_t{0}, size_t{12}}) {
        SocketDirectory directory;
        io_context context;
        vector<uint64_t> received;
        AgentKeyReceiver receiver(
            context,
            directory.socket_path(),
            [&](AgentKey key) {
                received.push_back(key.process_identifier);
                return true;
            },
            milliseconds(40),
            1);
        receiver.start();
        stream_protocol::socket stalled(context);
        stalled.connect(stream_protocol::endpoint(directory.socket_path().string()));
        const auto partial = message_for(1);
        if (partial_bytes != 0) {
            write(stalled, buffer(partial.data(), partial_bytes));
        }
        context.poll();
        send_message(context, directory.socket_path(), message_for(2));
        pump(context, milliseconds(120));

        require(received == vector<uint64_t>{2}, "An expired connection must release its slot without publishing a partial secret.");

        array<byte, 1> data{};
        error_code error;
        stalled.non_blocking(true);
        const auto count = stalled.read_some(buffer(data), error);

        require(count == 0 && error == boost::asio::error::eof, "Timed-out agent connections must be closed.");
    }
}

void test_connection_limit_waits_for_a_slot() {
    SocketDirectory directory;
    io_context context;
    vector<uint64_t> received;
    AgentKeyReceiver receiver(
        context,
        directory.socket_path(),
        [&](AgentKey key) {
            received.push_back(key.process_identifier);
            return true;
        },
        milliseconds(2000),
        1);
    receiver.start();
    stream_protocol::socket first(context);
    first.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    send_message(context, directory.socket_path(), message_for(2));
    pump(context);

    require(received.empty(), "A full receiver must not start reading additional connections.");

    write(first, buffer(message_for(1)));
    pump(context);

    require(received == vector<uint64_t>({1, 2}), "Queued connections must resume when an occupied slot is released.");
}

void test_destroy_with_pending_operations_and_rebind() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    auto receiver = make_unique<AgentKeyReceiver>(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;
        return true;
    });
    receiver->start();
    stream_protocol::socket partial(context);
    partial.connect(stream_protocol::endpoint(directory.socket_path().string()));
    const auto message = message_for(1);
    write(partial, buffer(message.data(), 4));
    pump(context);
    receiver.reset();

    require(!std::filesystem::exists(directory.socket_path()), "Destruction must release the socket path immediately.");

    AgentKeyReceiver replacement(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;
        return true;
    });
    replacement.start();
    send_message(context, directory.socket_path(), message_for(2));
    pump(context);

    require(callbacks == 1, "Cancelled callbacks must not access a destroyed receiver or publish stale keys.");
    require(std::filesystem::exists(directory.socket_path()), "Old callbacks must not remove a replacement receiver's socket.");
}

void test_rejected_registration_acknowledgement() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(context, directory.socket_path(), [&](AgentKey key) {
        ++callbacks;

        require(key.fingerprint.front() == byte{12} && key.fingerprint.back() == byte{43}, "Receiver must preserve the ciphertext fingerprint.");

        return false;
    });
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(1)));
    pump(context);
    array<byte, 1> acknowledgement{};
    read(client, buffer(acknowledgement));

    require(callbacks == 1 && acknowledgement[0] == byte{0}, "Rejected registrations must not receive a success acknowledgement.");
}

void test_stop_with_ready_message() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    auto receiver = make_unique<AgentKeyReceiver>(context, directory.socket_path(), [&](AgentKey) {
        ++callbacks;
        return true;
    });
    receiver->start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    write(client, buffer(message_for(1)));
    receiver.reset();
    pump(context);

    require(callbacks == 0, "A completed read dispatched after shutdown must not publish a key.");
}

void test_message_dispatched_after_deadline() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(
        context,
        directory.socket_path(),
        [&](AgentKey) {
            ++callbacks;
            return true;
        },
        milliseconds(40));
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    context.poll();
    post(context, [&] {
        write(client, buffer(message_for(1)));
        sleep_for(milliseconds(80));
    });
    pump(context, milliseconds(120));

    require(callbacks == 0, "A registration dispatched after its deadline must not publish a key even if the read completed first.");

    array<byte, 1> response{};
    error_code error;
    client.non_blocking(true);
    const auto count = client.read_some(buffer(response), error);

    require(count == 0 && error == boost::asio::error::eof, "An expired registration must close without a success acknowledgement.");
}

void test_handler_finishes_after_deadline() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    AgentKeyReceiver receiver(
        context,
        directory.socket_path(),
        [&](AgentKey) {
            ++callbacks;
            sleep_for(milliseconds(80));
            return true;
        },
        milliseconds(40));
    receiver.start();
    stream_protocol::socket client(context);
    client.connect(stream_protocol::endpoint(directory.socket_path().string()));
    write(client, buffer(message_for(1)));
    pump(context, milliseconds(120));
    array<byte, 1> response{};
    error_code error;
    client.non_blocking(true);
    const auto count = client.read_some(buffer(response), error);

    require(callbacks == 1 && count == 0 && error == boost::asio::error::eof, "A slow registration handler must not send success after the absolute acknowledgement deadline.");
}

void test_shutdown_preserves_replaced_path() {
    SocketDirectory directory;
    io_context context;
    size_t callbacks = 0;
    const auto handler = [&](AgentKey) {
        ++callbacks;
        return true;
    };
    {
        AgentKeyReceiver old_receiver(context, directory.socket_path(), handler);
        old_receiver.start();

        require(std::filesystem::remove(directory.socket_path()), "The test must unlink the old socket pathname.");

        AgentKeyReceiver replacement(context, directory.socket_path(), handler);
        replacement.start();
        old_receiver.stop();

        require(std::filesystem::is_socket(directory.socket_path()), "Stopping an old receiver must preserve a socket bound by its replacement.");

        send_message(context, directory.socket_path(), message_for(2));
        pump(context);

        require(callbacks == 1, "The replacement receiver must remain reachable after the old receiver stops.");
    }
    {
        AgentKeyReceiver receiver(context, directory.socket_path(), handler);

        require(std::filesystem::remove(directory.socket_path()), "The test must unlink the second socket pathname.");

        {
            ofstream replacement(directory.socket_path());
            replacement << "preserve";
        }
        receiver.stop();

        require(std::filesystem::is_regular_file(directory.socket_path()), "Receiver cleanup must preserve a regular file that replaced its socket.");
    }
}

void test_invalid_configuration_and_existing_path() {
    SocketDirectory directory;
    io_context context;
    auto handler = [](AgentKey) {
        return true;
    };
    for (int invalid = 0; invalid < 3; ++invalid) {
        bool rejected = false;
        try {
            AgentKeyReceiver::KeyHandler key_handler = handler;
            milliseconds timeout(100);
            size_t connection_limit = 1;
            if (invalid == 0) {
                key_handler = {};
            } else if (invalid == 1) {
                timeout = milliseconds(0);
            } else {
                connection_limit = 0;
            }
            AgentKeyReceiver receiver(context, directory.socket_path(), key_handler, timeout, connection_limit);
        } catch (const invalid_argument&) {
            rejected = true;
        }

        require(rejected && !std::filesystem::exists(directory.socket_path()), "Invalid configuration must fail without leaving a socket.");
    }
    {
        ofstream existing(directory.socket_path());
        existing << "preserve";
    }
    bool rejected = false;
    try {
        AgentKeyReceiver receiver(context, directory.socket_path(), handler);
    } catch (const boost::system::system_error&) {
        rejected = true;
    }

    require(rejected && std::filesystem::is_regular_file(directory.socket_path()), "A failed bind must not remove an existing file.");

    std::filesystem::remove(directory.socket_path());
    AgentKeyReceiver first(context, directory.socket_path(), handler);
    rejected = false;
    try {
        AgentKeyReceiver second(context, directory.socket_path(), handler);
    } catch (const boost::system::system_error&) {
        rejected = true;
    }

    require(rejected && std::filesystem::is_socket(directory.socket_path()), "A failed second receiver must not remove the first receiver's socket.");
}

}

int main() {
    test_fragmented_message_and_repeated_start();
    test_invalid_and_truncated_messages();
    test_idle_and_partial_connections_expire();
    test_connection_limit_waits_for_a_slot();
    test_destroy_with_pending_operations_and_rebind();
    test_stop_with_ready_message();
    test_message_dispatched_after_deadline();
    test_handler_finishes_after_deadline();
    test_shutdown_preserves_replaced_path();
    test_rejected_registration_acknowledgement();
    test_invalid_configuration_and_existing_path();
}
