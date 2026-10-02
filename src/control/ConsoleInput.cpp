#include "control/ConsoleInput.hpp"
#include <boost/system/system_error.hpp>

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>

#include <cerrno>
#include <iostream>
#include <istream>
#include <syncstream>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace m1tmc {

using boost::asio::async_read_until;
using boost::asio::io_context;
using boost::asio::posix::stream_descriptor;
using boost::asio::streambuf;
using boost::system::error_code;
using std::cout;
using std::enable_shared_from_this;
using std::function;
using std::istream;
using std::make_shared;
using std::move;
using std::osyncstream;
using std::size_t;
using std::string;

struct ConsoleInput::State : enable_shared_from_this<State> {
    State(io_context& context, function<void(string)> handler) : input(context), handler(move(handler)) {
        const int descriptor = dup(STDIN_FILENO);
        if (descriptor < 0) {
            throw std::system_error(errno, std::generic_category(), "Could not open console input");
        }
        error_code error;
        input.assign(descriptor, error);
        if (error) {
            ::close(descriptor);
            throw boost::system::system_error(error);
        }
    }

    void read() {
        async_read_until(input, pending, '\n', [self = shared_from_this()](const error_code& error, size_t) {
            if (self->stopped) {
                return;
            }
            if (error) {
                osyncstream(cout) << "Console input closed: " << error.message() << ". Proxy remains running.\n";
                return;
            }
            istream input_stream(&self->pending);
            string line;
            std::getline(input_stream, line);
            if (!line.empty()) {
                self->handler(move(line));
            }
            self->read();
        });
    }

    stream_descriptor input;
    streambuf pending{8193};
    function<void(string)> handler;
    bool stopped = false;
};

ConsoleInput::ConsoleInput(io_context& context, function<void(string)> handler) : state(make_shared<State>(context, move(handler))) {}

ConsoleInput::~ConsoleInput() {
    state->stopped = true;
    state->handler = {};
    error_code ignored;
    state->input.close(ignored);
}

void ConsoleInput::start() {
    state->read();
}

}
