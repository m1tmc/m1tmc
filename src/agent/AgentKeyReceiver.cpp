// SPDX-License-Identifier: MPL-2.0

#include "agent/AgentKeyReceiver.hpp"
#include "platform/Files.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>
#include <openssl/crypto.h>

#include <array>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace m1tmc {

using boost::asio::async_read;
using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::steady_timer;
using boost::asio::local::stream_protocol;
using boost::system::error_code;
using boost::system::system_error;
using std::array;
using std::byte;
using std::enable_shared_from_this;
using std::invalid_argument;
using std::make_shared;
using std::move;
using std::numeric_limits;
using std::shared_ptr;
using std::size_t;
using std::unordered_set;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;

namespace {

void cancel_deadline(steady_timer& deadline) {
    try {
        deadline.cancel();
    } catch (const system_error&) {
    }
}

struct AgentConnection {
    explicit AgentConnection(const stream_protocol::acceptor::executor_type& executor) : socket(executor), deadline(executor) {}

    ~AgentConnection() { OPENSSL_cleanse(message.data(), message.size()); }

    stream_protocol::socket socket;
    steady_timer deadline;
    array<byte, AGENT_TARGET_INPUT_BYTE_COUNT> message{};
    array<byte, 32> acknowledgement{};
    size_t message_size = AGENT_REGISTRATION_BYTE_COUNT;
    bool finished = false;
};

}

