#pragma once

#include "auth/MinecraftAuthenticationError.hpp"
#include "auth/MinecraftSession.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

std::expected<MinecraftSession, MinecraftAuthenticationError> authenticate_minecraft_account(std::string_view microsoft_client_identifier);
std::string_view get_minecraft_authentication_error_message(MinecraftAuthenticationError error);

}
