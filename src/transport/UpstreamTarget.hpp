// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <boost/asio/ip/tcp.hpp>

#include <cstdint>
#include <string>

namespace m1tmc {

struct UpstreamTarget {
    std::string host;
    std::uint16_t port;
    boost::asio::ip::tcp::endpoint endpoint;
};

}
