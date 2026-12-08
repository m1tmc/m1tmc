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
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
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
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::span;
using std::uint64_t;
using std::unordered_set;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;

namespace {

constexpr size_t MESSAGE_HEADER_BYTES = 4;
constexpr size_t INPUT_REPLY_FIELDS = 2;
constexpr size_t TARGET_INPUT_REPLY_FIELDS = 4;

enum class AgentMessageType { Registration, Input, InputStatus };

struct AgentMessageFormat {
    AgentMessageType type;
    size_t size;
};

optional<AgentMessageFormat> message_format(span<const byte, MESSAGE_HEADER_BYTES> header) {
    if (header[0] != byte{'M'} || header[1] != byte{'1'}) {
        return nullopt;
    }

    if (header[2] == byte{'K'} && header[3] == byte{'2'}) {
        return AgentMessageFormat{AgentMessageType::Registration, AGENT_REGISTRATION_BYTE_COUNT};
    }

    if (header[2] == byte{'I'} && header[3] == byte{'2'}) {
        return AgentMessageFormat{AgentMessageType::Input, AGENT_INPUT_BYTE_COUNT};
    }

    if (header[2] == byte{'I'} && header[3] == byte{'3'}) {
        return AgentMessageFormat{AgentMessageType::Input, AGENT_TARGET_INPUT_BYTE_COUNT};
    }

    if (header[2] == byte{'S'} && header[3] == byte{'1'}) {
        return AgentMessageFormat{AgentMessageType::InputStatus, AGENT_INPUT_STATUS_BYTE_COUNT};
    }

    return nullopt;
}

struct AgentConnection {
    stream_protocol::socket socket;
    steady_timer deadline;
    array<byte, AGENT_TARGET_INPUT_BYTE_COUNT> message{};
    array<byte, TARGET_INPUT_REPLY_FIELDS * sizeof(uint64_t)> reply{};
    bool finished = false;

    explicit AgentConnection(const stream_protocol::acceptor::executor_type& executor) : socket(executor), deadline(executor) {
    }

    ~AgentConnection() {
        OPENSSL_cleanse(message.data(), message.size());
    }

    bool close() {
        if (finished) {
            return false;
        }

        finished = true;

        try {
            deadline.cancel();
        } catch (const system_error&) {
        }

        error_code ignored_error;
        socket.close(ignored_error);

        return true;
    }
};

}

struct AgentKeyReceiver::State : enable_shared_from_this<State> {
    optional<AgentSocketFile> socket_file;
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

