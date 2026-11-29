// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/system/error_code.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

struct TerminalDimensions {
    std::size_t columns;
    std::size_t rows;
};

class TerminalIo {
public:
    using ReadHandler = std::function<void(boost::system::error_code, std::size_t)>;
    using WriteHandler = std::function<void(boost::system::error_code)>;

    explicit TerminalIo(boost::asio::io_context& context);
    ~TerminalIo();

    static bool supported();
    void initialize();
    void stop(std::string_view restore = {});

    std::optional<TerminalDimensions> dimensions() const;
    void async_read(std::span<char> bytes, ReadHandler handler);
    void async_write(std::shared_ptr<std::string> frame, WriteHandler handler);

private:
    struct State;
    std::unique_ptr<State> state;
};

}
