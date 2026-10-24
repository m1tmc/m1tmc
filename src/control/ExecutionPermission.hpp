#pragma once

#include <atomic>
#include <memory>

namespace m1tmc {

using ExecutionPermission = std::shared_ptr<std::atomic<bool>>;

}