    State(io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
        : socket_file(std::in_place, std::move(socket_path)),
          acceptor(input_output_context),
          key_handler(std::move(key_handler)),
          registration_timeout(registration_timeout),
          maximum_connections(maximum_connections) {
    }

    ~State() {
        close();
    }

    void open(const path& socket_path) {
        if (!key_handler || registration_timeout <= milliseconds::zero() || maximum_connections == 0) {
            throw invalid_argument("Agent receiver requires a handler, a positive timeout and a positive connection limit");
        }

        if (maximum_connections > static_cast<size_t>(numeric_limits<int>::max())) {
            throw invalid_argument("Agent receiver connection limit exceeds the supported listen backlog");
        }

        stream_protocol::endpoint endpoint;
        const auto maximum_path_bytes = endpoint.capacity() - endpoint.size() - 1;
#ifdef _WIN32
        const auto utf8_path = socket_path.u8string();
        const std::string endpoint_path(utf8_path.begin(), utf8_path.end());
#else
        const auto& endpoint_path = socket_path.native();
#endif

        if (endpoint_path.size() > maximum_path_bytes) {
            throw invalid_argument("Agent socket path is " + std::to_string(endpoint_path.size()) + " bytes. The platform supports up to " +
                std::to_string(maximum_path_bytes) + " bytes. Choose a shorter Agent socket path in a private directory and use the same -Dm1tmc.agent.socket value in Minecraft. Path: " + endpoint_path);
        }

        const auto stage = socket_file->prepare(maximum_path_bytes).u8string();
        endpoint.path(std::string(stage.begin(), stage.end()));
        acceptor.open();
        acceptor.bind(endpoint);
        socket_file->claim();
        acceptor.listen(static_cast<int>(maximum_connections));
        socket_file->publish();
    }

    void start() {
        if (started || stopping) {
            return;
        }

        started = true;
        accept_connection();
    }

    void stop() {
        close();
        if (socket_file) {
            socket_file->remove();
            socket_file.reset();
        }
    }

    void close() {
        if (stopping) {
            return;
        }

        stopping = true;

        error_code ignored_error;
        acceptor.close(ignored_error);

        for (const auto& connection : connections) {
            connection->close();
        }
        connections.clear();

        key_handler = {};
        input_handler = {};
        input_status_handler = {};
    }

    void accept_connection() {
        if (stopping || accepting || connections.size() >= maximum_connections) {
            return;
        }

        accepting = true;
        auto connection = make_shared<AgentConnection>(acceptor.get_executor());

        acceptor.async_accept(connection->socket, [self = shared_from_this(), connection](const error_code& error) {
            self->accepting = false;

            if (self->stopping) {
                return;
            }

            if (error) {
                bool disconnected = error == boost::asio::error::connection_aborted || error == boost::asio::error::connection_reset;
#ifdef __APPLE__
                disconnected = disconnected || error == boost::asio::error::invalid_argument;
#endif

                if (disconnected) {
                    self->accept_connection();
                    return;
                }

                self->stop();

                throw system_error(error, "Could not accept an agent connection");
            }

            self->connections.insert(connection);
            self->read_message(connection);
            self->accept_connection();
        });
    }

    void read_message(const shared_ptr<AgentConnection>& connection) {
        connection->deadline.expires_after(registration_timeout);
        connection->deadline.async_wait([self = shared_from_this(), connection](const error_code& error) {
            if (!error && !self->stopping) {
                self->finish_connection(connection);
            }
        });

        async_read(connection->socket, buffer(connection->message.data(), MESSAGE_HEADER_BYTES),
            [self = shared_from_this(), connection](const error_code& error, size_t bytes_read) {
                if (error ||
                    bytes_read != MESSAGE_HEADER_BYTES ||
                    self->stopping ||
                    connection->finished) {
                    self->finish_connection(connection);
                    return;
                }

                const auto header = span(connection->message).first<MESSAGE_HEADER_BYTES>();
                const auto format = message_format(header);

                if (!format) {
                    self->finish_connection(connection);
                    return;
                }

                const auto body = span(connection->message).subspan(MESSAGE_HEADER_BYTES, format->size - MESSAGE_HEADER_BYTES);
                async_read(connection->socket, buffer(body.data(), body.size()),
                    [self, connection, format = *format](const error_code& error, size_t bytes_read) {
                        self->receive_message(connection, format, error, bytes_read);
                    });
            });
    }

    void receive_message(const shared_ptr<AgentConnection>& connection, AgentMessageFormat format, const error_code& error, size_t bytes_read) {
        if (stopping || connection->finished) {
            return;
        }

        if (error ||
            bytes_read != format.size - MESSAGE_HEADER_BYTES ||
            steady_clock::now() >= connection->deadline.expiry()) {
            finish_connection(connection);
            return;
        }

        const auto message = span(connection->message).first(format.size);

        switch (format.type) {
            case AgentMessageType::Registration:
                receive_registration(connection, message);
                return;
            case AgentMessageType::InputStatus: {
                const auto status = decode_agent_input_status(message);
                const bool accepted = status && input_status_handler && input_status_handler(*status);

                write_acknowledgement(connection, accepted);
                return;
            }
            case AgentMessageType::Input:
                receive_input(connection, message);
                return;
        }
    }

    void receive_registration(const shared_ptr<AgentConnection>& connection, span<const byte> message) {
        auto key = decode_agent_key(message);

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

    void receive_input(const shared_ptr<AgentConnection>& connection, span<const byte> message) {
        const auto input = decode_agent_input(message);

        if (!input || !input_handler) {
            finish_connection(connection);
            return;
        }

        const auto control = input_handler(*input);
        const array<uint64_t, TARGET_INPUT_REPLY_FIELDS> fields{
            control.revision,
            control.request,
            control.world_sequence,
            control.entity_lifetime
        };

        const size_t field_count = input->target ? fields.size() : INPUT_REPLY_FIELDS;
        size_t offset = 0;

        for (const auto value : span(fields).first(field_count)) {
            for (size_t remaining = sizeof(value); remaining > 0; --remaining) {
                connection->reply[offset++] = static_cast<byte>(value >> (8 * (remaining - 1)));
            }
        }

        write_reply(connection, offset);
    }

    void write_acknowledgement(const shared_ptr<AgentConnection>& connection, bool accepted) {
        connection->reply[0] = accepted ? byte{1} : byte{0};
        write_reply(connection, 1);
    }

    void write_reply(const shared_ptr<AgentConnection>& connection, size_t size) {
        async_write(connection->socket, buffer(connection->reply.data(), size),
            [self = shared_from_this(), connection](const error_code&, size_t) {
                self->finish_connection(connection);
            });
    }

    void finish_connection(const shared_ptr<AgentConnection>& connection) {
        if (!connection->close()) {
            return;
        }

        connections.erase(connection);
        accept_connection();
    }
};

AgentKeyReceiver::AgentKeyReceiver(io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
    : state(make_shared<State>(input_output_context, socket_path, std::move(key_handler), registration_timeout, maximum_connections)) {
    state->open(socket_path);
}

AgentKeyReceiver::~AgentKeyReceiver() {
    state->close();
    state->socket_file.reset();
}

void AgentKeyReceiver::set_input_handler(InputHandler handler) {
    state->input_handler = std::move(handler);
}

void AgentKeyReceiver::set_input_status_handler(InputStatusHandler handler) {
    state->input_status_handler = std::move(handler);
}

void AgentKeyReceiver::start() {
    state->start();
}

void AgentKeyReceiver::stop() {
    state->stop();
}

}