struct AgentKeyReceiver::State : enable_shared_from_this<State> {
    State(io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
        : socket_path(move(socket_path)), socket_file(this->socket_path), acceptor(input_output_context), key_handler(move(key_handler)),
          registration_timeout(registration_timeout), maximum_connections(maximum_connections) {}

    ~State() { stop(); }

    void validate_configuration() const {
        if (!key_handler || registration_timeout <= milliseconds::zero() || maximum_connections == 0) {
            throw invalid_argument("Agent receiver requires a handler, a positive timeout and a positive connection limit");
        }
        if (maximum_connections > static_cast<size_t>(numeric_limits<int>::max())) {
            throw invalid_argument("Agent receiver connection limit exceeds the supported listen backlog");
        }
    }

    void open() {
        validate_configuration();
        socket_file.prepare();
        acceptor.open();
        acceptor.bind(stream_protocol::endpoint(socket_path.string()));
        socket_file.claim();
        acceptor.listen(static_cast<int>(maximum_connections));
    }

    void start() {
        if (started || stopping) {
            return;
        }
        started = true;
        accept_connection();
    }

    void stop() {
        if (stopping) {
            return;
        }
        stopping = true;
        error_code ignored_error;
        acceptor.close(ignored_error);
        for (const auto& connection : connections) {
            connection->finished = true;
            cancel_deadline(connection->deadline);
            connection->socket.close(ignored_error);
        }
        connections.clear();
        key_handler = {};
        input_handler = {};
        input_status_handler = {};
        socket_file.remove();
    }

    void accept_connection() {
        if (stopping || accepting || connections.size() >= maximum_connections) {
            return;
        }
        accepting = true;
        auto connection = make_shared<AgentConnection>(acceptor.get_executor());
        acceptor.async_accept(connection->socket, [self = shared_from_this(), connection](const error_code& error) {
            self->accepting = false;
            if (self->stopping || error) {
                return;
            }
            self->connections.insert(connection);
            self->read_message(connection);
            self->accept_connection();
        });
    }

    void finish_connection(const shared_ptr<AgentConnection>& connection) {
        if (connection->finished) {
            return;
        }
        connection->finished = true;
        error_code ignored_error;
        cancel_deadline(connection->deadline);
        connection->socket.close(ignored_error);
        connections.erase(connection);
        accept_connection();
    }

    void start_deadline(const shared_ptr<AgentConnection>& connection) {
        connection->deadline.expires_after(registration_timeout);
        connection->deadline.async_wait([self = shared_from_this(), connection](const error_code& error) {
            if (!error && !self->stopping) {
                self->finish_connection(connection);
            }
        });
    }

    void write_acknowledgement(const shared_ptr<AgentConnection>& connection, bool accepted) {
        connection->acknowledgement[0] = accepted ? byte{1} : byte{0};
        async_write(connection->socket, buffer(connection->acknowledgement.data(), 1),
            [self = shared_from_this(), connection](const error_code&, size_t) { self->finish_connection(connection); });
    }

    void receive_message(const shared_ptr<AgentConnection>& connection, const error_code& error, size_t bytes_read) {
        if (stopping || connection->finished) {
            return;
        }
        if (error || bytes_read != connection->message_size - 4 || steady_clock::now() >= connection->deadline.expiry()) {
            finish_connection(connection);
            return;
        }
        if (connection->message_size == AGENT_INPUT_STATUS_BYTE_COUNT) {
            const auto status = decode_agent_input_status(std::span(connection->message).first(connection->message_size));
            write_acknowledgement(connection, status && input_status_handler && input_status_handler(*status));
            return;
        }
        if (connection->message_size >= AGENT_INPUT_BYTE_COUNT) {
            const auto input = decode_agent_input(std::span(connection->message).first(connection->message_size));
            if (!input || !input_handler) {
                finish_connection(connection);
                return;
            }
            const auto control = input_handler(*input);
            for (size_t index = 0; index < 8; ++index) {
                connection->acknowledgement[index] = static_cast<byte>(control.revision >> ((7 - index) * 8));
                connection->acknowledgement[8 + index] = static_cast<byte>(control.request >> ((7 - index) * 8));
                connection->acknowledgement[16 + index] = static_cast<byte>(control.world_sequence >> ((7 - index) * 8));
                connection->acknowledgement[24 + index] = static_cast<byte>(control.entity_lifetime >> ((7 - index) * 8));
            }
            async_write(connection->socket, buffer(connection->acknowledgement.data(), input->target ? 32 : 16),
                [self = shared_from_this(), connection](const error_code&, size_t) { self->finish_connection(connection); });
            return;
        }
        auto key = decode_agent_key(std::span(connection->message).first(AGENT_REGISTRATION_BYTE_COUNT));
        if (!key) {
            finish_connection(connection);
            return;
        }
        KeyHandler handler = key_handler;
        bool accepted = false;
        try {
            accepted = handler(*key);
        } catch (...) {
            key->clear_secret();
            finish_connection(connection);
            throw;
        }
        key->clear_secret();
        if (stopping || connection->finished) {
            return;
        }
        if (steady_clock::now() >= connection->deadline.expiry()) {
            finish_connection(connection);
            return;
        }
        write_acknowledgement(connection, accepted);
    }

    void read_message(const shared_ptr<AgentConnection>& connection) {
        start_deadline(connection);
        async_read(connection->socket, buffer(connection->message.data(), 4),
            [self = shared_from_this(), connection](const error_code& error, size_t bytes_read) {
                if (error || bytes_read != 4 || self->stopping || connection->finished) {
                    self->finish_connection(connection);
                    return;
                }
                const auto& header = connection->message;
                if (header[0] != byte{'M'} || header[1] != byte{'1'} ||
                    !((header[2] == byte{'K'} && header[3] == byte{'2'}) ||
                      (header[2] == byte{'I'} && (header[3] == byte{'2'} || header[3] == byte{'3'})) ||
                      (header[2] == byte{'S'} && header[3] == byte{'1'}))) {
                    self->finish_connection(connection);
                    return;
                }
                connection->message_size = header[2] == byte{'S'} ? AGENT_INPUT_STATUS_BYTE_COUNT
                    : header[2] != byte{'I'} ? AGENT_REGISTRATION_BYTE_COUNT
                    : header[3] == byte{'3'} ? AGENT_TARGET_INPUT_BYTE_COUNT : AGENT_INPUT_BYTE_COUNT;
                async_read(connection->socket, buffer(connection->message.data() + 4, connection->message_size - 4),
                    [self, connection](const error_code& error, size_t bytes_read) { self->receive_message(connection, error, bytes_read); });
            });
    }

    path socket_path;
    AgentSocketFile socket_file;
    stream_protocol::acceptor acceptor;
    KeyHandler key_handler;
    InputHandler input_handler;
    InputStatusHandler input_status_handler;
    milliseconds registration_timeout;
    size_t maximum_connections;
    unordered_set<shared_ptr<AgentConnection>> connections;
    bool started = false;
    bool stopping = false;
    bool accepting = false;
};

AgentKeyReceiver::AgentKeyReceiver(
    io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
    : state(make_shared<State>(input_output_context, move(socket_path), move(key_handler), registration_timeout, maximum_connections)) {
    state->open();
}

AgentKeyReceiver::~AgentKeyReceiver() {
    stop();
}

void AgentKeyReceiver::set_input_handler(InputHandler handler) {
    state->input_handler = move(handler);
}

void AgentKeyReceiver::set_input_status_handler(InputStatusHandler handler) {
    state->input_status_handler = move(handler);
}

void AgentKeyReceiver::start() {
    state->start();
}

void AgentKeyReceiver::stop() {
    state->stop();
}

}
