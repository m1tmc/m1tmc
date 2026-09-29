#pragma once

#include "auth/MinecraftSession.hpp"
#include "auth/SessionJoinError.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

std::expected<void, SessionJoinError> join_minecraft_session(
    const MinecraftSession& session,
    std::string_view server_hash
);

}
