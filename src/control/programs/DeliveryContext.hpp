// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <boost/asio/io_context.hpp>

namespace m1tmc {

inline thread_local boost::asio::io_context* delivery_context = nullptr;

}
