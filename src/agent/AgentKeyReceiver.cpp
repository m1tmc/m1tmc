#include "agent/AgentKeyReceiver.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/crypto.h>

#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace m1tmc {

using boost::asio::async_read;
using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::local::stream_protocol;
using boost::asio::steady_timer;
using boost::system::error_code;
using boost::system::system_error;
using std::array;
using std::byte;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::enable_shared_from_this;
using std::filesystem::path;
using std::filesystem::perm_options;
using std::filesystem::permissions;
using std::filesystem::perms;
using std::invalid_argument;
using std::make_shared;
using std::move;
using std::numeric_limits;
using std::runtime_error;
using std::shared_ptr;
using std::size_t;
using std::unordered_set;

namespace {

void cancel_deadline(steady_timer& deadline) {
    try {
        deadline.cancel();
    } catch (const system_error&) {
    }
}

struct AgentConnection {
    explicit AgentConnection(const stream_protocol::acceptor::executor_type& executor) : socket(executor), deadline(executor) {}

    ~AgentConnection() {
        OPENSSL_cleanse(message.data(), message.size());
    }

    stream_protocol::socket socket;
    steady_timer deadline;
    array<byte, AGENT_REGISTRATION_BYTE_COUNT> message{};
    array<byte, 1> acknowledgement{};
    bool finished = false;
};

}

struct AgentKeyReceiver::State : enable_shared_from_this<State> {
    State(io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
        : socket_path(move(socket_path)), acceptor(input_output_context), key_handler(move(key_handler)),
          registration_timeout(registration_timeout), maximum_connections(maximum_connections) {}

    ~State() {
        stop();
    }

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
        acceptor.open();
        acceptor.bind(stream_protocol::endpoint(socket_path.string()));
        if (::lstat(socket_path.c_str(), &bound_socket) != 0) {
            throw std::system_error(errno, std::generic_category(), "Could not inspect the bound agent socket");
        }
        if (!S_ISSOCK(bound_socket.st_mode)) {
            throw runtime_error("Agent socket path was replaced during startup");
        }
        socket_bound = true;
        permissions(socket_path, perms::owner_read | perms::owner_write, perm_options::replace);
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
        if (socket_bound) {
            struct stat current_socket{};
            if (::lstat(socket_path.c_str(), &current_socket) == 0 && S_ISSOCK(current_socket.st_mode)
                && current_socket.st_dev == bound_socket.st_dev && current_socket.st_ino == bound_socket.st_ino) {
                std::error_code filesystem_error;
                std::filesystem::remove(socket_path, filesystem_error);
            }
            socket_bound = false;
        }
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
        async_write(connection->socket, buffer(connection->acknowledgement), [self = shared_from_this(), connection](const error_code&, size_t) {
            self->finish_connection(connection);
        });
    }

    void receive_message(const shared_ptr<AgentConnection>& connection, const error_code& error, size_t bytes_read) {
        if (stopping || connection->finished) {
            return;
        }
        if (error || bytes_read != AGENT_REGISTRATION_BYTE_COUNT || steady_clock::now() >= connection->deadline.expiry()) {
            finish_connection(connection);
            return;
        }
        auto key = decode_agent_key(connection->message);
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
        async_read(connection->socket, buffer(connection->message), [self = shared_from_this(), connection](const error_code& error, size_t bytes_read) {
            self->receive_message(connection, error, bytes_read);
        });
    }

    path socket_path;
    stream_protocol::acceptor acceptor;
    KeyHandler key_handler;
    milliseconds registration_timeout;
    size_t maximum_connections;
    unordered_set<shared_ptr<AgentConnection>> connections;
    struct stat bound_socket{};
    bool socket_bound = false;
    bool started = false;
    bool stopping = false;
    bool accepting = false;
};

AgentKeyReceiver::AgentKeyReceiver(io_context& input_output_context, path socket_path, KeyHandler key_handler, milliseconds registration_timeout, size_t maximum_connections)
    : state(make_shared<State>(input_output_context, move(socket_path), move(key_handler), registration_timeout, maximum_connections)) {
    state->open();
}

AgentKeyReceiver::~AgentKeyReceiver() {
    stop();
}

void AgentKeyReceiver::start() {
    state->start();
}

void AgentKeyReceiver::stop() {
    state->stop();
}

}
