#include "agent/AgentKeyReceiver.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/read.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <utility>

namespace m1tmc {

using boost::asio::async_read;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::local::stream_protocol;
using boost::system::error_code;
using std::array;
using std::byte;
using std::filesystem::path;
using std::make_shared;
using std::move;
using std::size_t;
using std::to_integer;
using std::uint64_t;

namespace {

constexpr size_t AGENT_MESSAGE_BYTE_COUNT = 28;

constexpr array<byte, 4> AGENT_MESSAGE_MAGIC{
    byte{'M'},
    byte{'1'},
    byte{'K'},
    byte{'1'}
};

uint64_t decode_big_endian_uint64(const array<byte, AGENT_MESSAGE_BYTE_COUNT>& message) {
    uint64_t value = 0;

    for (size_t index = 4; index < 12; ++index) {
        value = (value << 8) | to_integer<uint64_t>(message[index]);
    }

    return value;
}

}

AgentKeyReceiver::AgentKeyReceiver(io_context& input_output_context, path socket_path, KeyHandler key_handler) : socket_path(move(socket_path)), acceptor(input_output_context), key_handler(move(key_handler)) {
    acceptor.open();
    acceptor.bind(stream_protocol::endpoint(this->socket_path.string()));
    acceptor.listen();

    error_code permission_error;
    std::filesystem::permissions(
        this->socket_path,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace,
        permission_error
    );

    if (permission_error) {
        throw boost::system::system_error(permission_error);
    }
}

AgentKeyReceiver::~AgentKeyReceiver() {
    error_code ignored_error;
    acceptor.close(ignored_error);

    std::error_code filesystem_error;
    std::filesystem::remove(socket_path, filesystem_error);
}

void AgentKeyReceiver::start() {
    accept_connection();
}

void AgentKeyReceiver::accept_connection() {
    auto socket = make_shared<stream_protocol::socket>(acceptor.get_executor());

    acceptor.async_accept(*socket, [this, socket](const error_code& accept_error) {
            if (accept_error) {
                return;
            }

            accept_connection();

            auto message = make_shared<array<byte, AGENT_MESSAGE_BYTE_COUNT>>();

            async_read(*socket, buffer(*message), [this, socket, message](
                    const error_code& read_error, size_t) {
                    if (read_error) {
                        return;
                    }

                    for (size_t index = 0; index < AGENT_MESSAGE_MAGIC.size(); ++index) {
                        if ((*message)[index] != AGENT_MESSAGE_MAGIC[index]) {
                            return;
                        }
                    }

                    const uint64_t process_identifier = decode_big_endian_uint64(*message);

                    MinecraftSharedSecret shared_secret;

                    for (size_t index = 0; index < shared_secret.size(); ++index) {
                        shared_secret[index] = (*message)[12 + index];
                    }

                    key_handler(process_identifier, move(shared_secret));
                }
            );
        }
    );
}

}
